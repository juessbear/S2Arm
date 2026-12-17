// 即时存档冻结：安卓内存 svc 入口的停放（真 thread.c，按 -D__ANDROID__ 编进本单元；run_snap_engine.py 编、跑、做负对照）。
//   安卓每个非线程类 svc（含 0x21 IPC）都先进 s2a_android_memory_svc_enter；冻结时停在那里的线程原先 park_at 清成 0，冻结判定永远不认，
//   真机 5 次冻结都到不齐（12-17 小米 24122RKC7C PICO PARK）。
//   mem-entry：冻结中顶层门帧（832 字节、切栈槽非 0）进 0x21 → 冻结判 SNAP_T_ENTRY、s2a_snap_freeze 回 ≥ 0
//   nested：冻结中嵌套分派（gate.c 把 0x23 按 0x22 同步做，regs 是 31 格副本）不停、立即回；副本紧贴不可访问页，冻结判定读出界即 SIGSEGV。
//     之后顶层入口照常停、冻结到齐
//   nested-life：生命周期冻结时嵌套分派照旧停（只有即时存档冻结不在嵌套处停）
#include "thread.c"
#include <sys/mman.h>

static void __attribute__((noreturn)) stub_hit(const char *f) { fprintf(stderr, "FAIL 夹具替身被调到：%s\n", f); abort(); }
// 本单元只测冻结与停放：真 thread.c 引用、这几条路径不走的宿主端点给替身（建线程 / 内存对象 / 崩溃这类被调到就是夹具假设破了，直接中止）
uint64_t plat_now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
uint64_t now_ns(void) { return plat_now_ns(); }
size_t plat_page_size(void) { return (size_t)sysconf(_SC_PAGESIZE); }
pthread_key_t g_key18, g_keytls, g_keytlr, g_keygate;
module_t *module_of(const void *p) { (void)p; return NULL; }   // 夹具里没有游戏模块
int s2a_svc_stopping(void) { return 0; }
void (*s2a_test_cv_after_release)(void);
int (*s2a_test_boundary(void))(void) { return NULL; }
void s2a_host_write_hook(uint64_t a, uint64_t n) { (void)a; (void)n; }
void s2a_cs_handle_closed(uint32_t kind, uint64_t cookie) { (void)kind; (void)cookie; }
void s2a_cs_thread_exit(uint32_t thread) { (void)thread; }
void s2a_low_holes(uint64_t *total, uint64_t *largest) { *total = *largest = 0; }
uint64_t plat_tsd_base(void) { return 0; }
int plat_tsd_offset(uint32_t key, uint64_t *out) { (void)key; (void)out; stub_hit(__func__); }
int plat_fault_install(int sig, void (*fn)(int, siginfo_t *, void *), unsigned flags) { (void)sig; (void)fn; (void)flags; stub_hit(__func__); }
int s2a_android_fault_thread_active(void) { return 0; }
int s2a_android_fault_redirect_call(void *context, void (*callback)(void *), void *argument) { (void)context; (void)callback; (void)argument; stub_hit(__func__); }
int s2a_android_fault_thread_fini(void) { return 0; }
void s2a_crash_thread_init(void) {}
void sw_xstack_thread_init(uint64_t top, uint64_t gtop) { (void)top; (void)gtop; }
void sw_xstack_thread_fini(void) {}
int sw_is_host_code(uint64_t a) { (void)a; return 0; }
void sw_gate(void) { stub_hit(__func__); }
int s2a_android_runtime_enter_guest_thread(void) { stub_hit(__func__); }
void sw_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp) { (void)entry; (void)arg; (void)sp; stub_hit(__func__); }
void *s2a_tlr_alloc(void) { return calloc(1, 0x200); }   // 登记主线程时取 TLR（夹具不进游戏代码，普通内存即可）
void s2a_tlr_free(void *tlr) { free(tlr); }
uint32_t s2a_mem_tmem_borrow(uint64_t a, uint64_t n, uint32_t perm) { (void)a; (void)n; (void)perm; stub_hit(__func__); }
void s2a_mem_tmem_unborrow(uint64_t a, uint64_t n) { (void)a; (void)n; stub_hit(__func__); }
void s2a_mem_tmem_close(uint64_t a, uint64_t n) { (void)a; (void)n; stub_hit(__func__); }
void s2a_mem_codemem_free(void *o) { (void)o; stub_hit(__func__); }
void *s2a_tail_map(uint64_t len, int user, int prot) { (void)len; (void)user; (void)prot; stub_hit(__func__); }
void s2a_tail_unmap(void *p, uint64_t len, int user) { (void)p; (void)len; (void)user; stub_hit(__func__); }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); fails++; } } while (0)

static int g_timeout_ms = 3000;
static _Atomic int g_rc = 1000, g_st = -1;
static thr_t *g_me;
static void *freezer(void *a) {
    (void)a; int n = 0, nst[8] = {0};
    int rc = s2a_snap_freeze(g_timeout_ms, &n, nst);
    if (rc >= 0) { glock(); atomic_store(&g_st, snap_state(g_me)); pthread_mutex_unlock(&G); s2a_snap_thaw(); }   // 成功时冻结保持着：判完状态由这里放开
    atomic_store(&g_rc, rc); return NULL;
}
static void wait_frozen(void) { for (int i = 0; i < 5000 && !s2a_guest_frozen(); i++) usleep(1000); }
static _Alignas(16) uint64_t g_frame[832 / 8];   // 顶层门帧：[816] 切栈槽非 0（在客体栈上进的门）
static void top_entry(int num) { g_frame[816 / 8] = 0x5107; s2a_android_memory_svc_enter(num, g_frame); s2a_android_memory_svc_unhandled(); }

static void case_mem_entry(void) {
    pthread_t f; pthread_create(&f, NULL, freezer, NULL); wait_frozen();
    top_entry(0x21);   // 冻结中：停在这里直到冻结放开
    pthread_join(f, NULL);
    CHECK(atomic_load(&g_rc) >= 0, "mem-entry：期望 冻结到齐（回值 ≥ 0）→ 实 %d", atomic_load(&g_rc));
    CHECK(atomic_load(&g_st) == SNAP_T_ENTRY, "mem-entry：期望 停在内存 svc 入口的线程判 SNAP_T_ENTRY（%d）→ 实 %d", SNAP_T_ENTRY, atomic_load(&g_st));
}
static uint64_t *guarded_copy(void) {   // 31 格副本，紧贴一页不可访问：读 [31] 及以后即 SIGSEGV
    long pg = sysconf(_SC_PAGESIZE); uint8_t *p = mmap(NULL, (size_t)pg * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED || mprotect(p + pg, (size_t)pg, PROT_NONE)) { perror("mmap"); exit(2); }
    uint64_t *sub = (uint64_t *)(p + pg - 31 * 8); memset(sub, 0, 31 * 8); return sub;
}
static void case_nested(void) {
    uint64_t *sub = guarded_copy();
    pthread_t f; pthread_create(&f, NULL, freezer, NULL); wait_frozen();
    s2a_android_memory_svc_enter_nested(0x22, sub);   // 不停：立即回
    int acked = atomic_load(&g_me->paused_ack), frozen = s2a_guest_frozen();
    usleep(50000);   // 副本还挂在 svc_regs 上时让冻结方多判几轮（判定若读切栈槽就撞不可访问页）
    s2a_android_memory_svc_unhandled();
    CHECK(!acked && frozen, "nested：期望 嵌套分派在即时存档冻结中不停（回来时 paused_ack 0、冻结还在）→ 实 paused_ack %d、冻结 %d", acked, frozen);
    top_entry(0x21);   // 回到顶层：照常按入口停、冻结到齐
    pthread_join(f, NULL);
    CHECK(atomic_load(&g_rc) >= 0 && atomic_load(&g_st) == SNAP_T_ENTRY, "nested：期望 顶层入口照常停、冻结到齐 → 实 回值 %d、状态 %d", atomic_load(&g_rc), atomic_load(&g_st));
}
static _Atomic int g_saw_park;
static void *life_releaser(void *a) {
    (void)a;
    for (int i = 0; i < 3000 && !atomic_load(&g_me->paused_ack); i++) usleep(1000);
    atomic_store(&g_saw_park, atomic_load(&g_me->paused_ack)); s2a_guest_freeze(0); return NULL;
}
static void case_nested_life(void) {
    uint64_t *sub = guarded_copy();
    s2a_guest_freeze(1);
    pthread_t r; pthread_create(&r, NULL, life_releaser, NULL);
    s2a_android_memory_svc_enter_nested(0x22, sub);   // 生命周期冻结：照旧停，直到放开
    s2a_android_memory_svc_unhandled();
    pthread_join(r, NULL);
    CHECK(atomic_load(&g_saw_park), "nested-life：期望 生命周期冻结时嵌套分派照旧停（paused_ack 1）→ 实 没停");
}
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "用法：%s mem-entry|nested|nested-life [冻结时限毫秒]\n", argv[0]); return 2; }
    if (argc > 2) g_timeout_ms = atoi(argv[2]);
    setenv("S2A_CORES", "0", 1);
    pthread_key_create(&g_key18, NULL); pthread_key_create(&g_keytls, NULL); pthread_key_create(&g_keytlr, NULL); pthread_key_create(&g_keygate, NULL);
    s2a_thread_main_init(); g_me = thread_current_or_null();
    if (!g_me) { fprintf(stderr, "FAIL 主线程没登记\n"); return 1; }
    if (!strcmp(argv[1], "mem-entry")) case_mem_entry();
    else if (!strcmp(argv[1], "nested")) case_nested();
    else if (!strcmp(argv[1], "nested-life")) case_nested_life();
    else { fprintf(stderr, "认不得用例 %s\n", argv[1]); return 2; }
    if (!fails) printf("PASS %s\n", argv[1]);
    return fails ? 1 : 0;
}
