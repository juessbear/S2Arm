// 即时存档（安卓 / 鸿蒙回放核，阶段 4a）：rp_entry.c 末尾在 rp_frec.inc 之后包含，复用帧录的写法（frec_state_write / frec_shadow_write /
//   frec_sources_write / frec_gputex_cb）。存档目录里的图形文件沿用苹果的 gfx_*.bin 名字，内容是安卓自己的格式；gfx_live.bin 魔数 "RSL1"
//   与苹果（0x31534E4E）不同，拿苹果快照来恢复会被拒。调用方（android/native/nvn/nvn_snap_android.c）在冻结之后、不持提交锁时调。
// 本局有活着的稀疏虚拟池时存不了（安卓虚拟池存取留给阶段 4b）：在排空、读回、写任何文件之前打红失败。
int nvn_vpool_live_count(void) __attribute__((weak));   // hle_nvn.c 安卓段
uint64_t nvn_serial_now(void) __attribute__((weak));   // hle_nvn.c
void s2a_snap_arena_get(uint64_t *base, uint64_t *used, uint64_t *vused) __attribute__((weak));   // runtime/src/cmd_arena_cut.inc
int nvn2_snap_gs_save(FILE *f) __attribute__((weak));   // nvn2.c（Switch 2 图形系统启动记账）
int rp_res_gpu_tex_each(void (*cb)(void *ctx, const tex_t *t), void *ctx);   // rp_res.c

enum { RP_SNAP_LIVE_MAGIC = 0x314C5352u /* "RSL1" */, RP_SNAP_LIVE_VER = 1 };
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
// 只在 GPU 上的贴图：记录格式同帧录 gpu_tex.bin（frec_gputex_cb）。存档时提交锁没人拿，读回自己拿；线性、内容只在 GPU 上的照帧录开诊断读回
static int rs_w_gpu(FILE *f, void *ctx) {
    struct frec_gt *gt = ctx; gt->f = f; uint32_t mg = FREC_MAGIC;
    if (frec_w(f, &mg, 4)) return -1;
    rp_read_texels_lock_held(0); nvn_be_read_texels_linear_gpu(1);
    rp_res_gpu_tex_each(frec_gputex_cb, gt);
    nvn_be_read_texels_linear_gpu(0);
    return gt->e;
}
static int rs_w_gs(FILE *f, void *ctx) { (void)ctx; return nvn2_snap_gs_save(f) ? -1 : 0; }
static int rs_w_codec(FILE *f, void *ctx) { const int n = g_snap_codec_save(f); *(int *)ctx = n; return n < 0 ? -1 : 0; }

int rp_snap_save(const char *dir) {
    const uint64_t t0 = rs_now();
    if (!nvn_vpool_live_count) return rs_red("没链进 nvn_vpool_live_count，查不了本局有没有稀疏虚拟池");
    { const int nv = nvn_vpool_live_count(); if (nv > 0) return rs_red("本局有 %d 个稀疏虚拟池，安卓图形存档还存不了（阶段 4b）", nv); }
    if (rp_snap_drain(5000000000ull)) return -1;   // 已打红：卡在哪一类
    const uint64_t t_drain = rs_now();
    if (!hle_snap_save || !s2a_hle_pk_save || !s2a_hle_cmdshadow_list || !s2a_source_export || !nvn_gva_snapshot || !nvn_serial_now || !s2a_snap_arena_get)
        return rs_red("缺件：%s%s%s%s%s%s%s没链进来", hle_snap_save ? "" : "hle_snap_save ", s2a_hle_pk_save ? "" : "s2a_hle_pk_save ", s2a_hle_cmdshadow_list ? "" : "s2a_hle_cmdshadow_list ",
                      s2a_source_export ? "" : "s2a_source_export ", nvn_gva_snapshot ? "" : "nvn_gva_snapshot ", nvn_serial_now ? "" : "nvn_serial_now ", s2a_snap_arena_get ? "" : "s2a_snap_arena_get ");
    struct rp_snap_live lv = {RP_SNAP_LIVE_MAGIC, RP_SNAP_LIVE_VER, nvn_be_last_fence(), rp_present_ticket_now(), __atomic_load_n(&g_frame, __ATOMIC_RELAXED), nvn_serial_now(), 0, 0, 0};
    s2a_snap_arena_get(&lv.ca_base, &lv.ca_used, &lv.va_used);
    if (rs_file(dir, "gfx_live.bin", rs_w_live, &lv) || rs_file(dir, "gfx_rp.bin", rs_w_rp, NULL) || rs_file(dir, "gfx_hle.bin", rs_w_hle, NULL) ||
        rs_file(dir, "gfx_progkeys.bin", rs_w_pk, NULL) || rs_file(dir, "gfx_shadow.bin", rs_w_shadow, NULL) || rs_file(dir, "gfx_sources.bin", rs_w_sources, NULL) ||
        rs_file(dir, "gfx_texaddr.bin", rs_w_texaddr, NULL))
        return -1;
    struct frec_gt gt = {0}; int nc = 0;
    const uint64_t t_rb0 = rs_now();
    if (rs_file(dir, "gfx_gpu.bin", rs_w_gpu, &gt)) return -1;
    const uint64_t t_rb1 = rs_now();
    if (nvn2_snap_gs_save && rs_file(dir, "gfx_gs.bin", rs_w_gs, NULL)) return -1;
    if (g_snap_codec_save && rs_file(dir, "gfx_codec.bin", rs_w_codec, &nc)) return -1;
    const uint64_t t1 = rs_now();
    char m[600]; snprintf(m, sizeof m, "%s即时存档：安卓图形层 排空 %.1f 毫秒、GPU 贴图 %u 份 %llu MB（读不回 %u 份）、读回 %.1f 毫秒、总 %.1f 毫秒%s", gt.bad ? "【红】" : "",
                          (double)(t_drain - t0) / 1e6, gt.n, (unsigned long long)(gt.bytes >> 20), gt.bad, (double)(t_rb1 - t_rb0) / 1e6, (double)(t1 - t0) / 1e6,
                          gt.bad ? "（读不回的恢复后从空白开始，逐张见上面的红行）" : "");
    nvn_plat_log(gt.bad ? NVN_PLAT_LOG_RED : NVN_PLAT_LOG_INFO, "snap", m);
    if (nc > 0) { char b[80]; snprintf(b, sizeof b, "即时存档：视频解码器 %d 个", nc); nvn_plat_log(NVN_PLAT_LOG_INFO, "snap", b); }
    return 0;
}
