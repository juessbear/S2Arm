// 即时存档（安卓 / 鸿蒙回放核，阶段 4a）：rp_entry.c 末尾在 rp_frec.inc 之后包含，复用帧录的写法（frec_state_write / frec_shadow_write /
//   frec_sources_write / frec_gputex_cb）。存档目录里的图形文件沿用苹果的 gfx_*.bin 名字，内容是安卓自己的格式；gfx_live.bin 魔数 "RSL1"
//   与苹果（0x31534E4E）不同，拿苹果快照来恢复会被拒。调用方（android/native/nvn/nvn_snap_android.c）在冻结之后、不持提交锁时调。
// 虚拟池（稀疏）：gfx_vpool.bin 由 hle_nvn.c 安卓段 s2a_hle_vpool_save 存，在写链第一个；存不了（池不在虚拟池区、物理池已收尾等）它在写任何字节前打红、回 -1，
//   目录里只剩这一个 0 字节文件。恢复在池表（gfx_rp.bin）之后同址重建，再登记回放缓冲别名。
uint64_t nvn_serial_now(void) __attribute__((weak));   // hle_nvn.c
void s2a_snap_arena_get(uint64_t *base, uint64_t *used, uint64_t *vused) __attribute__((weak));   // runtime/src/cmd_arena_cut.inc
int nvn2_snap_gs_save(FILE *f) __attribute__((weak));   // nvn2.c（Switch 2 图形系统启动记账）
int rp_res_gpu_tex_each(void (*cb)(void *ctx, const tex_t *t), void *ctx);   // rp_res.c

enum { RP_SNAP_LIVE_MAGIC = 0x314C5352u /* "RSL1" */, RP_SNAP_LIVE_VER = 2 /* 2：多了 gfx_vpool.bin，不兼容版本 1 */ };
struct rp_snap_live { uint32_t magic, ver; uint64_t fence, ticket, frame, serial, ca_base, ca_used, va_used; };   // gfx_live.bin，64 字节

// 解码器状态的存 / 读由 nvn2_codec.c 开局时登记过来（强定义，盖过它那边的弱空实现；不直接引用：回放核单测不链视频解码模块）
static int (*g_snap_codec_save)(FILE *f), (*g_snap_codec_restore)(FILE *f);
void nvn_snap_codec_register(int (*save)(FILE *), int (*restore)(FILE *)) { g_snap_codec_save = save; g_snap_codec_restore = restore; }

static int rs_red(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static int rs_red(const char *fmt, ...) {
    char m[600]; va_list ap; va_start(ap, fmt); int o = snprintf(m, sizeof m, "【红】即时存档：安卓图形层 "); vsnprintf(m + o, sizeof m - (size_t)o, fmt, ap); va_end(ap);
    nvn_plat_log(NVN_PLAT_LOG_RED, "snap", m);
    return -1;
}
static uint64_t rs_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
// 打开 dir/name 写、交给 w、关：任何一步失败打红点名文件、回 -1
static int rs_file(const char *dir, const char *name, int (*w)(FILE *f, void *ctx), void *ctx) {
    char p[1200]; snprintf(p, sizeof p, "%s/%s", dir, name);
    errno = 0; FILE *f = fopen(p, "wb"); if (!f) return rs_red("%s 打不开（errno %d %s）", p, errno, strerror(errno));
    int e = w(f, ctx);
    if (fclose(f)) e = -1;
    return e ? rs_red("%s 写不进去", name) : 0;
}
static int rs_w_live(FILE *f, void *ctx) { return fwrite(ctx, sizeof(struct rp_snap_live), 1, f) == 1 ? 0 : -1; }
static int rs_w_rp(FILE *f, void *ctx) { (void)ctx; return frec_state_write(f) ? -1 : 0; }
static int rs_w_hle(FILE *f, void *ctx) { (void)ctx; return hle_snap_save(f) ? -1 : 0; }
static int rs_w_pk(FILE *f, void *ctx) { (void)ctx; return s2a_hle_pk_save(f) < 0 ? -1 : 0; }
static int rs_w_shadow(FILE *f, void *ctx) { (void)ctx; uint32_t n = 0; uint64_t b = 0; return frec_shadow_write(f, &n, &b); }
static int rs_w_sources(FILE *f, void *ctx) { (void)ctx; int n = -1; uint64_t b = 0; const int e = frec_sources_write(f, &n, &b); return e || n < 0 ? -1 : 0; }
static int rs_w_texaddr(FILE *f, void *ctx) { (void)ctx; return rp_snap_texaddr_save(f); }
// 只在 GPU 上的贴图：记录格式同帧录 gpu_tex.bin（frec_gputex_cb）。存档时提交锁没人拿，读回自己拿；线性、内容只在 GPU 上的照帧录开诊断读回。
//   读不回的逐张红行只列前 8 张（RS_UNREAD_LIST），其余只计数，rp_snap_save 存完打总数行
enum { RS_UNREAD_LIST = 8 };
static int rs_w_gpu(FILE *f, void *ctx) {
    struct frec_gt *gt = ctx; gt->f = f; gt->cap = RS_UNREAD_LIST; uint32_t mg = FREC_MAGIC;
    if (frec_w(f, &mg, 4)) return -1;
    rp_read_texels_lock_held(0); nvn_be_read_texels_linear_gpu(1);
    const int ne = rp_res_gpu_tex_each(frec_gputex_cb, gt);
    nvn_be_read_texels_linear_gpu(0);
    if (ne < 0) return rs_red("只在 GPU 上的贴图清单分配不了（rp_res_gpu_tex_each），GPU 贴图一份没存");
    return gt->e;
}
static int rs_w_vpool(FILE *f, void *ctx) { const int n = s2a_hle_vpool_save(f); *(int *)ctx = n; return n < 0 ? -1 : 0; }
static int rs_w_gs(FILE *f, void *ctx) { (void)ctx; return nvn2_snap_gs_save(f) ? -1 : 0; }
static int rs_w_codec(FILE *f, void *ctx) { const int n = g_snap_codec_save(f); *(int *)ctx = n; return n < 0 ? -1 : 0; }

int rp_snap_save(const char *dir) {
    const uint64_t t0 = rs_now();
    if (rp_snap_drain(5000000000ull)) return -1;   // 已打红：卡在哪一类
    const uint64_t t_drain = rs_now();
    if (!hle_snap_save || !s2a_hle_pk_save || !s2a_hle_cmdshadow_list || !s2a_source_export || !nvn_gva_snapshot || !nvn_serial_now || !s2a_snap_arena_get || !s2a_mem_mapped || !s2a_hle_vpool_save)
        return rs_red("缺件：%s%s%s%s%s%s%s%s%s没链进来", hle_snap_save ? "" : "hle_snap_save ", s2a_hle_pk_save ? "" : "s2a_hle_pk_save ", s2a_hle_cmdshadow_list ? "" : "s2a_hle_cmdshadow_list ",
                      s2a_source_export ? "" : "s2a_source_export ", nvn_gva_snapshot ? "" : "nvn_gva_snapshot ", nvn_serial_now ? "" : "nvn_serial_now ", s2a_snap_arena_get ? "" : "s2a_snap_arena_get ",
                      s2a_mem_mapped ? "" : "s2a_mem_mapped ", s2a_hle_vpool_save ? "" : "s2a_hle_vpool_save ");
    struct rp_snap_live lv = {RP_SNAP_LIVE_MAGIC, RP_SNAP_LIVE_VER, nvn_be_last_fence(), rp_present_ticket_now(), __atomic_load_n(&g_frame, __ATOMIC_RELAXED), nvn_serial_now(), 0, 0, 0};
    s2a_snap_arena_get(&lv.ca_base, &lv.ca_used, &lv.va_used);
    int nvp = 0;
    if (rs_file(dir, "gfx_vpool.bin", rs_w_vpool, &nvp) || rs_file(dir, "gfx_live.bin", rs_w_live, &lv) || rs_file(dir, "gfx_rp.bin", rs_w_rp, NULL) || rs_file(dir, "gfx_hle.bin", rs_w_hle, NULL) ||
        rs_file(dir, "gfx_progkeys.bin", rs_w_pk, NULL) || rs_file(dir, "gfx_shadow.bin", rs_w_shadow, NULL) || rs_file(dir, "gfx_sources.bin", rs_w_sources, NULL) ||
        rs_file(dir, "gfx_texaddr.bin", rs_w_texaddr, NULL))
        return -1;
    struct frec_gt gt = {0}; int nc = 0;
    const uint64_t t_rb0 = rs_now();
    if (rs_file(dir, "gfx_gpu.bin", rs_w_gpu, &gt)) return -1;
    const uint64_t t_rb1 = rs_now();
    if (gt.bad > RS_UNREAD_LIST) rs_red("只在 GPU 上的贴图共 %u 张读不回，另 %u 张未逐条列出（上面只列了前 %d 张）", gt.bad, gt.bad - RS_UNREAD_LIST, RS_UNREAD_LIST);
    if (nvn2_snap_gs_save && rs_file(dir, "gfx_gs.bin", rs_w_gs, NULL)) return -1;
    if (g_snap_codec_save && rs_file(dir, "gfx_codec.bin", rs_w_codec, &nc)) return -1;
    const uint64_t t1 = rs_now();
    char m[600]; snprintf(m, sizeof m, "%s即时存档：安卓图形层 排空 %.1f 毫秒、GPU 贴图 %u 份 %llu MB（读不回 %u 份）、读回 %.1f 毫秒、总 %.1f 毫秒、虚拟池 %d 个（虚拟池区已切 %llu MB）%s", gt.bad ? "【红】" : "",
                          (double)(t_drain - t0) / 1e6, gt.n, (unsigned long long)(gt.bytes >> 20), gt.bad, (double)(t_rb1 - t_rb0) / 1e6, (double)(t1 - t0) / 1e6, nvp, (unsigned long long)(lv.va_used >> 20),
                          gt.bad ? "（读不回的恢复后从空白开始，前 8 张逐张见上面的红行）" : "");
    nvn_plat_log(gt.bad ? NVN_PLAT_LOG_RED : NVN_PLAT_LOG_INFO, "snap", m);
    if (nc > 0) { char b[80]; snprintf(b, sizeof b, "即时存档：视频解码器 %d 个", nc); nvn_plat_log(NVN_PLAT_LOG_INFO, "snap", b); }
    return 0;
}

// ---------- 恢复：顺序同帧回放 frec_play 第 ③ 步，前后加帧录没有的几项（序号下限、命令记录区用量、贴图地址表、Switch 2 / 解码器状态、栅栏 / 票号 / 帧号回拨） ----------
void nvn_serial_floor(uint64_t floor) __attribute__((weak));   // hle_nvn.c
void s2a_snap_arena_set(uint64_t used, uint64_t vused) __attribute__((weak));   // runtime/src/cmd_arena_cut.inc
int hle_snap_ft_restore(const void *(*lookup)(uint64_t ser)) __attribute__((weak));   // hle_nvn.c
int nvn2_snap_gs_restore(FILE *f) __attribute__((weak));   // nvn2.c

// 打开 dir/name 读；magic 非 0 先读魔数核对。打不开 / 魔数不对打红点名第几步、哪个文件，回 NULL
static FILE *rs_open(const char *dir, const char *name, uint32_t magic, int step) {
    char p[1200]; snprintf(p, sizeof p, "%s/%s", dir, name);
    errno = 0; FILE *f = fopen(p, "rb");
    if (!f) { rs_red("恢复第 %d 步：%s 打不开（errno %d %s）", step, p, errno, strerror(errno)); return NULL; }
    uint32_t mg = 0;
    if (magic && (fread(&mg, 4, 1, f) != 1 || mg != magic)) { fclose(f); rs_red("恢复第 %d 步：%s 魔数不对", step, name); return NULL; }
    return f;
}
static int rs_has(const char *dir, const char *name) { char p[1200]; snprintf(p, sizeof p, "%s/%s", dir, name); return access(p, F_OK) == 0; }
// 池表载回时每个池的写跟踪登记：虚拟池区里的池（虚拟池的物理段存储）不加——虚拟池映射（页表段 / 别名段）由 hle_nvn.c 重建，运行时 vrun_set 同样不对它们加写跟踪
static void rs_pool_track(const void *mem, uint64_t size) { if (s2a_vp_arena_has(mem, size)) return; play_pool_track(mem, size); }
static const void *rs_tex_lookup(uint64_t ser) { return rp_tex_live_addr(ser); }   // hle_snap_ft_restore 要的签名

int rp_snap_restore(const char *dir) {
    if (!s2a_window_get || !s2a_snap_arena_get || !nvn_serial_floor || !s2a_snap_arena_set || !s2a_cmd_arena_has || !hle_snap_restore || !s2a_hle_pk_load ||
        !nvn_dirty_add_range || !nvn_gva_restore || !s2a_source_keep || !s2a_source_pin_key || !hle_snap_ft_restore || !s2a_mem_mapped || !nvn_hle_submit_lock || !nvn_hle_submit_unlock ||
        !s2a_hle_vpool_load || !s2a_hle_vpool_alias_replay || !s2a_vp_arena_has)
        return rs_red("恢复缺件：%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s没链进来", s2a_window_get ? "" : "s2a_window_get ", s2a_snap_arena_get ? "" : "s2a_snap_arena_get ", nvn_serial_floor ? "" : "nvn_serial_floor ",
                      s2a_snap_arena_set ? "" : "s2a_snap_arena_set ", s2a_cmd_arena_has ? "" : "s2a_cmd_arena_has ", hle_snap_restore ? "" : "hle_snap_restore ", s2a_hle_pk_load ? "" : "s2a_hle_pk_load ",
                      nvn_dirty_add_range ? "" : "nvn_dirty_add_range ", nvn_gva_restore ? "" : "nvn_gva_restore ", s2a_source_keep ? "" : "s2a_source_keep ", s2a_source_pin_key ? "" : "s2a_source_pin_key ",
                      hle_snap_ft_restore ? "" : "hle_snap_ft_restore ", s2a_mem_mapped ? "" : "s2a_mem_mapped ", nvn_hle_submit_lock && nvn_hle_submit_unlock ? "" : "nvn_hle_submit_lock/unlock ",
                      s2a_hle_vpool_load ? "" : "s2a_hle_vpool_load ", s2a_hle_vpool_alias_replay ? "" : "s2a_hle_vpool_alias_replay ", s2a_vp_arena_has ? "" : "s2a_vp_arena_has ");
    uint64_t wb = 0, ws = 0; s2a_window_get(&wb, &ws);   // 后面各步都用这一份窗口
    // ① 计数器：魔数 / 版本、命令记录区基址（影子块要按原址放回）、序号下限
    struct rp_snap_live lv;
    { FILE *f = rs_open(dir, "gfx_live.bin", 0, 1); if (!f) return -1;
      const int ok = fread(&lv, sizeof lv, 1, f) == 1; fclose(f);
      if (!ok || lv.magic != RP_SNAP_LIVE_MAGIC || lv.ver != RP_SNAP_LIVE_VER)
          return rs_red("gfx_live.bin 不是安卓图形快照或版本不对（魔数 %#x 版本 %u）", ok ? lv.magic : 0u, ok ? lv.ver : 0u); }
    { uint64_t ca = 0, cu = 0, vu = 0; s2a_snap_arena_get(&ca, &cu, &vu);
      if (ca != lv.ca_base) return rs_red("命令记录区基址不同（快照 %#llx，本进程 %#llx），影子块放不回原地址", (unsigned long long)lv.ca_base, (unsigned long long)ca); }
    nvn_serial_floor(lv.serial + 1);
    // 栅栏回拨放在第 2–7 步的任何旁路提交之前：第 7 步每条交段（含载回核对的读回）都取存档栅栏之后的值，后端时间线严格递增，
    //   恢复一完成后端完成值就过了存档栅栏（恢复后游戏直接等 ≤ 存档栅栏的值、读回先等 nvn_be_last_fence() 都走得通）。
    //   前提：本进程回放核到这里还没交过段。后端时间线只经 nvn_gpu_cmd_commit 推进，调用方全在回放核、signal 都取自 g_fence；
    //   恢复入口在起游戏线程之前（android/native/runtime/runtime.c 恢复线程代替游戏主线程），起局只开设备、预建管线 / 缓冲，不交段。
    //   前提不成立时回拨会让下一次 signal 不大于后端已收的值、时间线永久失败：打红拒收
    if (nvn_be_last_fence() > lv.fence)
        return rs_red("恢复前本进程已交过段（栅栏 %llu > 存档栅栏 %llu），回拨会让后端时间线倒退", (unsigned long long)nvn_be_last_fence(), (unsigned long long)lv.fence);
    rp_snap_seq_set(lv.fence);
    // 回拨后马上交一段空的旁路段：后端时间线越过存档栅栏。不靠第 7 步的段（gfx_gpu.bin 没有记录时一段不交），恢复后游戏在第一次提交之前
    //   等 ≤ 存档栅栏的值、ReadTexels 先等 nvn_be_last_fence()，后端都有信号可等（后端等它从没收过的值会一直等）。开段 / 交段要持提交锁（rp_side_begin）
    { nvn_hle_submit_lock(); const nvn_gpu_cmd c = rp_side_begin("snap restore"); const uint64_t fc = c ? rp_side_commit(c) : 0; nvn_hle_submit_unlock();
      if (!fc) return rs_red("恢复第 1 步：栅栏回拨后交不出空段（开段 / 交段失败，见上一行），存档栅栏之前的等待在后端没有信号"); }
    // ② 命令影子块按原址放回，记录区游标接到存档时的用量之后
    uint64_t nsh = 0, bsh = 0;
    { FILE *f = rs_open(dir, "gfx_shadow.bin", FREC_MAGIC, 2); if (!f) return -1;
      g_play_who = "即时存档恢复"; const int e = frec_regions_load(f, "gfx_shadow.bin", 0, wb, ws, &nsh, &bsh, 0); g_play_who = "帧回放"; fclose(f);
      if (e) return rs_red("恢复第 2 步：gfx_shadow.bin 影子块放不回（见上一行）"); }
    s2a_snap_arena_set(lv.ca_used, lv.va_used);
    // ③ 前端表、程序键
    { FILE *f = rs_open(dir, "gfx_hle.bin", 0, 3); if (!f) return -1;
      const int r = hle_snap_restore(f); fclose(f); if (r) return rs_red("恢复第 3 步：gfx_hle.bin 载不回（hle_snap_restore %d）", r); }
    { FILE *f = rs_open(dir, "gfx_progkeys.bin", 0, 3); if (!f) return -1;
      const int r = s2a_hle_pk_load(f); fclose(f); if (r < 0) return rs_red("恢复第 3 步：gfx_progkeys.bin 载不回（s2a_hle_pk_load %d）", r); }
    // ④ 回放核状态（池表 + 写跟踪、全局开关、登记表、rp_S / rp_R：大小不同拒收），再从同一个文件取 GPU 地址表段。
    //   4b 同址重建虚拟池（载回自己不登记池表，池表已由上一步载回）、4c 登记回放缓冲别名（rp_buf_alias_set 要在池表里找得到物理池，所以在池表之后）；两步都在地址表段之前
    int nvp = 0;
    { char p[1200], why[240] = ""; snprintf(p, sizeof p, "%s/gfx_rp.bin", dir);
      if (rp_frec_load_state(p, rs_pool_track, why, sizeof why)) return rs_red("恢复第 4 步：gfx_rp.bin：%s", why); }
    { FILE *f = rs_open(dir, "gfx_vpool.bin", 0, 4); if (!f) return -1;
      nvp = s2a_hle_vpool_load(f); fclose(f); if (nvp < 0) return rs_red("恢复第 4 步：gfx_vpool.bin 载不回（见上一行）"); }
    { const int nb = s2a_hle_vpool_alias_replay(); if (nb) return rs_red("恢复第 4 步：虚拟池 %d 段登记不成回放缓冲别名（见上面的红行）", nb); }
    { FILE *f = rs_open(dir, "gfx_rp.bin", FREC_MAGIC, 4); if (!f) return -1;
      const int e = frec_gva_load(f); fclose(f); if (e) return rs_red("恢复第 4 步：gfx_rp.bin 没有 GPU 地址表段"); }
    // ⑤ 源快照逐条存进并 pin 住
    uint32_t nsrc = 0, nopin = 0, refused = 0;
    { FILE *f = rs_open(dir, "gfx_sources.bin", FREC_MAGIC, 5); if (!f) return -1;
      const int e = rp_frec_sources_load(f, &nsrc, &nopin, &refused); fclose(f);
      if (e) return rs_red("恢复第 5 步：gfx_sources.bin 读不全");
      if (refused) return rs_red("恢复第 5 步：gfx_sources.bin %u 条被源存储拒收（s2a_source_keep 失败）", refused);
      if (nopin) return rs_red("恢复第 5 步：gfx_sources.bin %u 条存进去了但 pin 不住（会被淘汰，恢复后缺源跳笔）", nopin); }
    // ⑥ 贴图序号 → 对象地址表，再让前端按它把 CPU 后填贴图重新登记
    int nta;
    { FILE *f = rs_open(dir, "gfx_texaddr.bin", 0, 6); if (!f) return -1;
      nta = rp_snap_texaddr_load(f, wb, ws); fclose(f); if (nta < 0) return rs_red("恢复第 6 步：gfx_texaddr.bin 读不全"); }
    hle_snap_ft_restore(rs_tex_lookup);
    // ⑦ 只在 GPU 上的贴图直接传进后端存储、归 GPU（带载回核对，对不上的逐条由 rp_frec_gputex_load 打红）
    uint32_t ngt = 0, vc[3] = {0, 0, 0};
    { FILE *f = rs_open(dir, "gfx_gpu.bin", FREC_MAGIC, 7); if (!f) return -1;
      g_play_who = "即时存档恢复"; const int e = rp_frec_gputex_load(f, wb, ws, &ngt, vc); g_play_who = "帧回放"; fclose(f); if (e) return rs_red("恢复第 7 步：gfx_gpu.bin 载不回（见上一行）"); }
    // ⑧ Switch 2 图形系统记账、解码器状态：存档时有才有文件；文件在、这边接不住就失败
    if (rs_has(dir, "gfx_gs.bin")) {
        if (!nvn2_snap_gs_restore) return rs_red("恢复第 8 步：有 gfx_gs.bin，这个构建没链 nvn2_snap_gs_restore");
        FILE *f = rs_open(dir, "gfx_gs.bin", 0, 8); if (!f) return -1;
        const int r = nvn2_snap_gs_restore(f); fclose(f); if (r < 0) return rs_red("恢复第 8 步：gfx_gs.bin 载不回（nvn2_snap_gs_restore %d）", r);
    }
    if (rs_has(dir, "gfx_codec.bin")) {
        if (!g_snap_codec_restore) return rs_red("恢复第 8 步：有 gfx_codec.bin，本局没登记视频解码器的恢复函数");
        FILE *f = rs_open(dir, "gfx_codec.bin", 0, 8); if (!f) return -1;
        const int r = g_snap_codec_restore(f); fclose(f); if (r < 0) return rs_red("恢复第 8 步：gfx_codec.bin 载不回（%d）", r);
    }
    // ⑨ 出图票号、帧号回拨到存档时（游戏内存里的窗口票据记的是存档时的数；栅栏在第 1 步之后已回拨）
    rp_present_snap_set(lv.ticket); nvn_be_set_frame(lv.frame);
    char m[400]; snprintf(m, sizeof m, "即时存档恢复：安卓图形层 影子块 %llu 块、贴图地址 %d 条、GPU 贴图 %u 份（载回核对 核了 %u、不同 %u、读不回 %u）、源快照 %u 条、虚拟池 %d 个、栅栏 %llu、票号 %llu",
                          (unsigned long long)nsh, nta, ngt, vc[0], vc[1], vc[2], nsrc, nvp, (unsigned long long)lv.fence, (unsigned long long)lv.ticket);
    nvn_plat_log(NVN_PLAT_LOG_INFO, "snap", m);
    return 0;
}

// 存档截图（android/native/nvn/nvn_snap_android.c nvn_snap_grab 调）：rp_snap_grab 登记一次请求，等下一次出图（nvn_be_present_prepare → rp_snap_grab_present）
//   交来整张出图贴图的 RGB（每像素 3 字节，malloc，归调用方）。同一时刻只收一个请求，后来的调用方排队；出图那边没有请求时只做一次原子读
static pthread_mutex_t g_sg_one = PTHREAD_MUTEX_INITIALIZER, g_sg_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_sg_cv = PTHREAD_COND_INITIALIZER;
static _Atomic int g_sg_req;   // 有请求等着下一次出图
static uint64_t g_sg_gen; static int g_sg_wait, g_sg_done; static uint8_t *g_sg_rgb; static uint32_t g_sg_w, g_sg_h; static char g_sg_why[160];   // 以下持 g_sg_mu
void rp_snap_grab_present(const tex_t *t) {
    if (!atomic_load_explicit(&g_sg_req, memory_order_acquire)) return;
    pthread_mutex_lock(&g_sg_mu); const int mine = atomic_exchange(&g_sg_req, 0); const uint64_t gen = g_sg_gen; pthread_mutex_unlock(&g_sg_mu);
    if (!mine) return;
    char why[160] = ""; uint8_t *rgb = NULL; const uint32_t w = t ? t->d.width : 0, h = t ? t->d.height : 0; const int f = t ? t->d.format : 0;
    const int bgr = f == NVN_FORMAT_BGRA8 || f == NVN_FORMAT_BGRA8_SRGB;
    if (!t) snprintf(why, sizeof why, "出图没有贴图");
    else if (!bgr && f != NVN_FORMAT_RGBA8 && f != NVN_FORMAT_RGBA8_SRGB && f != NVN_FORMAT_RGBX8) snprintf(why, sizeof why, "出图格式 %#x 不出截图", f);
    else {
        const char *e = "";
        rp_read_texels_lock_held(1); uint8_t *px = frec_present_px(t, &e); rp_read_texels_lock_held(0);   // 这里持着提交锁（hle_nvn.c nvnQueuePresentTexture，同帧录 frec_dump）
        if (!px) snprintf(why, sizeof why, "出图 %ux%u 读不回（%s）", w, h, e);
        else if (!(rgb = malloc((size_t)w * h * 3))) snprintf(why, sizeof why, "截图缓冲分配不了");
        else {   // 窗口原点在左下（NVN 缺省，PICO PARK 这样用）时贴图按自下而上存、上屏翻转（rp_present.c flip_y）；截图同样翻，否则 a_last.png / thumb.png 上下颠倒（026f024f8 真机 U10）
            const int ll = rp_present_lower_left() != 0;
            for (size_t y = 0; y < h; y++) {
                const uint8_t *s = px + (ll ? h - 1 - y : y) * (size_t)w * 4; uint8_t *o = rgb + y * (size_t)w * 3;
                for (size_t x = 0; x < w; x++) { o[x * 3] = s[x * 4 + (bgr ? 2 : 0)]; o[x * 3 + 1] = s[x * 4 + 1]; o[x * 3 + 2] = s[x * 4 + (bgr ? 0 : 2)]; } } }
        free(px);
    }
    pthread_mutex_lock(&g_sg_mu);
    if (g_sg_wait && g_sg_gen == gen) { g_sg_rgb = rgb; rgb = NULL; g_sg_w = w; g_sg_h = h; memcpy(g_sg_why, why, sizeof why); g_sg_done = 1; pthread_cond_broadcast(&g_sg_cv); }
    pthread_mutex_unlock(&g_sg_mu);
    free(rgb);   // 等的人已经超时走了
}
int rp_snap_grab(uint8_t **rgb, uint32_t *w, uint32_t *h, uint64_t wait_ns) {
    *rgb = NULL; *w = *h = 0;
    pthread_mutex_lock(&g_sg_one); pthread_mutex_lock(&g_sg_mu);
    g_sg_gen++; g_sg_done = 0; g_sg_wait = 1; g_sg_rgb = NULL; g_sg_why[0] = 0; atomic_store(&g_sg_req, 1);
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);   // 条件变量缺省按 CLOCK_REALTIME 计时
    { const uint64_t ns = (uint64_t)dl.tv_nsec + wait_ns; dl.tv_sec += (time_t)(ns / 1000000000ull); dl.tv_nsec = (long)(ns % 1000000000ull); }
    while (!g_sg_done && pthread_cond_timedwait(&g_sg_cv, &g_sg_mu, &dl) != ETIMEDOUT) {}
    const int done = g_sg_done; uint8_t *got = g_sg_rgb; const uint32_t gw = g_sg_w, gh = g_sg_h; char why[160]; memcpy(why, g_sg_why, sizeof why);
    g_sg_wait = 0; g_sg_rgb = NULL; atomic_store(&g_sg_req, 0);
    pthread_mutex_unlock(&g_sg_mu); pthread_mutex_unlock(&g_sg_one);
    if (!done) return rs_red("截图：%.0f 毫秒内没等到下一次出图", (double)wait_ns / 1e6);
    if (!got) return rs_red("截图：%s", why);
    *rgb = got; *w = gw; *h = gh;
    return 0;
}
