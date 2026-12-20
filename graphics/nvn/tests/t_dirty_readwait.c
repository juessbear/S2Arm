// 回写读时等（graphics/nvn/gfx/nvn/nvn_dirty.c nvn_dirty_rw_*）单测：真的 PROT_NONE、真的缺页，期望值手算，不由被测实现推出。
// 场景：跨帧重叠放行时，GPU 还没落地的线性回写目标所在页先加读保护；游戏代码读到那页 → 在缺页里等那次提交落地再重执行，
//   读到的是落地后的值；宿主代码（完成回调写事件 / 解码线程）碰到只解除、不等；等过上限报红后继续等——宁可慢，不静默读到旧值。
#include "../gfx/nvn/nvn_dirty.h"
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <stdlib.h>
#include <errno.h>

static int (*g_hook)(void *, int, void *);
void dm_fault_hook_register(int (*fn)(void *addr, int is_write, void *uc)) { g_hook = fn; }
static void (*g_prep)(void *, size_t);
void dm_guest_write_prep_register(void (*fn)(void *addr, size_t len)) { g_prep = fn; }
void dm_log(const char *fmt, ...) { (void)fmt; }

static int g_guest = 1;   // 1 = 缺页算游戏代码（要等），0 = 宿主代码（只解除）
struct module; struct module *module_of(const void *p) { (void)p; return g_guest ? (struct module *)1 : 0; }

static volatile int g_done;
static int done_stub(uint64_t f) { (void)f; return __atomic_load_n(&g_done, __ATOMIC_ACQUIRE); }

static volatile int g_is_write;
static void on_sig(int s, siginfo_t *si, void *uc) { if (g_hook && g_hook(si->si_addr, g_is_write, uc)) return; signal(s, SIG_DFL); }

static int fails;
#define CK(c, ...) do { if (!(c)) { fails++; printf("✗ "); printf(__VA_ARGS__); printf("\n"); fflush(stdout); } } while (0)

static uint64_t now_us(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000; }

// 同一个文件映射两次：a 交给写跟踪（会被 PROT_NONE），b 当「GPU 写」的通道（写 b 不碰 a 的页保护，物理页是同一份）
static uint8_t *g_a, *g_b;
static int map_twice(size_t n) {
    char path[] = "/tmp/t_dirty_readwait_XXXXXX";
    int fd = mkstemp(path); if (fd < 0) return 0; unlink(path);
    if (ftruncate(fd, (off_t)n)) { close(fd); return 0; }
    g_a = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    g_b = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    return g_a && g_a != MAP_FAILED && g_b && g_b != MAP_FAILED;
}
struct thr_arg { long delay_us; uint8_t *b; size_t off; uint8_t val; };
static void *land_after(void *p) {   // 「GPU 落地」：延迟写 b（另一份映射），然后发布完成序号
    struct thr_arg *a = p;
    struct timespec ts = {a->delay_us / 1000000, (a->delay_us % 1000000) * 1000};
    nanosleep(&ts, NULL);
    a->b[a->off] = a->val;
    __atomic_store_n(&g_done, 1, __ATOMIC_RELEASE);
    return NULL;
}
// 页的实际保护（不经被测实现）：内核替用户态读 / 写这一字节，不可访问时回 EFAULT，不触发信号
static int can_read(const void *p) { int fd[2]; if (pipe(fd)) return -1; ssize_t n = write(fd[1], p, 1); close(fd[0]); close(fd[1]); return n == 1; }   // 管道真的从用户页拷（/dev/null 不读内容）
// 缺页处理打的「缺页重执行」红行走宿主日志 fd（g_s2a_logfd，runtime/src/native.h 的弱定义；安卓上是会话日志文件的直写 fd，不经 fd 2 的异步转写）：
//   临时换成一个文件，事后读回（同时原样印出来留档）。fd 2 不截：红行落到 fd 2 就读不到，算不符
extern int g_s2a_logfd;
static char g_err[8192];
static int g_cap_fd;
static int cap_begin(void) { char path[] = "/tmp/t_dirty_rx_XXXXXX"; g_cap_fd = mkstemp(path); unlink(path); int save = g_s2a_logfd; g_s2a_logfd = g_cap_fd; return save; }
static void cap_end(int save) { g_s2a_logfd = save; lseek(g_cap_fd, 0, SEEK_SET); ssize_t n = read(g_cap_fd, g_err, sizeof g_err - 1); g_err[n > 0 ? n : 0] = 0; close(g_cap_fd); if (g_err[0]) printf("  [日志 fd] %s", g_err); }
static uint64_t st(int i) { uint64_t v[NVN_DIRTY_RW_ST_N]; nvn_dirty_rw_stats(v); return v[i]; }

int main(void) {
    struct sigaction sa = {0}; sa.sa_sigaction = on_sig; sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);
    const size_t pg = (size_t)getpagesize(), n = 10 * pg;
    CK(map_twice(n), "两次映射同一文件（GPU 写通道）");
    if (fails) return 1;
    nvn_dirty_add_range(g_a, n);
    nvn_dirty_rw_enable(done_stub);
    // ① 游戏代码读到还没落地的回写目标：缺页里等到落地，读到落地后的值（改前：页没被保护，直接读到旧值 0）
    __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
    g_guest = 1; g_is_write = 0;
    CK(nvn_dirty_rw_arm(g_a + 64, 64, 7) == 1, "武装 64 字节（跟踪范围内）");
    { pthread_t th; struct thr_arg a = {20000, g_b, 64, 0xAB}; pthread_create(&th, NULL, land_after, &a);
      const uint64_t t0 = now_us(); volatile uint8_t v = g_a[64]; const uint64_t us = now_us() - t0;
      pthread_join(th, NULL);
      CK(v == 0xAB, "游戏读到落地后的值（实得 %#x）", (unsigned)v);
      CK(us >= 15000, "等到落地才重执行（等了 %llu 微秒，期望 ≥ 15000）", (unsigned long long)us);
      CK(st(NVN_DIRTY_RW_ARM) == 1 && st(NVN_DIRTY_RW_WAIT_N) == 1 && st(NVN_DIRTY_RW_TIMEOUT) == 0, "读数：武装 1、真等 1、超时 0"); }
    // ② 宿主代码（完成回调写事件等）碰到被武装的页：只解除、不等，写入照常落地（读到的是当前值，GPU 还没落地就是旧值）
    __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
    g_guest = 0;
    CK(nvn_dirty_rw_arm(g_a + 128, 64, 9) == 1, "再武装 64 字节");
    { const uint64_t w0 = st(NVN_DIRTY_RW_WAIT_N); volatile uint8_t v = g_a[128];
      CK(v == 0x00, "宿主读到的是当前值（没等，实得 %#x）", (unsigned)v);
      CK(st(NVN_DIRTY_RW_HOST) == 1 && st(NVN_DIRTY_RW_WAIT_N) == w0, "读数：宿主只解除 1 次、真等不增");
      g_b[128] = 0x5A; }   // 解除后宿主写入照常落地
    // ③ 等过上限（100 毫秒）：报红、继续等，落地后重执行读到新值——不静默读旧值
    __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
    g_guest = 1;
    CK(nvn_dirty_rw_arm(g_a + 192, 64, 11) == 1, "武装第三块");
    { const uint64_t to0 = st(NVN_DIRTY_RW_TIMEOUT);
      pthread_t th; struct thr_arg a = {200000, g_b, 192, 0xC3}; pthread_create(&th, NULL, land_after, &a);
      const uint64_t t0 = now_us(); volatile uint8_t v = g_a[192]; const uint64_t us = now_us() - t0;
      pthread_join(th, NULL);
      CK(v == 0xC3, "超时之后仍然读到落地后的值（实得 %#x）", (unsigned)v);
      CK(us >= 150000, "一直等到落地（等了 %llu 微秒，期望 ≥ 150000）", (unsigned long long)us);
      CK(st(NVN_DIRTY_RW_TIMEOUT) == to0 + 1, "超时读数 +1（报红并继续等）"); }
    // ④ 不在跟踪范围：武装失败（调用方据此改成放行前等那一笔）
    { uint8_t *o = mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
      CK(nvn_dirty_rw_arm(o, 64, 13) == 0, "没登记的内存：武装返回 0"); munmap(o, pg); }
    // ⑤ 这次提交落地：land(fence) 解除它的陷阱，页恢复可读写
    __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
    CK(nvn_dirty_rw_arm(g_a, 64, 15) == 1, "武装第四块");
    nvn_dirty_rw_land(15);
    g_a[0] = 0x77;
    CK(g_a[0] == 0x77, "落地解除后写入不缺页");
    // ⑥ 宿主写前通知（prep_write）：先解除陷阱，写入不等
    __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
    CK(nvn_dirty_rw_arm(g_a + 256, 64, 17) == 1, "武装第五块");
    if (g_prep) g_prep(g_a + 256, 64);
    g_a[256] = 0x99;
    CK(g_a[256] == 0x99, "宿主写前解除后写入不等、落地");
    // ⑦–⑩（12-20 真机 D5 T5）：游戏 ldr x8,[x8,#0xe38]、x8 = 0，SEGV_MAPERR 地址 0xe38，被这里当成「过期的回写读时等」回 1，原地重执行几十秒。
    //   期望手写：缺页只认领武装过、且此刻仍在现存登记范围里的页；不是的回 0（交给后面的处理 / 崩溃报告）。同一线程同一页连续第 2 次：
    //   按账设回保护、打「缺页重执行」红行；第 3 次起回 0，不再空转。
    g_guest = 1;
    {   // ⑦ 第 0 页（空指针 + 小偏移）：从来不在任何范围里（改前：表的空格是 0，第 0 页第一格就「命中」→ 回 1）
        const uint64_t s0 = st(NVN_DIRTY_RW_STALE);
        const int r = g_hook((void *)(uintptr_t)0xe38, 0, NULL);
        CK(r == 0 && st(NVN_DIRTY_RW_STALE) == s0, "⑦ 读缺页地址 0xe38（第 0 页，不在任何登记范围）：期望不认领（0）、过期计数不变 → 实得 %d、过期 +%llu", r, (unsigned long long)(st(NVN_DIRTY_RW_STALE) - s0));
        // ⑦b 第 0 页登记在范围里、但从没武装过：只看「武装过」表（范围检查挡不住），空格 0 不能被当成第 0 页（登记不碰内存，第 0 页不必有映射）
        nvn_dirty_add_range(NULL, pg);
        const int r0 = g_hook((void *)(uintptr_t)0xe38, 0, NULL);
        nvn_dirty_remove_range(NULL);
        CK(r0 == 0 && st(NVN_DIRTY_RW_STALE) == s0, "⑦b 第 0 页在登记范围里、从没武装：期望不认领（0）、过期计数不变 → 实得 %d、过期 +%llu", r0, (unsigned long long)(st(NVN_DIRTY_RW_STALE) - s0));
    }
    {   // ⑧ 武装过、池已注销的页（同址内存另作他用、不可访问）：不在现存范围里。可能是池刚注销、过期读竞争：给一次重执行，
        //   同一线程紧接着再来 = 不是竞争，回 0（改前：只查「武装过」→ 永远回 1；6c92790c6：第一次就回 0）
        uint8_t *q = mmap(NULL, 2 * pg, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        nvn_dirty_add_range(q, 2 * pg);
        __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
        CK(nvn_dirty_rw_arm(q, 64, 21) == 1, "⑧ 前提：武装新池首页");
        nvn_dirty_rw_land(21); nvn_dirty_remove_range(q); mprotect(q, pg, PROT_NONE);
        const int r = g_hook(q, 0, NULL), r2 = g_hook(q, 0, NULL);
        CK(r == 1 && r2 == 0, "⑧ 读缺页落在已注销池的武装过的页：期望 重执行一次（1）/ 再来不认领（0）→ 实得 %d / %d", r, r2);
        uint8_t *o = mmap(NULL, pg, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
        CK(g_hook(o, 0, NULL) == 0, "⑧ 对照：从没登记、从没武装的不可访问页不认领");
        munmap(o, pg); munmap(q, 2 * pg);
    }
    {   // ⑨ 武装、落地解除后，页被背后设成不可访问（账上 NONE = 可读写）：第 1 次按竞争回 1；第 2 次设回可读写、红行；再不可访问第 3 次回 0
        uint8_t *h = g_a + 5 * pg;
        __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
        CK(nvn_dirty_rw_arm(h, 64, 23) == 1, "⑨ 前提：武装第 5 页");
        nvn_dirty_rw_land(23); mprotect(h, pg, PROT_NONE);
        const int sv = cap_begin();
        const int c1 = g_hook(h + 8, 0, NULL), c2 = g_hook(h + 8, 0, NULL), rd = can_read(h);
        mprotect(h, pg, PROT_NONE);
        const int c3 = g_hook(h + 8, 0, NULL);
        cap_end(sv); mprotect(h, pg, PROT_READ | PROT_WRITE);
        char want[64]; snprintf(want, sizeof want, "地址 %#lx 读", (unsigned long)(uintptr_t)(h + 8));
        CK(c1 == 1 && c2 == 1 && rd && c3 == 0, "⑨ 账上可读、内核不可读：期望 回 1 / 回 1 且第 2 次后可读 / 回 0 → 实得 %d / %d 可读 %d / %d", c1, c2, rd, c3);
        CK(strstr(g_err, "缺页重执行【红】H2a rw_fault") && strstr(g_err, want) && strstr(g_err, "账面 state=0x0 武装=") && strstr(g_err, "连续 2 次") && strstr(g_err, "连续 3 次"),
           "⑨ 红行（日志 fd）：以「缺页重执行」开头，带分支 H2a rw_fault、%s、账面状态与武装次数、连续 2 / 3 次", want);
    }
    {   // ⑩ 负对照：真的过期缺页（刚落地解除、页确实可读）第一次照旧回 1、不打红
        uint8_t *h = g_a + 6 * pg;
        __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
        CK(nvn_dirty_rw_arm(h, 64, 25) == 1, "⑩ 前提：武装第 6 页");
        nvn_dirty_rw_land(25);
        const uint64_t s0 = st(NVN_DIRTY_RW_STALE);
        const int sv = cap_begin(); const int c = g_hook(h, 0, NULL); cap_end(sv);
        CK(c == 1 && st(NVN_DIRTY_RW_STALE) == s0 + 1 && !strstr(g_err, "缺页重执行"), "⑩ 合法过期缺页：期望回 1、过期 +1、不打红 → 实得 %d、+%llu、红行 %s", c,
           (unsigned long long)(st(NVN_DIRTY_RW_STALE) - s0), strstr(g_err, "缺页重执行") ? "有" : "无");
    }
    {   // ⑪ 同一线程两页交替（A、B、A、B），两页都是「账上可读写、内核不可访问」：每页各自的第 2 次都要设回。
        //   计数表按页分格；改前散列取 (x*K) % 64 只看低 6 位，页对齐地址全落进同一格，A、B 互相冲掉计数，永远到不了第 2 次
        struct timespec gap = {0, 30000000}; nanosleep(&gap, NULL);
        uint8_t *ha = g_a + 7 * pg, *hb = g_a + 8 * pg;
        __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
        CK(nvn_dirty_rw_arm(ha, 64, 27) == 1 && nvn_dirty_rw_arm(hb, 64, 27) == 1, "⑪ 前提：武装第 7、8 页");
        nvn_dirty_rw_land(27); mprotect(ha, pg, PROT_NONE); mprotect(hb, pg, PROT_NONE);
        const int sv = cap_begin();
        const int a1 = g_hook(ha, 0, NULL), b1 = g_hook(hb, 0, NULL), a2 = g_hook(ha, 0, NULL), b2 = g_hook(hb, 0, NULL);
        cap_end(sv);
        const int ra = can_read(ha), rb = can_read(hb);
        mprotect(ha, pg, PROT_READ | PROT_WRITE); mprotect(hb, pg, PROT_READ | PROT_WRITE);
        CK(a1 == 1 && b1 == 1 && a2 == 1 && b2 == 1 && ra && rb, "⑪ 两页交替：期望 回 1 / 1 / 1 / 1、两页第 2 次后都可读 → 实得 %d / %d / %d / %d 可读 %d %d", a1, b1, a2, b2, ra, rb);
    }
    if (fails) { printf("✗ t_dirty_readwait：%d 处不符\n", fails); return 1; }
    printf("✓ t_dirty_readwait：4 类路径全符（游戏代码缺页里等落地读到新值；宿主只解除；超时报红继续等；落地 / 宿主写前解除）；缺页只认领自己的范围、同页连续重执行有上限\n");
    return 0;
}
