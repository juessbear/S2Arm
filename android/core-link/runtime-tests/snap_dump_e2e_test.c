// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 即时存档游戏内存端到端（安卓口径，主机 Linux）：真编 runtime/src/snapshot.c 的 dump_mem / load_mem，窗口是背板 memfd 的 MAP_SHARED 映射，
//   存 → 解掉窗口、按同一布局映射新的 memfd（同恢复进程：新背板全是空洞）→ 载回 → 逐字节比对。argv[1]：
//   e2e           写过的单元有一部分 MADV_PAGEOUT 到页表一页不报（12-20 真机实测：存档时客体 memfd 换出 224 MB，这些页原先不存、恢复后是零）
//   e2e-resident  对照：不换出（原先就过）
//   e2e-alias     只换出别名段 [32, 40) 里写过的单元（12-20 真机 T11：别名区 U2–U4 的 memfd rw-s 段文件偏移 ≠ 地址，snap1 里也缺；
//                 写跟踪把这些页设成不可访问时走 dump_mem 的不可读段 → 只读别名）
//   e2e-bmiss     同 e2e-resident，另有一段名为 memfd:s2a-guest、访问器不报的共享映射：dump_mem 打红「对不上背板描述符」，其余照存
//   e2e-seekfail  同 e2e 换出，存的时候背板按块查（SEEK_DATA / SEEK_HOLE）一律回 EIO：只按页表挑（打红「背板按块查数据区失败」），不许「整段按有数据」去读空洞——
//                 shmem 空洞经映射读会分配实页（真机上是整个堆）；核背板已分配块数存前存后不变、mem2 只有驻留的 3 个非零单元（1、10、20）
//   e2e-mod-swap / e2e-mod-zeroed / e2e-mod-resfail：模块区（窗口外，见下面 mod_case），窗口本身全空
//   e2e-dup       判重时源页不在当前块（见下面 dup_case）：哈希碰撞、源页不可读、源页单元有空隙；并核快速比对真的走到
//   各种都核：dump_mem 的日志（g_s2a_logfd 临时指向 memfd 收下）里这两句红只在对应的子用例出现；整个单元都是空洞的，存完仍是空洞（存档没把空洞读成实页）。只写了一部分宿主页的单元（5）整单元经别名读，
//   单元里另 3 个宿主页的空洞会被读成零页——同驻留单元原先的做法，每个单元至多多 12 KB，不算在内。
//   期望值从背板 pread 取（pread 读空洞不分配；经映射读会分配，测试自己就不能那样读）
//   主机没有交换区 / 换不出：回 77（未测）。窗口 40 个 16 KB 单元：
//   [0, 16)  memfd1 文件偏移 0：0 写满 0x11（换出）、1 写满 0x22（驻留）、2 空洞、3 写零（换出）、4 与 1 同内容（换出，去重）、
//            5 只写第 3 个宿主页（换出）、10 写满 0xAA（驻留），其余空洞
//   [16, 24) memfd1 文件偏移 40 个单元（段的文件偏移 ≠ 地址偏移，同别名区的物理映射）：17 写满 0x77（换出）、20 写满 0x88（驻留）
//   [24, 28) memfd2 文件偏移 0（第二个背板描述符，同磁盘后备时的堆头 memfd）：25 写满 0x99（换出）
//   [28, 32) PROT_NONE 匿名占位（窗口里的保留区）
//   [32, 40) memfd1 文件偏移 50 个单元、存档时 PROT_NONE（别名区被写跟踪设成不可访问）：33 写满 0xC3（换出）、35 写满 0x5A（换出）、36 写满 0xE7（驻留），其余空洞。
//            恢复时 load_mem 给不可写的记录放开写，权限由权限账（svc_mem.c 按 A 的账收紧）收回，夹具不链 svc_mem、也没有 s2a_snap_page_released
//            （弱引用为空：这些单元不按「已释放」跳过）；载回后按背板 pread 比对（这一段只有写回的记录被放开写，空洞仍不可访问）
//   期望：载回后背板逐字节等于存之前；mem2 记录原长合计 = 10 个单元（0、1、5、10、17、20、25、33、35、36；3 全零不存、4 去重、空洞不存——存档不因补标变大），去重 1 页
#include <stdarg.h>
#include "snapshot.c"   // 经 -I runtime/src 找；负对照把变异过的整份 runtime/src 排在前面

#define UN ((size_t)0x4000)
#define NU 40
static uint8_t *g_win; static int g_fd1 = -1, g_fd2 = -1;
void s2a_window_get(uint64_t *base, uint64_t *size) { *base = (uint64_t)(uintptr_t)g_win; *size = NU * UN; }
int s2a_snap_shared_ranges(uint64_t *b, uint64_t *n, int max) { (void)b; (void)n; (void)max; return 0; }
int s2a_far_shadow_in_window(uint64_t *lo, uint64_t *hi) { (void)lo; (void)hi; return 0; }
int s2a_guest_fd(void) { return -1; }
const s2a_layout *s2a_layout_get(void) { return NULL; }
static int g_seek_fail;   // e2e-seekfail：SEEK_DATA / SEEK_HOLE 回 EIO（链接时 --wrap=lseek）
off_t __real_lseek(int fd, off_t off, int whence);
off_t __wrap_lseek(int fd, off_t off, int whence) { if (g_seek_fail && (whence == SEEK_DATA || whence == SEEK_HOLE)) { errno = EIO; return -1; } return __real_lseek(fd, off, whence); }
// 整单元空洞（窗口单元号）：memfd1 [0, 16) 里的 2、6–9、11–15，[16, 24) 里的 16、18、19、21–23，memfd2 里的 24、26、27，别名段里的 32、34、37–39
static const int g_holes[] = {2, 6, 7, 8, 9, 11, 12, 13, 14, 15, 16, 18, 19, 21, 22, 23, 24, 26, 27, 32, 34, 37, 38, 39};
static int unit_fd(int u, off_t *off) { if (u < 16) { *off = (off_t)(u * UN); return g_fd1; } if (u < 24) { *off = (off_t)((40 + u - 16) * UN); return g_fd1; }
    if (u >= 32) { *off = (off_t)((50 + u - 32) * UN); return g_fd1; } *off = (off_t)((u - 24) * UN); return g_fd2; }
static int is_data_unit(int u) { return u < 28 || u >= 32; }   // [28, 32) 是匿名占位
static int hole_allocated(void) {   // 回第一个被分配了页的整单元空洞，没有回 -1
    for (size_t k = 0; k < sizeof g_holes / sizeof *g_holes; k++) { off_t o; int fd = unit_fd(g_holes[k], &o);
        off_t d = __real_lseek(fd, o, SEEK_DATA); if (d >= 0 && d < o + (off_t)UN) return g_holes[k]; }
    return -1;
}
int s2a_snap_backing_fds(int *fds, int max) { int n = 0; if (g_fd1 >= 0 && n < max) fds[n++] = g_fd1; if (g_fd2 >= 0 && n < max) fds[n++] = g_fd2; return n; }

static char g_log[1 << 16]; static int g_logfd = -1;   // 收 dump_mem 的日志（读完照样转到 stderr）
static void log_begin(void) { g_logfd = memfd_create("e2e-log", MFD_CLOEXEC); if (g_logfd >= 0) g_s2a_logfd = g_logfd; }
static void log_end(void) { g_s2a_logfd = 2; ssize_t n = g_logfd >= 0 ? pread(g_logfd, g_log, sizeof g_log - 1, 0) : 0; g_log[n > 0 ? n : 0] = 0; if (g_logfd >= 0) close(g_logfd); fputs(g_log, stderr); }
#define DIE(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)
static uint8_t *g_marea; static size_t g_mareas;   // 模块区（e2e-mod-* 才有；其余用例回 0 = 没有模块区）
int s2a_snap_mod_range(uint64_t *lo, uint64_t *n) { if (!g_marea) return 0; *lo = (uint64_t)(uintptr_t)g_marea; *n = g_mareas; return 1; }
static int g_pm_fail;   // e2e-mod-resfail：打开 /proc/self/pagemap 回 EACCES（链接时 --wrap=open）
int __real_open(const char *p, int fl, ...);
int __wrap_open(const char *p, int fl, ...) { va_list ap; va_start(ap, fl); int m = fl & O_CREAT ? va_arg(ap, int) : 0; va_end(ap);
    if (g_pm_fail && !strcmp(p, "/proc/self/pagemap")) { errno = EACCES; return -1; } return __real_open(p, fl, m); }
static const uint8_t *g_rd_at[2]; static int g_rd_full[2];   // e2e-dup：盯着的源页被 process_vm_readv 整页读满几次（链接时 --wrap=process_vm_readv）
ssize_t __real_process_vm_readv(pid_t pid, const struct iovec *l, unsigned long nl, const struct iovec *r, unsigned long nr, unsigned long fl);
ssize_t __wrap_process_vm_readv(pid_t pid, const struct iovec *l, unsigned long nl, const struct iovec *r, unsigned long nr, unsigned long fl) {
    ssize_t n = __real_process_vm_readv(pid, l, nl, r, nr, fl);
    for (int k = 0; k < 2; k++) if (g_rd_at[k] && nr == 1 && r[0].iov_base == (void *)g_rd_at[k] && n == (ssize_t)UN) g_rd_full[k]++;
    return n;
}
static void side_files(const char *dir) {   // 同 snap_take_ 写 memdup.bin；载回要的交出指针表写一份空的（0 项、0 段）
    FILE *fd = open_in(dir, "memdup.bin", "wb"); uint32_t mg = 0x50554431u; uint64_t nd = g_ndup;
    if (!fd || fwrite(&mg, 4, 1, fd) != 1 || fwrite(&nd, 8, 1, fd) != 1 || (nd && fwrite(g_dup, sizeof *g_dup, (size_t)nd, fd) != (size_t)nd) || fclose(fd)) DIE("FAIL e2e：memdup.bin 写不了");
    FILE *hf = open_in(dir, "handout.bin", "wb"); mg = HO_MAGIC; uint64_t nm = 0; int na = 0;
    if (!hf || fwrite(&mg, 4, 1, hf) != 1 || fwrite(&nm, 8, 1, hf) != 1 || fwrite(&na, sizeof na, 1, hf) != 1 || fclose(hf)) DIE("FAIL e2e：handout.bin 写不了");
}
static void map_layout(void) {   // 按上面的布局映射（新建两份 memfd）；窗口地址固定为 g_win
    g_fd1 = memfd_create("s2a-guest", MFD_CLOEXEC); g_fd2 = memfd_create("s2a-guest", MFD_CLOEXEC);
    if (g_fd1 < 0 || g_fd2 < 0 || ftruncate(g_fd1, (off_t)(64 * UN)) || ftruncate(g_fd2, (off_t)(4 * UN))) DIE("FAIL e2e：memfd 建不出 errno=%d", errno);
    if (mmap(g_win, 16 * UN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, g_fd1, 0) != g_win
        || mmap(g_win + 16 * UN, 8 * UN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, g_fd1, (off_t)(40 * UN)) != g_win + 16 * UN
        || mmap(g_win + 24 * UN, 4 * UN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, g_fd2, 0) != g_win + 24 * UN
        || mmap(g_win + 28 * UN, 4 * UN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != g_win + 28 * UN
        || mmap(g_win + 32 * UN, 8 * UN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, g_fd1, (off_t)(50 * UN)) != g_win + 32 * UN) DIE("FAIL e2e：窗口映射失败 errno=%d", errno);
}
static int pm_present(const uint8_t *p, size_t n) {
    int fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC), c = 0; long hp = sysconf(_SC_PAGESIZE); if (fd < 0) return -1;
    for (size_t o = 0; o < n; o += (size_t)hp) { uint64_t e = 0; if (pread(fd, &e, 8, (off_t)((uintptr_t)(p + o) / (uintptr_t)hp * 8)) == 8 && (e >> 62)) c++; }
    close(fd); return c;
}
static int pageout(uint8_t *p, size_t n) {
    for (uint64_t t0 = snap_plat_now_ns(); ; usleep(10000)) {
        if (madvise(p, n, MADV_PAGEOUT) && errno == EINVAL) return -1;
        if (!pm_present(p, n)) return 0;
        if (snap_plat_now_ns() - t0 > 2000000000ull) return -1;
    }
}
static int no_swap(void) {
    FILE *f = fopen("/proc/swaps", "r"); char line[256]; int lines = 0; if (f) { while (fgets(line, sizeof line, f)) lines++; fclose(f); }
    if (lines <= 1) fprintf(stderr, "未测：主机无交换区\n");
    return lines <= 1;
}

// 模块区（窗口外，s2a_snap_mod_range）：按 android/native/module.c 的映射法——整块私有匿名，.data / .bss 盖成 MAP_SHARED | MAP_ANONYMOUS（不是 memfd，背板补标认不到）。
//   12-23 小米真机（一款动作游戏，e64cce69b）：存档时这些页换出过，页表两位都是 0、没存；恢复后 .bss 里的对象成了 0，恢复完就崩在取 vtable 上。
//   单元：0 代码（r-x，照旧不存）、1 只读数据（私有匿名）、2 / 3 / 4 .data（装载初值 0x11 / 0x12 / 0x13）、5 / 6 .bss（装载时全零）、7 PROT_NONE（模块之间的空隙，照旧不存）
//   e2e-mod-swap    运行中 2 写成 0x22、5 写成 0x33，1–6 全部换出：载回后逐字节等于存之前；1–6 都有记录（或去重），0、7 没有，代码页权限没动
//   e2e-mod-zeroed  运行中 4 被清成全零（驻留）：载回后是 0，不是装载初值 0x13（零页也存）；两个零单元（4、6）不进去重
//   e2e-mod-resfail 页表打不开：打红「查驻留失败」（原先整段悄悄跳过）
enum { MU = 8 };
static void mod_load(void) {   // 装模块：恢复进程里重装一遍，内容是装载初值
    if (mmap(g_marea, MU * UN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != g_marea
        || mmap(g_marea + 2 * UN, 5 * UN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != g_marea + 2 * UN) DIE("FAIL e2e-mod：模块区映射失败 errno=%d", errno);
    memset(g_marea, 0xC0, UN); memset(g_marea + UN, 0x44, UN); for (int u = 2; u <= 4; u++) memset(g_marea + (size_t)u * UN, 0x11 + u - 2, UN);
    if (mprotect(g_marea, UN, PROT_READ | PROT_EXEC) || mprotect(g_marea + 7 * UN, UN, PROT_NONE)) DIE("FAIL e2e-mod：设权限失败 errno=%d", errno);
}
static int mod_case(const char *name) {
    const int sw = !strcmp(name, "e2e-mod-swap"), ze = !strcmp(name, "e2e-mod-zeroed"), rf = !strcmp(name, "e2e-mod-resfail");
    if (sw && no_swap()) return 77;
    uint8_t *r = mmap(NULL, (NU + MU + 1) * UN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (r == MAP_FAILED) DIE("FAIL %s：占位失败", name);
    g_win = (uint8_t *)(((uintptr_t)r + UN - 1) & ~(uintptr_t)(UN - 1)); g_marea = g_win + NU * UN; g_mareas = MU * UN;
    mod_load(); memset(g_marea + 2 * UN, 0x22, UN); memset(g_marea + 5 * UN, 0x33, UN); if (ze) memset(g_marea + 4 * UN, 0, UN);
    static uint8_t want[MU * UN]; memcpy(want, g_marea, (MU - 1) * UN);
    // 私有匿名换出后页表报「在交换区」（pm_present 不会到 0），这里只核共享的 2–6
    if (sw) { madvise(g_marea + UN, UN, MADV_PAGEOUT);
              for (int u = 2; u <= 6; u++) if (pageout(g_marea + (size_t)u * UN, UN)) { fprintf(stderr, "未测：主机换不出共享匿名页（单元 %d）\n", u); return 77; } }
    char dir[] = "/tmp/s2a-snap-e2e-XXXXXX"; if (!mkdtemp(dir)) DIE("FAIL %s：mkdtemp", name);
    uint64_t raw = 0, comp = 0, lraw = 0; int nreg = 0; FILE *f = open_in(dir, "mem2.bin", "wb");
    log_begin(); g_pm_fail = rf; int dr = !f || dump_mem(f, &raw, &comp, &nreg) || close_sync(f); g_pm_fail = 0; log_end();
    if (dr) DIE("FAIL %s：dump_mem 失败", name);
    if (!strstr(g_log, "查驻留失败") != !rf) DIE("FAIL %s：日志里「查驻留失败」的红%s", name, rf ? "没打（整段没存要报出来）" : "不该出现");
    if (rf) { s2a_snap_rmtree(dir); printf("PASS %s：查驻留失败打了红\n", name); return 0; }
    if (ze && g_ndup) DIE("FAIL %s：模块区零页进了去重（%llu 页）：大 .bss 会逐页建别名", name, (unsigned long long)g_ndup);
    side_files(dir);
    int has[MU] = {0}; { s2a_memrec *rv; int nr; uint64_t rr, mc; char me[256]; char p[256]; snprintf(p, sizeof p, "%s/mem2.bin", dir); int fd = open(p, O_RDONLY);
        if (fd < 0 || s2a_memfile_index(fd, &rv, &nr, &rr, &mc, me, sizeof me)) DIE("FAIL %s：mem2.bin 读不了", name);
        for (int u = 0; u < MU; u++) { uint64_t a = (uint64_t)(uintptr_t)(g_marea + (size_t)u * UN);
            for (int i = 0; i < nr; i++) has[u] |= a >= rv[i].a && a < rv[i].a + rv[i].n;
            for (size_t i = 0; i < g_ndup; i++) has[u] |= a == g_dup[i].dst; }
        free(rv); close(fd); }
    mod_load();   // 恢复进程：同一落点重装模块
    if (load_mem(dir, &lraw)) DIE("FAIL %s：load_mem 失败", name);
    s2a_snap_rmtree(dir);
    for (int u = 0; u < MU - 1; u++) { const uint8_t *g = g_marea + (size_t)u * UN, *w = want + (size_t)u * UN; if (!memcmp(g, w, UN)) continue;
        size_t o = 0; while (g[o] == w[o]) o++;
        DIE("FAIL %s：模块单元 %d（%s）载回后不对：偏移 %#zx 期望 0x%02x 实得 0x%02x", name, u, u < 2 ? "代码 / 只读" : u < 5 ? ".data" : ".bss", o, w[o], g[o]); }
    for (int u = 0; u < MU; u++) if (has[u] != (u >= 1 && u <= 6)) DIE("FAIL %s：模块单元 %d %s", name, u, has[u] ? "不该存（代码 / PROT_NONE 空隙）却有记录" : "没有记录（可读段每个单元都要存）");
    for (int u = 0; u < MU; u += 7) { snap_region_obj q; if (snap_plat_region_obj((uint64_t)(uintptr_t)(g_marea + (size_t)u * UN), &q) || q.prot != (u ? 0u : 5u)) DIE("FAIL %s：单元 %d 的权限被恢复改了", name, u); }
    printf("PASS %s：模块区 %d 个单元逐字节相同；mem2 原长 %llu KB、去重 %llu 页\n", name, MU - 1, (unsigned long long)(raw >> 10), (unsigned long long)g_ndup);
    return 0;
}

// 判重时源页不在当前块（e2e-dup）。窗口里各段权限交错、互不并段，跨段的源页都不在当前块里：
//   [0, 4) rw-：1 = X、2 = C；[4, 8) r--：5 = Y（与 C 同哈希、内容不同）、6 = X；[8, 12) ---：9 = P（源页不可读）；
//   [12, 16) rw-：13 = H（只映射第一个宿主页，后面是没映射的空隙）；[16, 20) r--：17 = P、18 = H（空隙处为零）；[20, 40) 占位
//   期望：存 5 个单元（1、2、5、9、13），去重 3 页（6→1、17→9、18→13），Y 自己有记录；载回后逐字节等于存之前。
//   跨块比对 4 次：X、C 可读，快速比对；P、H 读不满一页，退回别名。快速比对另由 process_vm_readv 的包装独立数，不只看日志
static void dup_pat(uint8_t *p, uint64_t s) { uint64_t *q = (uint64_t *)p; for (size_t i = 0; i < UN / 8; i++) q[i] = (i + 1) * (2 * s + 1) * 0x9E3779B97F4A7C15ull; }
static int dup_case(const char *name) {
    const size_t hp = (size_t)sysconf(_SC_PAGESIZE); if (hp >= UN) { fprintf(stderr, "未测：宿主页 %zu 字节，单元里造不出空隙\n", hp); return 77; }
    uint8_t *r = mmap(NULL, (NU + 1) * UN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (r == MAP_FAILED) DIE("FAIL %s：占位失败", name);
    g_win = (uint8_t *)(((uintptr_t)r + UN - 1) & ~(uintptr_t)(UN - 1)); uint8_t *u[20]; for (int i = 0; i < 20; i++) u[i] = g_win + (size_t)i * UN;
    g_fd1 = memfd_create("s2a-guest", MFD_CLOEXEC);
    if (g_fd1 < 0 || ftruncate(g_fd1, (off_t)(20 * UN)) || mmap(g_win, 20 * UN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, g_fd1, 0) != g_win) DIE("FAIL %s：窗口映射失败 errno=%d", name, errno);
    dup_pat(u[1], 1); dup_pat(u[2], 2); dup_pat(u[5], 2); dup_pat(u[6], 1); dup_pat(u[9], 3); dup_pat(u[13], 4); dup_pat(u[17], 3); dup_pat(u[18], 4);
    memset(u[13] + hp, 0, UN - hp); memset(u[18] + hp, 0, UN - hp);
    // 造碰撞：page_hash 第 0 路是 h = (h ^ q) * 奇数。改 Y 的第 0 个字，再让第 4 个字补回两边 h 之差，之后每一步都相同
    { uint64_t *c = (uint64_t *)u[2], *y = (uint64_t *)u[5]; const uint64_t h = 0x243F6A8885A308D3ull, k = 0x9E3779B97F4A7C15ull; y[0] ^= 1; y[4] ^= ((h ^ c[0]) * k) ^ ((h ^ y[0]) * k); }
    if (page_hash(u[2]) != page_hash(u[5]) || !memcmp(u[2], u[5], UN)) DIE("FAIL %s：碰撞对没造出来（page_hash 改了？）", name);
    static uint8_t want[20 * UN], got[20 * UN]; memcpy(want, g_win, sizeof want);
    if (munmap(u[13] + hp, UN - hp) || mprotect(u[4], 4 * UN, PROT_READ) || mprotect(u[8], 4 * UN, PROT_NONE) || mprotect(u[16], 4 * UN, PROT_READ)) DIE("FAIL %s：摆段失败 errno=%d", name, errno);
    g_rd_at[0] = u[1]; g_rd_at[1] = u[2];
    char dir[] = "/tmp/s2a-snap-e2e-XXXXXX"; if (!mkdtemp(dir)) DIE("FAIL %s：mkdtemp", name);
    uint64_t raw = 0, comp = 0, lraw = 0; int nreg = 0; FILE *f = open_in(dir, "mem2.bin", "wb");
    log_begin(); int dr = !f || dump_mem(f, &raw, &comp, &nreg) || close_sync(f); log_end(); if (dr) DIE("FAIL %s：dump_mem 失败", name);
    static const int pair[3][2] = {{6, 1}, {17, 9}, {18, 13}}; static const char *const what[3] = {"可读", "不可读", "有空隙"}; int hit[3] = {0};
    for (size_t i = 0; i < g_ndup; i++) { if (g_dup[i].dst == (uint64_t)(uintptr_t)u[5]) DIE("FAIL %s：同哈希、内容不同的页被当成重复（丢数据）", name);
        for (int k = 0; k < 3; k++) hit[k] |= g_dup[i].dst == (uint64_t)(uintptr_t)u[pair[k][0]] && g_dup[i].src == (uint64_t)(uintptr_t)u[pair[k][1]]; }
    for (int k = 0; k < 3; k++) if (!hit[k]) DIE("FAIL %s：源页%s的重复页没去重", name, what[k]);
    if (g_ndup != 3 || raw != 5 * UN) DIE("FAIL %s：去重 %zu 页（期望 3）、原长 %llu 字节（期望 %zu = 5 个单元）", name, g_ndup, (unsigned long long)raw, 5 * UN);
    side_files(dir);
    // 恢复进程：新背板，整段可写
    close(g_fd1); g_fd1 = memfd_create("s2a-guest", MFD_CLOEXEC);
    if (g_fd1 < 0 || ftruncate(g_fd1, (off_t)(20 * UN)) || mmap(g_win, 20 * UN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, g_fd1, 0) != g_win) DIE("FAIL %s：重映射失败 errno=%d", name, errno);
    if (load_mem(dir, &lraw)) DIE("FAIL %s：load_mem 失败", name);
    s2a_snap_rmtree(dir); memcpy(got, g_win, sizeof got);
    for (size_t o = 0; o < sizeof got; o++) if (got[o] != want[o]) DIE("FAIL %s：单元 %zu 载回后不对：偏移 %#zx 期望 0x%02x 实得 0x%02x", name, o / UN, o % UN, want[o], got[o]);
    if (g_rd_full[0] != 1 || g_rd_full[1] != 1) DIE("FAIL %s：没走快速比对：可读源页整页读 %d / %d 次，期望各 1 次（每页单独建别名、各读一遍 maps）", name, g_rd_full[0], g_rd_full[1]);
    if (!strstr(g_log, "跨块快速比对 2 次、退回别名 2 次")) DIE("FAIL %s：判重日志里的次数不对，期望「跨块快速比对 2 次、退回别名 2 次」", name);
    printf("PASS %s：去重 3 页、碰撞页另存、载回逐字节相同；快速比对 2 次、退回别名 2 次\n", name); return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "e2e-dup")) return dup_case(argv[1]);
    if (argc == 2 && (!strcmp(argv[1], "e2e-mod-swap") || !strcmp(argv[1], "e2e-mod-zeroed") || !strcmp(argv[1], "e2e-mod-resfail"))) return mod_case(argv[1]);
    if (argc < 2 || (strcmp(argv[1], "e2e") && strcmp(argv[1], "e2e-resident") && strcmp(argv[1], "e2e-seekfail") && strcmp(argv[1], "e2e-alias") && strcmp(argv[1], "e2e-bmiss")))
        DIE("用法：%s e2e|e2e-resident|e2e-seekfail|e2e-alias|e2e-bmiss|e2e-mod-swap|e2e-mod-zeroed|e2e-mod-resfail|e2e-dup", argv[0]);
    const int bm = !strcmp(argv[1], "e2e-bmiss"), out = strcmp(argv[1], "e2e-resident") && !bm, sf = !strcmp(argv[1], "e2e-seekfail"), al = !strcmp(argv[1], "e2e-alias"); long hp = sysconf(_SC_PAGESIZE);
    if (out && no_swap()) return 77;
    uint8_t *r = mmap(NULL, (NU + 1) * UN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (r == MAP_FAILED) DIE("FAIL e2e：占位失败");
    g_win = (uint8_t *)(((uintptr_t)r + UN - 1) & ~(uintptr_t)(UN - 1));
    map_layout();
    memset(g_win, 0x11, UN); memset(g_win + UN, 0x22, UN); memset(g_win + 3 * UN, 0, UN); memset(g_win + 4 * UN, 0x22, UN);
    memset(g_win + 5 * UN + 2 * (size_t)hp, 0x55, (size_t)hp); memset(g_win + 10 * UN, 0xAA, UN);
    memset(g_win + 17 * UN, 0x77, UN); memset(g_win + 20 * UN, 0x88, UN); memset(g_win + 25 * UN, 0x99, UN);
    memset(g_win + 33 * UN, 0xC3, UN); memset(g_win + 35 * UN, 0x5A, UN); memset(g_win + 36 * UN, 0xE7, UN);
    uint8_t *want = malloc(NU * UN);
    for (int u = 0; u < NU; u++) { if (!is_data_unit(u)) continue; off_t o; int fd = unit_fd(u, &o); if (pread(fd, want + u * UN, UN, o) != (ssize_t)UN) DIE("FAIL e2e：pread 期望值失败"); }
    if (hole_allocated() >= 0) DIE("FAIL e2e：夹具自己把空洞单元 %d 分配了", hole_allocated());
    static const int po_all[] = {0, 3, 4, 5, 17, 25, 33, 35, -1}, po_alias[] = {33, 35, -1}; const int *po = al ? po_alias : po_all;
    if (out) for (size_t k = 0; po[k] >= 0; k++) if (pageout(g_win + po[k] * UN, UN)) { fprintf(stderr, "未测：主机换不出 memfd 共享页（单元 %d）\n", po[k]); return 77; }
    if (mprotect(g_win + 32 * UN, 8 * UN, PROT_NONE)) DIE("FAIL e2e：别名段设不可访问失败 errno=%d", errno);   // 换出之后再设（同写跟踪：页已写过、后来被保护）
    if (bm) { int xf = memfd_create("s2a-guest", MFD_CLOEXEC); if (xf < 0 || ftruncate(xf, (off_t)UN) || mmap(NULL, UN, PROT_READ | PROT_WRITE, MAP_SHARED, xf, 0) == MAP_FAILED)
                  DIE("FAIL e2e-bmiss：多一段 s2a-guest 映射建不出 errno=%d", errno); }   // 访问器不报这个 fd
    char dir[] = "/tmp/s2a-snap-e2e-XXXXXX"; if (!mkdtemp(dir)) DIE("FAIL e2e：mkdtemp");
    // 存：同 snap_take_ 写 mem2.bin 与 memdup.bin
    uint64_t raw = 0, comp = 0; int nreg = 0; FILE *f = open_in(dir, "mem2.bin", "wb");
    log_begin(); g_seek_fail = sf; int dr = !f || dump_mem(f, &raw, &comp, &nreg) || close_sync(f); g_seek_fail = 0; log_end();
    if (dr) DIE("FAIL e2e：dump_mem 失败");
    if (!strstr(g_log, "背板按块查数据区失败") != !sf) DIE("FAIL %s：日志里「背板按块查数据区失败」的红%s", argv[1], sf ? "没打（按块查失败要报出来）" : "不该出现");
    if (!strstr(g_log, "对不上背板描述符") != !bm) DIE("FAIL %s：日志里「对不上背板描述符」的红%s", argv[1], bm ? "没打（访问器不报的 s2a-guest 段要报出来）" : "不该出现");
    { int h = hole_allocated(); if (h >= 0) DIE("FAIL %s：存档把整单元空洞 %d 读成了实页（背板多分配；真机上是整个堆的空洞）", argv[1], h); }
    if (sf) { if (raw != 4 * UN) DIE("FAIL e2e-seekfail：mem2 记录原长合计 %llu 字节，期望 %zu（只按页表挑：驻留的 1、10、20、36）", (unsigned long long)raw, 4 * UN);
              printf("PASS e2e-seekfail：按块查失败时只按页表挑（原长 %llu KB），空洞单元没被分配\n", (unsigned long long)(raw >> 10)); return 0; }
    const uint64_t ndup = g_ndup; side_files(dir);
    // 恢复进程：新背板（全是空洞），同一布局
    close(g_fd1); close(g_fd2); munmap(g_win, NU * UN);
    if (mmap(g_win, NU * UN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != g_win) DIE("FAIL e2e：重占位失败");
    map_layout();
    uint64_t lraw = 0; if (load_mem(dir, &lraw)) DIE("FAIL e2e：load_mem 失败");
    s2a_snap_rmtree(dir);
    static uint8_t got[UN]; int ncmp = 0;
    for (int u = 0; u < NU; u++) { if (!is_data_unit(u)) continue; off_t uo; int fd = unit_fd(u, &uo); ncmp++;
        if (pread(fd, got, UN, uo) != (ssize_t)UN) DIE("FAIL %s：载回后 pread 单元 %d 失败", argv[1], u);
        if (!memcmp(got, want + u * UN, UN)) continue;
        size_t o = 0; while (got[o] == want[u * UN + o]) o++;
        DIE("FAIL %s：单元 %d 载回后不对：偏移 %#zx 期望 0x%02x 实得 0x%02x（%s）", argv[1], u, o, want[u * UN + o], got[o],
            !out ? "驻留单元" : u >= 32 ? "别名段（文件偏移 ≠ 地址、存档时不可访问）换出过的单元没存" : "存档前换出过的单元按页表不报、没存");
    }
    if (raw != 10 * UN || ndup != 1) DIE("FAIL %s：mem2 记录原长合计 %llu 字节（期望 %zu = 10 个单元：空洞、全零不存）、去重 %llu 页（期望 1）", argv[1], (unsigned long long)raw, 10 * UN, (unsigned long long)ndup);
    printf("PASS %s：%d 个单元逐字节相同；mem2 原长 %llu KB、压后 %llu KB、去重 %llu 页\n", argv[1], ncmp, (unsigned long long)(raw >> 10), (unsigned long long)(comp >> 10), (unsigned long long)ndup);
    return 0;
}
