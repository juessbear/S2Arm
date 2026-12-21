// 即时存档地址固定：安卓窗口构造期（vawin_android.inc vawin_reserve）按开关 / 快照清单定落点。
//   环境变量由 run_snap_pin.py 每个用例起新进程时设；用例名由 argv[1] 选，失败 return 1 并往 stderr 打一行原因。构造期日志（LOG）也写 stderr。
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifdef S2A_TEST_MUTANT   // 负对照：run_snap_pin.py 把 .inc 里的 s2a_android_reserve_at( 换成这个会覆盖已有映射的占法
static int mutant_fixed_at(uint64_t at, size_t size, void **out) {
    void *p = mmap((void *)(uintptr_t)at, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
    *out = p == MAP_FAILED ? NULL : p;
    return p == MAP_FAILED ? errno : 0;
}
#endif
#ifndef S2A_TEST_VAWIN_INC
#define S2A_TEST_VAWIN_INC "../../native/runtime/platform/vawin_android.inc"
#endif
#include S2A_TEST_VAWIN_INC
#include "memory.h"

#define GIB (1ull << 30)
#define MIB (1ull << 20)
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; } } while (0)

// 平台替身：与生产 plat_android.c 相同，转到 s2a_android_reserve。
size_t plat_page_size(void) { return (size_t)sysconf(_SC_PAGESIZE); }
int plat_vm_reserve(size_t size, size_t alignment, uint64_t limit, void **out) {
    if (!out) return EINVAL;
    void *p = NULL;
    int e = s2a_android_reserve(size, alignment, limit, &p);
    if (!e) *out = p;
    return e;
}

// S2A_TEST_BUSY=<十六进制地址>[,<十六进制地址>…]：早于窗口构造（101）在每个地址放一页可写映射、写满 0x5a，模拟别人先占着（busy_intact 只核第一页）。
static uint8_t *g_busy;
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Wprio-ctor-dtor"   // 100 是保留段的最后一档：只为排在窗口构造 101 之前，本测试进程里没有别的 100
__attribute__((constructor(100))) static void busy_page(void) {
    const char *v = getenv("S2A_TEST_BUSY");
    if (!v) return;
    for (char *e; *v; v = *e == ',' ? e + 1 : e) {
        uint64_t at = strtoull(v, &e, 16);
        if (e == v) { fprintf(stderr, "FAIL S2A_TEST_BUSY 格式不对\n"); _exit(3); }
        void *p = mmap((void *)(uintptr_t)at, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p != (void *)(uintptr_t)at) { fprintf(stderr, "FAIL 占位页 %#llx 放不下\n", (unsigned long long)at); _exit(3); }
        memset(p, 0x5a, 4096);
        if (!g_busy) g_busy = p;
    }
}
static int busy_intact(void) {
    if (!g_busy) return 0;
    // 页被盖成不可访问时直接读会 SIGSEGV，改经管道让内核去读：不可读回 EFAULT，按「没保住」处理
    int fd[2]; if (pipe(fd)) return 0;
    unsigned char back[4096]; int ok = write(fd[1], g_busy, 4096) == 4096 && read(fd[0], back, 4096) == 4096;
    close(fd[0]); close(fd[1]);
    for (int i = 0; ok && i < 4096; i++) if (back[i] != 0x5a) ok = 0;
    return ok;
}
static int mapped(uint64_t a) { unsigned char v; return !mincore((void *)(uintptr_t)a, plat_page_size(), &v); }

static uint64_t win_base(void) { uint64_t b, s; s2a_window_get(&b, &s); return b; }
static uint64_t win_size(void) { uint64_t b, s; s2a_window_get(&b, &s); return s; }
static void print_layout(void) {
    uint64_t cb, cu, vu, ml = 0, mn = 0; s2a_snap_arena_get(&cb, &cu, &vu); s2a_snap_mod_range(&ml, &mn);
    printf("win=%#llx ca=%#llx mod=%#llx\n", (unsigned long long)win_base(), (unsigned long long)cb, (unsigned long long)ml);
}
// [lo, hi) 整段都在 maps 里、权限都是 ---p（本进程的不可访问保留，中间没有洞）
struct none_walk { uint64_t lo, hi, next; int bad; };
static void none_visit(uint64_t lo, uint64_t hi, const char prot[4], void *arg) {
    struct none_walk *w = arg;
    if (hi <= w->next || lo >= w->hi) return;
    if (lo > w->next || memcmp(prot, "---p", 4)) w->bad = 1;
    w->next = hi;
}
static int reserved_none(uint64_t lo, uint64_t n) {
    struct none_walk w = {lo, lo + n, lo, 0};
    return !read_maps(none_visit, &w) && !w.bad && w.next >= w.hi;
}

static int t_off(void) {   // 开关关（含 true / on / 01 / 0）：不占区
    CHECK(s2a_window_ok());
    CHECK(s2a_snap_arena_len() == 0);
    CHECK(s2a_cmd_arena_map(1) == NULL);
    CHECK(s2a_vp_arena_map(1) == NULL);
    return 0;
}

static int t_pin(void) {
    CHECK(s2a_window_ok());
    uint64_t b = win_base();
    CHECK(b == 0x1000000000ull);
    CHECK(win_size() == S2A_WIN_SIZE);
    CHECK(s2a_snap_arena_len() == 65 * GIB);
    uint8_t *c = s2a_cmd_arena_map(100);
    CHECK((uint64_t)(uintptr_t)c == b + S2A_WIN_SIZE);
    memset(c, 0xa5, 100);
    CHECK(c[99] == 0xa5);
    CHECK((uint64_t)(uintptr_t)s2a_vp_arena_map(MIB) == b + S2A_WIN_SIZE + GIB);
    uint64_t mod = b + S2A_WIN_SIZE + GIB + 64 * GIB, ml = 0, mn = 1;
    CHECK(reserved_none(mod, 4 * GIB));                        // 模块区：块里虚拟池区之后的 4 GiB，PROT_NONE 保留
    CHECK(s2a_snap_mod_range(&ml, &mn) == 1 && ml == mod && mn == 0);
    CHECK((uint64_t)(uintptr_t)s2a_mod_arena_take(3 * MIB) == mod);
    CHECK((uint64_t)(uintptr_t)s2a_mod_arena_take(MIB) == mod + 4 * MIB);   // 按 2 MB 对齐切
    CHECK(s2a_mod_arena_has((void *)(uintptr_t)mod, 4 * GIB) && !s2a_mod_arena_has((void *)(uintptr_t)mod, 4 * GIB + 1));
    CHECK(s2a_snap_mod_range(&ml, &mn) == 1 && ml == mod && mn == 6 * MIB);
    print_layout();
    return 0;
}

static int t_mod_arena_full(void) {   // 切满：回 NULL、打红、这一局关存档（原因 = 地址）
    CHECK(s2a_window_ok());
    CHECK(s2a_mod_arena_take(4 * GIB + 2 * MIB) == NULL);
    CHECK(s2a_snap_off_reason() == S2A_SNAP_OFF_ADDRESS);
    CHECK(s2a_mod_arena_take(4 * GIB) != NULL);   // 没切出去的还在：整 4 GiB 仍能一次切
    return 0;
}

static int t_mod_arena_huge(void) {   // len 大于模块区（按 2 MB 取整会回绕成 0）：同切满，回 NULL、关存档，游标不动
    CHECK(s2a_window_ok());
    CHECK(s2a_mod_arena_take(UINT64_MAX) == NULL);
    CHECK(s2a_mod_arena_take(UINT64_MAX - MIB) == NULL);
    CHECK(s2a_snap_off_reason() == S2A_SNAP_OFF_ADDRESS);
    uint64_t ml = 0, mn = 1;
    CHECK(s2a_snap_mod_range(&ml, &mn) == 1 && mn == 0);
    return 0;
}

static int t_mod_arena_none(void) {   // 开快照但整块占不到：没有模块区，构造期关存档
    CHECK(s2a_window_ok());
    uint64_t ml, mn;
    CHECK(s2a_snap_mod_range(&ml, &mn) == 0);
    CHECK(s2a_mod_arena_take(MIB) == NULL);
    CHECK(s2a_snap_off_reason() == S2A_SNAP_OFF_ADDRESS);
    return 0;
}

static int t_pin_busy(void) {
    CHECK(s2a_window_ok());
    CHECK(win_base() == 0x2000000000ull);
    CHECK(s2a_snap_arena_len() == 65 * GIB);
    CHECK(busy_intact());
    return 0;
}

static int t_trim_keeps_arena(void) {
    CHECK(s2a_window_ok());
    uint64_t b = win_base(), ca = b + S2A_WIN_SIZE, pg = plat_page_size();
    s2a_window_trim(S2A_WIN_SIZE - GIB);
    CHECK(win_size() == S2A_WIN_SIZE - GIB);
    CHECK(!mapped(b + S2A_WIN_SIZE - GIB));   // 窗口尾部确实还了
    CHECK(!mapped(ca - pg));
    CHECK(mapped(ca));                         // 紧接其后的区仍是本进程的保留
    CHECK(mapped(ca + 65 * GIB - pg));
    uint8_t *c = s2a_cmd_arena_map(1);
    CHECK((uint64_t)(uintptr_t)c == ca);
    c[0] = 0x11;
    CHECK(c[0] == 0x11);
    return 0;
}

static uint64_t man_ca(void) { return 0x2000000000ull + S2A_WIN_SIZE; }

static int t_restore(void) {
    CHECK(s2a_window_ok());
    CHECK(win_base() == 0x2000000000ull);
    CHECK(win_size() == S2A_WIN_SIZE);   // 不是清单里收尾后的 0x1000000000
    CHECK(s2a_snap_arena_len() == 2 * GIB);
    CHECK((uint64_t)(uintptr_t)s2a_cmd_arena_map(1) == man_ca());
    uint64_t mod = man_ca() + 2 * GIB, ml = 0, mn = 0;   // 清单「命令记录区」at + len
    CHECK(reserved_none(mod, 4 * GIB));
    CHECK(s2a_snap_mod_range(&ml, &mn) == 1 && ml == mod);
    CHECK((uint64_t)(uintptr_t)s2a_mod_arena_take(1) == mod);
    CHECK(s2a_snap_off_reason() == 0);
    return 0;
}

static int t_restore_mod_busy(void) {   // 模块区被占：不占、不盖占位页，模块退回任意放
    CHECK(s2a_window_ok());
    CHECK(busy_intact());
    CHECK((uint64_t)(uintptr_t)s2a_cmd_arena_map(1) == man_ca());
    uint64_t ml, mn;
    CHECK(s2a_snap_mod_range(&ml, &mn) == 0);
    CHECK(s2a_mod_arena_take(MIB) == NULL);
    return 0;
}

static int t_restore_busy(void) {
    CHECK(s2a_window_ok());
    CHECK(busy_intact());   // 先核占位页没被盖（真正的危害），再核窗口落点
    CHECK(win_base() != 0x2000000000ull);
    return 0;
}

static int t_restore_ca_busy(void) {
    CHECK(s2a_window_ok());
    CHECK(win_base() == 0x2000000000ull);
    CHECK(s2a_snap_arena_len() == 0);
    CHECK(busy_intact());
    return 0;
}

static int t_restore_noman(void) {
    CHECK(s2a_window_ok());
    CHECK(s2a_snap_arena_len() == 0);
    return 0;
}

// 构造期这几行打的时候安卓会话日志还没开（真机上进 stderr 就丢了，026f024f8 U2）：会话日志开了以后 s2a_snap_addr_report 要原样补打。
//   这里把日志 fd 换成临时文件当「会话日志」，补打后核文件里有开关来源行和确定基址行，且补打只打一遍
int s2a_snap_addr_report(void);
static int t_report(void) {
    char path[] = "/tmp/s2a-snap-report-XXXXXX"; int fd = mkstemp(path), keep = g_s2a_logfd;
    CHECK(fd >= 0); unlink(path);
    g_s2a_logfd = fd; int n = s2a_snap_addr_report(); n += s2a_snap_addr_report(); g_s2a_logfd = keep;
    char buf[4096] = {0}; CHECK(lseek(fd, 0, SEEK_SET) == 0); ssize_t got = read(fd, buf, sizeof buf - 1); close(fd);
    CHECK(got > 0);
    fprintf(stderr, "补打：%s", buf);
    CHECK(n == 2);   // 两行，第二次调用不再打
    CHECK(strstr(buf, "即时存档：开关 开（依据 玩家设置 S2A_SNAP_MODE=1）") != NULL);
    CHECK(strstr(buf, "即时存档地址：确定基址第 1 档") != NULL);
    return 0;
}
static int t_report_off(void) {   // 开关关、不是恢复局：构造期什么都没打，补打也什么都不打
    CHECK(s2a_snap_addr_report() == 0);
    return 0;
}

int main(int argc, char **argv) {
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        {"off", t_off}, {"pin", t_pin}, {"pin-busy", t_pin_busy}, {"trim-keeps-arena", t_trim_keeps_arena},
        {"restore", t_restore}, {"restore-busy", t_restore_busy}, {"restore-ca-busy", t_restore_ca_busy},
        {"restore-noman", t_restore_noman}, {"restore-mod-busy", t_restore_mod_busy},
        {"report", t_report}, {"report-off", t_report_off},
        {"mod-arena-full", t_mod_arena_full}, {"mod-arena-huge", t_mod_arena_huge}, {"mod-arena-none", t_mod_arena_none},
    };
    if (argc != 2) { fprintf(stderr, "用法: %s <用例>\n", argv[0]); return 2; }
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++)
        if (!strcmp(argv[1], cases[i].name)) return cases[i].fn();
    fprintf(stderr, "未知用例 %s\n", argv[1]);
    return 2;
}
