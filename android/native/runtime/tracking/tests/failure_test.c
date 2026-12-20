// Android 正确性边界：旧skip、无进展读回、快照耗尽不能继续读取/覆盖旧数据。
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../../../../../graphics/track/s2a_track.h"
#include "../runtime.h"
#include "../../../../../graphics/track/track_platform.h"
#include <pthread.h>
#include <stdatomic.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>

static unsigned checks, failures, touches;
static size_t page;
static uint8_t value;
static int redirty;
// 只验证门的组合逻辑，不冒充真实信号安装/VM provider验证。
static int installed, vm_installed, probed;
int s2a_android_fault_dispatch_installed(void) { return installed; }
int s2a_android_tracking_vm_ready(void) { return vm_installed; }
int s2a_android_fault_dispatch_ready(void) { return probed; }
#define CHECK(label, condition) do { ++checks; if (!(condition)) { ++failures; fprintf(stderr, "FAIL %s line %d\n", label, __LINE__); } } while (0)
void s2a_track_test_snap_chunks(int count);
extern void (*s2a_track_test_heal_claim)(uintptr_t pn);
extern void (*s2a_track_test_prot_wait)(uintptr_t pn);
static atomic_int heal_paused, heal_resume, prot_waiting;
static int prot_error;
static void pause_heal(uintptr_t pn) {   // 只停第一个进来的（占页线程）；别的线程（H2b 测试的主线程）进来直接过，不自锁
    (void)pn; if (atomic_exchange(&heal_paused, 1)) return;
    while (!atomic_load(&heal_resume)) { }
}
static void note_prot_wait(uintptr_t pn) {
    (void)pn; atomic_store(&prot_waiting, 1);
}
static void *run_heal(void *memory) {
    s2a_track_fault(memory, 1);   // 第一次：lastp=RW 的过期缺页按竞争（g_races++）
    s2a_track_fault(memory, 1);   // 第二次：同一页连续第二次，自愈（hook 在这里暂停）
    return NULL;
}
static void *run_external_ro(void *memory) {
    prot_error = s2a_track_set_guest_protection((uintptr_t)memory, page, PROT_READ);
    return NULL;
}
static void touch(uint64_t address, uint64_t size, int write) {
    (void)write;
    ++touches;
    s2a_track_write_untracked(address, &value, 1, 1);
    s2a_track_reprotect(address, size, S2A_TRACK_READ);
    if (redirty) { redirty = 0; s2a_track_reprotect(address, size, S2A_TRACK_NONE); }
}
int s2a_track_test_page(uintptr_t pn, int *lastp);
// 页能不能读（不经被测实现）：内核替用户态读这一字节，不可读回 EFAULT、不触发信号
static int can_read(const void *p) { int fd[2]; if (pipe(fd)) return -1; ssize_t n = write(fd[1], p, 1); close(fd[0]); close(fd[1]); return n == 1; }   // 管道真的从用户页拷（/dev/null 不读内容）
// 缺页处理打的「缺页重执行」红行走宿主日志 fd（g_s2a_logfd：安卓上是会话日志文件的直写 fd，不经 fd 2 的异步转写）：
//   临时把它换成一个文件，事后读回（同时原样印出来留档）。fd 2 不截：红行落到 fd 2 就读不到，算不符
extern int g_s2a_logfd;
extern void (*s2a_track_test_hook)(uintptr_t pn);
static char g_err[8192];
static int g_cap_fd;
static int cap_begin(void) { char path[] = "/tmp/t_track_rx_XXXXXX"; g_cap_fd = mkstemp(path); unlink(path); int save = g_s2a_logfd; g_s2a_logfd = g_cap_fd; return save; }
static void cap_end(int save) { g_s2a_logfd = save; lseek(g_cap_fd, 0, SEEK_SET); ssize_t n = read(g_cap_fd, g_err, sizeof g_err - 1); g_err[n > 0 ? n : 0] = 0; close(g_cap_fd); if (g_err[0]) printf("  [日志 fd] %s", g_err); }
static void nap(void) { struct timespec gap = {0, 30000000}; nanosleep(&gap, NULL); }   // 隔开 30 毫秒：下面是另一轮（重执行计数只认 10 毫秒内的连续）
static uint8_t *g_mem;
// 模拟 READFLUSH 排空（rf_apply）把页设成不可读陷阱：记账 NONE、state 仍是 PG_RO。一次性
static void trap_now(uintptr_t pn) { (void)pn; s2a_track_test_hook = NULL; s2a_track_test_heal_claim = NULL; s2a_track_reprotect((uintptr_t)g_mem, page, S2A_TRACK_NONE); }
static void no_progress(uint64_t address, uint64_t size, int write) { (void)address; (void)size; (void)write; }
int main(void) {
    page = (size_t)sysconf(_SC_PAGESIZE);
    int fd = memfd_create("s2a-tracker-failure", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)page)) return 2;
    uint8_t *memory = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (memory == MAP_FAILED || s2a_track_runtime_prepare()) return 2;
    CHECK("符号存在不等于已安装", !s2a_track_runtime_prepared() && !s2a_track_runtime_ready());
    installed = 1;
    CHECK("缺完整VM不能prepared", !s2a_track_runtime_prepared());
    vm_installed = 1;
    CHECK("真实安装态允许准备但未放行", s2a_track_runtime_prepared() && !s2a_track_runtime_ready());
    probed = 1;
    CHECK("安装与最终probe齐才放行", s2a_track_runtime_ready());
    installed = 0;
    CHECK("安装态丢失不能沿用probe", !s2a_track_runtime_ready());
    vm_installed = probed = 0;
    s2a_track_set_touch(touch);
    s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_NONE);
    CHECK("首次GPU脏态要求读回", s2a_track_fault_guest(memory, 0, 0) == 2);
    value = 0x35; s2a_track_touch((uintptr_t)memory);
    CHECK("首次真实读回", memory[0] == 0x35 && touches == 1);
    s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_NONE);
    CHECK("旧地址skip不能跳过新GPU写", s2a_track_fault_guest(memory, 0, (uintptr_t)memory) == 2);
    value = 0x57; s2a_track_touch((uintptr_t)memory);
    CHECK("第二代真实GPU数据", memory[0] == 0x57 && touches == 2);
    s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_NONE);
    redirty = 1; value = 0x68; s2a_track_touch((uintptr_t)memory);
    CHECK("读回同期新generation不误杀", s2a_track_fault_guest(memory, 0, (uintptr_t)memory) == 2);
    value = 0x79; s2a_track_touch((uintptr_t)memory);
    CHECK("同期新GPU写再次读回", memory[0] == 0x79 && touches == 4);

    // 可控竞态：自愈先占页（BUSY），客人 SetMemoryPermission(RO) 在另一线程同时进来。
    // run_heal 第一次 fault 按竞争返回（lastp=RW 的首次），第二次才进自愈并在 hook 暂停。
    // 外部改保护必须先占同一页，只能等自愈落地后改回只读；旧调用序列（先 mprotect 再
    // prot_changed）会被随后落地的自愈覆盖成可写（a656-race-legacy-probe.log）。
    s2a_track_set_touch(NULL);
    s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_READ);
    s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_RW);
    CHECK("竞态前页收成只读", mprotect(memory, page, PROT_READ) == 0);
    s2a_track_test_heal_claim = pause_heal;
    s2a_track_test_prot_wait = note_prot_wait;
    pthread_t healing, external;
    CHECK("启动真实缺页处理", !pthread_create(&healing, NULL, run_heal, memory));
    while (!atomic_load(&heal_paused)) { }
    CHECK("启动外部改保护", !pthread_create(&external, NULL, run_external_ro, memory));
    while (!atomic_load(&prot_waiting)) { }
    atomic_store(&heal_resume, 1);
    pthread_join(healing, NULL);
    pthread_join(external, NULL);
    s2a_track_test_heal_claim = NULL;
    s2a_track_test_prot_wait = NULL;
    CHECK("外部改保护成功", prot_error == 0);
    CHECK("后完成的外部只读不得被自愈覆盖", s2a_track_platform_protection((uintptr_t)memory) == PROT_READ);
    if (mprotect(memory, page, PROT_READ | PROT_WRITE)) return 2;
    s2a_track_prot_changed((uintptr_t)memory, page);

    // H2b（12-20 真机 D5 T5）：READFLUSH 竞争分支「账上可读、缺页时不可读 → 别的线程刚降可读，重执行」不改保护只回 1。
    //   期望手写：只认本模块设过的可读保护（叶子里从没跟踪过的页 lastp 0xff 不认；外部改过 0xfe 同写分支，首次重执行、再来交回）；
    //   别的线程占着页（BUSY）一律重执行、不计数；同一线程同一页、两次之间没有任何一次改保护（每页改保护序号不变）连续第 2 次：
    //   占页、复核记账没变后按记账保护设回，打「缺页重执行」红行；设回后仍不可读第 3 次回 0，交给崩溃报告
    {
        int lastp = 0; const uintptr_t pn = (uintptr_t)memory / page; g_mem = memory;
        s2a_track_set_touch(NULL);   // readflush 已由 s2a_track_runtime_prepare 打开
        s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_READ);   // 记账保护 READ、内核只读
        CHECK("H2b 前提：记账保护 READ", s2a_track_test_page(pn, &lastp) == 1 && lastp == PROT_READ);
        int sv = cap_begin(); int c = s2a_track_fault(memory, 0); cap_end(sv);
        CHECK("H2b 负对照：一次合法竞争回 1、不打红", c == 1 && !strstr(g_err, "缺页重执行"));
        nap();
        // 负对照：每两次之间有一轮合法的 不可读 → 可读 往返（GPU 改过设陷阱、读回后设回；记账保护前后都是 READ）
        sv = cap_begin();
        int r1 = s2a_track_fault(memory, 0);
        s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_NONE); int na = s2a_track_test_page(pn, &lastp) >= 0 && lastp == PROT_NONE;
        s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_READ); na = na && s2a_track_test_page(pn, &lastp) >= 0 && lastp == PROT_READ;
        int r2 = s2a_track_fault(memory, 0);
        s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_NONE); s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_READ);
        int r3 = s2a_track_fault(memory, 0);
        cap_end(sv);
        CHECK("H2b 前提：往返真的经过 NONE 再回 READ", na);
        CHECK("H2b 负对照：两次之间一轮 NONE↔READ 往返：回 1 / 1 / 1、不打红", r1 == 1 && r2 == 1 && r3 == 1 && !strstr(g_err, "缺页重执行"));
        if (!(r1 == 1 && r2 == 1 && r3 == 1)) fprintf(stderr, "H2b 往返 实得 %d / %d / %d\n", r1, r2, r3);
        nap();
        // 负对照：别的线程占着页（写缺页自愈停在占页之后、mprotect 之前；记账 RW、state BUSY）：连调都回 1、不打红
        s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_RW);
        if (mprotect(memory, page, PROT_READ)) return 2;
        atomic_store(&heal_paused, 0); atomic_store(&heal_resume, 0);
        s2a_track_test_heal_claim = pause_heal;
        pthread_t holder;
        CHECK("H2b 启动占页线程", !pthread_create(&holder, NULL, run_heal, memory));
        while (!atomic_load(&heal_paused)) { }
        int busy = s2a_track_test_page(pn, &lastp);
        sv = cap_begin();
        int b1 = s2a_track_fault(memory, 0), b2 = s2a_track_fault(memory, 0), b3 = s2a_track_fault(memory, 0);
        cap_end(sv);
        atomic_store(&heal_resume, 1); pthread_join(holder, NULL); s2a_track_test_heal_claim = NULL;
        CHECK("H2b 前提：页被占（BUSY）、记账 RW", busy == 2 && lastp == (PROT_READ | PROT_WRITE));
        CHECK("H2b 负对照：别的线程占着页：回 1 / 1 / 1、不打红", b1 == 1 && b2 == 1 && b3 == 1 && !strstr(g_err, "缺页重执行"));
        if (!(b1 == 1 && b2 == 1 && b3 == 1)) fprintf(stderr, "H2b 占页 实得 %d / %d / %d\n", b1, b2, b3);
        nap();
        // 红例：背后设不可读（账上 READ）。第 1 次回 1；第 2 次设回可读、红行；再设不可读第 3 次回 0
        s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_READ);
        if (mprotect(memory, page, PROT_NONE)) return 2;
        sv = cap_begin();
        int c1 = s2a_track_fault(memory, 0), c2 = s2a_track_fault(memory, 0), readable = can_read(memory);
        if (mprotect(memory, page, PROT_NONE)) return 2;
        int c3 = s2a_track_fault(memory, 0);
        cap_end(sv);
        char want[64]; snprintf(want, sizeof want, "地址 %#lx 读", (unsigned long)(uintptr_t)memory);
        CHECK("H2b 账上可读、内核不可读：回 1 / 回 1 且可读 / 回 0", c1 == 1 && c2 == 1 && readable && c3 == 0);
        CHECK("H2b 红行（日志 fd）：以「缺页重执行」开头，带分支、地址、读、账面、连续 2 / 3 次",
              strstr(g_err, "缺页重执行【红】H2b track READFLUSH") && strstr(g_err, want) && strstr(g_err, "lastp=0x1") && strstr(g_err, "连续 2 次") && strstr(g_err, "连续 3 次"));
        if (!(c1 == 1 && c2 == 1 && readable && c3 == 0)) fprintf(stderr, "H2b 实得 %d / %d 可读 %d / %d\n", c1, c2, readable, c3);
        nap();
        // 自愈占页前一刻，排空把页设成不可读陷阱（state 仍 PG_RO、记账 NONE）：不得按旧快照设回可读、盖掉陷阱
        s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_READ);
        int t1 = s2a_track_fault(memory, 0);
        s2a_track_test_heal_claim = trap_now;
        int t2 = s2a_track_fault(memory, 0);
        s2a_track_test_heal_claim = NULL;
        int tp = s2a_track_test_page(pn, &lastp), tr = can_read(memory);
        CHECK("H2b 自愈前一刻设的陷阱不被盖掉：回 1 / 1、记账 NONE、内核不可读", t1 == 1 && t2 == 1 && tp == 1 && lastp == PROT_NONE && !tr);
        if (!(t1 == 1 && t2 == 1 && lastp == PROT_NONE && !tr)) fprintf(stderr, "H2b 陷阱(占页前) 实得 %d / %d state %d lastp %#x 可读 %d\n", t1, t2, tp, lastp, tr);
        nap();
        // 同上，陷阱设在读快照之后（缺页处理刚读完记账保护）
        s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_READ);
        t1 = s2a_track_fault(memory, 0);
        s2a_track_test_hook = trap_now;
        t2 = s2a_track_fault(memory, 0);
        s2a_track_test_hook = NULL;
        tp = s2a_track_test_page(pn, &lastp); tr = can_read(memory);
        CHECK("H2b 读快照后设的陷阱不被盖掉：回 1 / 1、记账 NONE、内核不可读", t1 == 1 && t2 == 1 && tp == 1 && lastp == PROT_NONE && !tr);
        if (!(t1 == 1 && t2 == 1 && lastp == PROT_NONE && !tr)) fprintf(stderr, "H2b 陷阱(快照后) 实得 %d / %d state %d lastp %#x 可读 %d\n", t1, t2, tp, lastp, tr);
        s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_READ);
        // 同一片叶子里从没跟踪过的页（lastp 0xff）：不是我们的页，读缺页不认领（改前 0xff & PROT_READ 成立 → 当竞争回 1）
        uint8_t *other = NULL;
        for (size_t k = 16; k < 4096 && !other; k++) {
            void *p = mmap(memory + k * page, page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (p == memory + k * page && s2a_track_test_page((uintptr_t)p / page, &lastp) >= 0 && lastp == 0xff) other = p;
            else if (p != MAP_FAILED) munmap(p, page);
        }
        CHECK("H2b 前提：同一叶子里找到没跟踪过的页", other != NULL);
        if (other) { CHECK("H2b 没跟踪过的页（lastp 0xff）读缺页不认领", s2a_track_fault(other, 0) == 0); munmap(other, page); }
        // 外部改过保护（lastp 0xfe）：同写分支，首次给过期信号一次重执行，再缺页交回（改前 0xfe & PROT_READ 成立 → 永远回 1）
        if (mprotect(memory, page, PROT_NONE)) return 2;
        s2a_track_prot_changed((uintptr_t)memory, page);
        int x1 = s2a_track_fault(memory, 0), x2 = s2a_track_fault(memory, 0);
        CHECK("H2b 外部改过（lastp 0xfe）：回 1 / 0", s2a_track_test_page(pn, &lastp) >= 0 && lastp == 0xfe && x1 == 1 && x2 == 0);
        if (!(x1 == 1 && x2 == 0)) fprintf(stderr, "H2b 0xfe 实得 %d / %d\n", x1, x2);
        if (mprotect(memory, page, PROT_READ | PROT_WRITE)) return 2;
        s2a_track_prot_changed((uintptr_t)memory, page);
    }

    int diagnostic[2];
    if (pipe(diagnostic)) return 2;
    pid_t child = fork();
    if (!child) {
        close(diagnostic[0]);
        if (dup2(diagnostic[1], STDERR_FILENO) < 0) _exit(2);
        close(diagnostic[1]);
        s2a_track_set_touch(no_progress);
        s2a_track_reprotect((uintptr_t)memory, page, S2A_TRACK_NONE);
        s2a_track_touch((uintptr_t)memory);
        _exit(0);
    }
    close(diagnostic[1]);
    int status = 0;
    CHECK("无进展callback同步终止", child > 0 && waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    char detail[2048] = {0};
    ssize_t detail_size = read(diagnostic[0], detail, sizeof detail - 1);
    close(diagnostic[0]);
    CHECK("失败证据保留页与世代边界", detail_size > 0 && strstr(detail, "addr=") && strstr(detail, "generation=")
        && strstr(detail, "requested=") && strstr(detail, "unresolved=") && strstr(detail, "reprotected="));

    child = fork();
    if (!child) {
        // 仅将真实分配池容量限制为一块；不替换slot算法或保护实现。
        s2a_track_test_snap_chunks(1);
        s2a_track_set_touch(NULL); s2a_track_set_readflush(0);
        size_t size = ((8193 * 4096 + page - 1) / page) * page;
        void *large = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (large == MAP_FAILED) _exit(2);
        s2a_track_reprotect((uintptr_t)large, size, S2A_TRACK_NONE);
        s2a_track_write((uintptr_t)large, size);
        _exit(0);
    }
    CHECK("快照真耗尽不覆盖CPU写", child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 125);
    munmap(memory, page); close(fd);
    printf("%s Linux tracking failures: %u checks, %u failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures != 0;
}
