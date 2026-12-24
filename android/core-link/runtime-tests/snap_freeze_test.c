// 即时存档冻结：安卓内存 svc 入口的停放（真 thread.c，按 -D__ANDROID__ 编进本单元；run_snap_engine.py 编、跑、做负对照）。
//   安卓每个非线程类 svc（含 0x21 IPC）都先进 s2a_android_memory_svc_enter；冻结时停在那里的线程原先 park_at 清成 0，冻结判定永远不认，
//   真机 5 次冻结都到不齐（12-17 小米 24122RKC7C PICO PARK）。
//   mem-entry：冻结中顶层门帧（832 字节、切栈槽非 0）进 0x21 → 冻结判 SNAP_T_ENTRY、s2a_snap_freeze 回 ≥ 0
//   nested：冻结中嵌套分派（gate.c 把 0x23 按 0x22 同步做，regs 是 31 格副本）不停、立即回；副本紧贴不可访问页，冻结判定读出界即 SIGSEGV。
//     之后顶层入口照常停、冻结到齐
//   nested-life：生命周期冻结时嵌套分派照旧停（只有即时存档冻结不在嵌套处停）
//   sigurg-guest：冻结中线程在游戏代码里忙等、不进门，SIGURG 停住；SIGURG 到时它在自己的客体栈上（切栈槽 gtop ≠ 0、cur == top）→ 记 RUN、冻结到齐。
//     改道（s2a_android_fault_redirect_call）按 fault.c 把切栈槽 cur 下移 256 后再停进 pause_park：冻结方若读改道后的槽，永远判「宿主调用里」（12-20 真机 T1）
//   sigurg-host-cb：SIGURG 之前就在切过栈的宿主调用里（cur ≠ top，宿主栈上的游戏回调）→ 照旧拒，冻结到时限回 -1
//   sigurg-no-gstack：没有客体栈（gtop = 0，宿主函数入口的线程）→ 照旧拒
//   gate-life：先生命周期冻结（失焦 / HOME），线程停在读计数器门里（s2a_gate_stop，park_at 4），再即时存档冻结 → 按门帧取现场记 RUN、冻结到齐；
//     现场 pc = 传入的续跑地址、sp = 门帧 [100] + 48、fp / lr 取 [100] + 32 / + 40、x0–x28 / q / nzcv / fpsr / fpcr 取门帧（ff0225670 真机 U7：5 次冻结都到不齐）
//   gate-snap：只有即时存档冻结时线程进门 → 在门里停、记 RUN（原先即时存档冻结不在门里停，门返回后在游戏代码里忙等）
//   guest-return-life：生命周期冻结停在宿主函数回客体处（park_at 3，存不下）的，即时存档冻结一开始就放它走，跑到下一个系统调用入口按入口停、冻结到齐
#include "thread.c"
#include <sys/mman.h>
#include "snap_freeze_xs.h"

static void __attribute__((noreturn)) stub_hit(const char *f) { fprintf(stderr, "FAIL 夹具替身被调到：%s\n", f); abort(); }
// 本单元只测冻结与停放：真 thread.c 引用、这几条路径不走的宿主端点给替身（建线程 / 内存对象 / 崩溃这类被调到就是夹具假设破了，直接中止）
uint64_t plat_now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
uint64_t now_ns(void) { return plat_now_ns(); }
size_t plat_page_size(void) { return (size_t)sysconf(_SC_PAGESIZE); }
pthread_key_t g_key18, g_keytls, g_keytlr, g_keygate;
// 夹具的「游戏代码」：只有 guest_spin 所在的独立段（链接器给 __start_ / __stop_ 符号），别处都不是游戏模块
extern const char __start_s2a_fix_guest[], __stop_s2a_fix_guest[];
static module_t g_guest_mod;
module_t *module_of(const void *p) {
    if ((const char *)p < __start_s2a_fix_guest || (const char *)p >= __stop_s2a_fix_guest) return NULL;
    g_guest_mod.base = (uint8_t *)__start_s2a_fix_guest; g_guest_mod.patch_off = __stop_s2a_fix_guest - __start_s2a_fix_guest; return &g_guest_mod;
}
int s2a_svc_stopping(void) { return 0; }
void (*s2a_test_cv_after_release)(void);
int (*s2a_test_boundary(void))(void) { return NULL; }
void s2a_host_write_hook(uint64_t a, uint64_t n) { (void)a; (void)n; }
void s2a_cs_handle_closed(uint32_t kind, uint64_t cookie) { (void)kind; (void)cookie; }
void s2a_cs_thread_exit(uint32_t thread) { (void)thread; }
void s2a_low_holes(uint64_t *total, uint64_t *largest) { *total = *largest = 0; }
// 每线程一张假 TSD（槽 = pthread 键号 × 8）：冻结方按线程读别的线程的槽（tsd_slot）读到的就是这里
static __thread uint64_t g_fake_tsd[1024];
uint64_t plat_tsd_base(void) { return (uint64_t)(uintptr_t)g_fake_tsd; }
int plat_tsd_offset(uint32_t key, uint64_t *out) { if (key >= 1024) stub_hit(__func__); *out = (uint64_t)key * 8; return 0; }
int plat_fault_install(int sig, void (*fn)(int, siginfo_t *, void *), unsigned flags) { (void)sig; (void)fn; (void)flags; stub_hit(__func__); }
int s2a_android_fault_thread_active(void) { return 0; }
// 改道替身：同 fault.c s2a_android_fault_redirect——切栈槽 cur 下移 256（宿主栈上借一帧）、在借来的帧上跑回调（android_preempt_resume 停进 pause_park），
//   回来时按 SIGTRAP 恢复的做法把 cur 放回。真机回调在 sigreturn 之后跑，先后同：槽先下移、再停放
static _Atomic int g_redirects;
int s2a_android_fault_redirect_call(void *context, void (*callback)(void *), void *argument) {
    (void)context; struct fix_xs_slot *s = pthread_getspecific(g_fix_xs_key); if (!s) stub_hit(__func__);
    uint64_t old = s->cur; s->cur = old - 256; atomic_fetch_add(&g_redirects, 1);
    callback(argument);
    s->cur = old; return 1;
}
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
static _Atomic int g_rc = 1000, g_st = -1, g_spin_stop;
static thr_t *g_me;
static void *freezer(void *a) {
    (void)a; int n = 0, nst[8] = {0};
    int rc = s2a_snap_freeze(g_timeout_ms, &n, nst);
    if (rc >= 0) { glock(); atomic_store(&g_st, snap_state(g_me)); pthread_mutex_unlock(&G); s2a_snap_thaw(); }   // 成功时冻结保持着：判完状态由这里放开
    atomic_store(&g_rc, rc); atomic_store(&g_spin_stop, 1); return NULL;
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
// 游戏代码里的忙等：不进门、不做系统调用，只能靠 SIGURG 停住
__attribute__((noinline, section("s2a_fix_guest"))) static void guest_spin(void) { while (!atomic_load(&g_spin_stop)) {} }
// gtop / cur 按用例摆好本线程的切栈槽，装 SIGURG（on_preempt），冻结中在游戏代码里忙等
static void sigurg_run(uint64_t gtop, uint64_t cur_below_top) {
    static _Alignas(16) uint8_t host[1 << 16]; static struct fix_xs_slot slot;
    slot.bottom = (uint64_t)(uintptr_t)host; slot.top = (slot.bottom + sizeof host) & ~15ull; slot.cur = slot.top - cur_below_top; slot.gtop = gtop;
    pthread_setspecific(g_fix_xs_key, &slot); g_fake_tsd[g_fix_xs_key] = (uint64_t)(uintptr_t)&slot;
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_preempt; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask);
    if (sigaction(SIGURG, &sa, NULL)) { perror("sigaction"); exit(2); }
    pthread_t f; pthread_create(&f, NULL, freezer, NULL);
    guest_spin();
    pthread_join(f, NULL);
    CHECK(g_me->pmach && atomic_load(&g_redirects) > 0, "SIGURG 期望 落在游戏代码里并改道（pmach 1、改道 ≥ 1 次）→ 实 pmach %d、改道 %d 次（夹具没走到被测路径）", g_me->pmach, atomic_load(&g_redirects));
    CHECK(slot.cur == slot.top - cur_below_top, "改道回来后切栈槽 cur 期望放回原处 → 实 差 %lld", (long long)(slot.top - slot.cur));
}
static void case_sigurg_guest(void) {
    sigurg_run(0x5107, 0);
    CHECK(atomic_load(&g_rc) >= 0 && atomic_load(&g_st) == SNAP_T_RUN, "sigurg-guest：期望 SIGURG 停在客体栈上的游戏代码里记 RUN（%d）、冻结到齐（回值 ≥ 0）→ 实 回值 %d、状态 %d",
          SNAP_T_RUN, atomic_load(&g_rc), atomic_load(&g_st));
}
static void case_sigurg_refused(const char *name, uint64_t gtop, uint64_t below) {
    sigurg_run(gtop, below);
    CHECK(atomic_load(&g_rc) < 0, "%s：期望 不在自己客体栈上的照旧拒（冻结到时限回 < 0）→ 实 回值 %d、状态 %d", name, atomic_load(&g_rc), atomic_load(&g_st));
}
// 门帧：x0..x28 = 0x1000 + i、x29 / x30 是门块借的（0xBAD），原值在 G+32 / G+40；q 字节 = 下标；nzcv / fpsr / fpcr 各一个可辨的值；[816] 切栈槽非 0
static _Alignas(16) uint64_t g_gframe[832 / 8], g_gstk[8];
static void gate_frame_fill(void) {
    for (int i = 0; i < 29; i++) g_gframe[i] = 0x1000 + i;
    g_gframe[29] = g_gframe[30] = 0xBAD; for (int i = 0; i < 512; i++) ((uint8_t *)g_gframe)[256 + i] = (uint8_t)i;
    g_gframe[96] = 0x60000000; g_gframe[97] = 0x8000011; g_gframe[98] = 0x3000000; g_gframe[100] = (uint64_t)(uintptr_t)g_gstk; g_gframe[816 / 8] = 0x5107;
    g_gstk[4] = 0xF00D; g_gstk[5] = 0x1A2B;
}
static struct snap_mach_ctx g_got; static _Atomic int g_got_ok;
static _Atomic int g_park_want = -1;   // 冻结方等主线程停到这个 park_at（-1 = 等即时存档冻结已开即可）
static void *gate_freezer(void *a) {   // a 非空：成功后也放开生命周期冻结
    int want = atomic_load(&g_park_want);
    if (want >= 0) for (int i = 0; i < 3000 && !(atomic_load(&g_me->paused_ack) && g_me->park_at == want); i++) usleep(1000);
    int n = 0, nst[8] = {0}, rc = s2a_snap_freeze(g_timeout_ms, &n, nst);
    if (rc >= 0) { glock(); atomic_store(&g_st, snap_state(g_me)); if (g_me->snap_mc) { g_got = *g_me->snap_mc; atomic_store(&g_got_ok, 1); } pthread_mutex_unlock(&G); s2a_snap_thaw(); }
    atomic_store(&g_rc, rc);
    if (a) s2a_guest_freeze(0);
    return NULL;
}
static void gate_check(const char *name, uint64_t resume) {
    CHECK(atomic_load(&g_rc) >= 0 && atomic_load(&g_st) == SNAP_T_RUN, "%s：期望 停在门里记 RUN（%d）、冻结到齐（回值 ≥ 0）→ 实 回值 %d、状态 %d", name, SNAP_T_RUN, atomic_load(&g_rc), atomic_load(&g_st));
    if (!atomic_load(&g_got_ok)) { CHECK(0, "%s：期望 取到现场 → 实 snap_mc 空", name); return; }
    int xr = 0; for (int i = 0; i < 29; i++) xr += g_got.regs[i] == 0x1000 + (uint64_t)i;
    CHECK(xr == 29, "%s：期望 x0–x28 取门帧 → 实 %d / 29 对", name, xr);
    CHECK(g_got.regs[29] == 0xF00D && g_got.regs[30] == 0x1A2B, "%s：期望 fp / lr 取 G+32 / G+40（0xf00d / 0x1a2b）→ 实 %#llx / %#llx", name, (unsigned long long)g_got.regs[29], (unsigned long long)g_got.regs[30]);
    CHECK(g_got.regs[31] == (uint64_t)(uintptr_t)(g_gstk + 6), "%s：期望 sp = G+48 → 实 差 %lld", name, (long long)(g_got.regs[31] - (uint64_t)(uintptr_t)g_gstk));
    CHECK(g_got.regs[32] == resume, "%s：期望 pc = 续跑地址 %#llx → 实 %#llx", name, (unsigned long long)resume, (unsigned long long)g_got.regs[32]);
    CHECK(g_got.regs[33] == 0x60000000 && g_got.fpsr == 0x8000011 && g_got.fpcr == 0x3000000, "%s：期望 nzcv / fpsr / fpcr 取门帧 → 实 %#llx / %#x / %#x", name, (unsigned long long)g_got.regs[33], g_got.fpsr, g_got.fpcr);
    CHECK(!memcmp(g_got.neon, (uint8_t *)g_gframe + 256, sizeof g_got.neon), "%s：期望 q0–q31 取门帧 → 实 不同", name);
    CHECK(g_me->park_at == 0 && !g_me->snap_run, "%s：期望 门返回后 park_at 0、snap_run 0 → 实 %d / %d", name, g_me->park_at, g_me->snap_run);
}
static void case_gate_life(void) {
    gate_frame_fill(); uint64_t *old = g_me->svc_regs; const uint64_t resume = 0x7100001234;
    s2a_guest_freeze(1); atomic_store(&g_park_want, 4);
    pthread_t f; pthread_create(&f, NULL, gate_freezer, (void *)1);
    s2a_gate_stop(g_gframe, resume);   // 生命周期冻结：停在门里，直到冻结方放开两层冻结
    pthread_join(f, NULL);
    gate_check("gate-life", resume);
    CHECK(g_me->svc_regs == old, "gate-life：期望 门返回后 svc_regs 复原 → 实 没复原");
}
static void case_gate_snap(void) {
    gate_frame_fill(); const uint64_t resume = 0x7100005678;
    pthread_t f; pthread_create(&f, NULL, gate_freezer, NULL); wait_frozen();
    s2a_gate_stop(g_gframe, resume);
    pthread_join(f, NULL);
    gate_check("gate-snap", resume);
}
static void case_guest_return_life(void) {
    setenv("S2A_LAZY_CORE", "1", 1);
    s2a_guest_freeze(1); atomic_store(&g_park_want, 3);
    pthread_t f; pthread_create(&f, NULL, gate_freezer, (void *)1);
    s2a_guest_return();   // 生命周期冻结：停在回客体处；即时存档冻结一开始就该放它走
    int left_frozen = s2a_guest_frozen() && atomic_load(&g_rc) == 1000;
    top_entry(0x21);       // 下一个系统调用入口：按入口停、冻结到齐，等冻结方放开两层冻结
    pthread_join(f, NULL);
    CHECK(left_frozen, "guest-return-life：期望 即时存档冻结中离开回客体停放（冻结还在、冻结方还没回）→ 实 没离开到冻结结束");
    CHECK(atomic_load(&g_rc) >= 0 && atomic_load(&g_st) == SNAP_T_ENTRY, "guest-return-life：期望 下一个入口按入口停、冻结到齐 → 实 回值 %d、状态 %d", atomic_load(&g_rc), atomic_load(&g_st));
}
// 坏快照：个数从文件读出，损坏时要回 -1、不越界（run_snap_engine.py 另按 ASan 编一份跑这几例）
static void bad_load(const char *name, int which) {
    FILE *f = tmpfile(); if (!f) { CHECK(0, "%s：建不了临时文件", name); return; }
    int rc;
    if (which == 2) { int n = INT_MAX; fwrite(&n, sizeof n, 1, f); fwrite("0123456789", 1, 10, f); rewind(f); rc = s2a_snap_hlog_load(f); }
    else {
        uint32_t mg = 0x324E524Bu, nt = which == 1 ? UINT32_MAX : 0; sfw w; fwrite(&mg, 4, 1, f);
        sfw_sec(&w, f, "kernel", 1); sfw_rec(&w); sfw_u64(&w, 1, 0); sfw_end_rec(&w); sfw_end(&w);
        sfw_sec(&w, f, "handles", 1);
        for (int i = 0; which == 0 && i < 3 * MAX_H; i++) { sfw_rec(&w); sfw_u64(&w, 1, 100); sfw_u64(&w, 2, S2A_OBJ_THREAD); sfw_end_rec(&w); }   // 同一格重复 3 × MAX_H 条
        sfw_end(&w); fwrite(&nt, 4, 1, f);
        sfw_sec(&w, f, "threads", 1); if (which == 1) { sfw_rec(&w); sfw_end_rec(&w); } sfw_end(&w);
        rewind(f); rc = s2a_snap_kernel_load(f, NULL);
    }
    CHECK(rc == -1, "%s：期望 -1 → 实 %d", name, rc); fclose(f);
}
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "用法：%s mem-entry|nested|nested-life|sigurg-guest|sigurg-host-cb|sigurg-no-gstack|gate-life|gate-snap|guest-return-life [冻结时限毫秒]\n", argv[0]); return 2; }
    if (argc > 2) g_timeout_ms = atoi(argv[2]);
    setenv("S2A_CORES", "0", 1);
    pthread_key_create(&g_key18, NULL); pthread_key_create(&g_keytls, NULL); pthread_key_create(&g_keytlr, NULL); pthread_key_create(&g_keygate, NULL);
    pthread_key_create(&g_fix_xs_key, NULL);
    s2a_thread_main_init(); g_me = thread_current_or_null();
    if (!g_me) { fprintf(stderr, "FAIL 主线程没登记\n"); return 1; }
    if (!strcmp(argv[1], "mem-entry")) case_mem_entry();
    else if (!strcmp(argv[1], "nested")) case_nested();
    else if (!strcmp(argv[1], "nested-life")) case_nested_life();
    else if (!strcmp(argv[1], "sigurg-guest")) case_sigurg_guest();
    else if (!strcmp(argv[1], "sigurg-host-cb")) case_sigurg_refused("sigurg-host-cb", 0x5107, 512);
    else if (!strcmp(argv[1], "sigurg-no-gstack")) case_sigurg_refused("sigurg-no-gstack", 0, 0);
    else if (!strcmp(argv[1], "gate-life")) case_gate_life();
    else if (!strcmp(argv[1], "gate-snap")) case_gate_snap();
    else if (!strcmp(argv[1], "guest-return-life")) case_guest_return_life();
    else if (!strcmp(argv[1], "bad-handles")) bad_load(argv[1], 0);   // 句柄记录比句柄表多
    else if (!strcmp(argv[1], "bad-threads")) bad_load(argv[1], 1);   // 线程条数 2^32 - 1，内容只有 1 条
    else if (!strcmp(argv[1], "bad-hlog")) bad_load(argv[1], 2);      // 句柄日志项数 2^31 - 1，内容只有 10 字节
    else { fprintf(stderr, "认不得用例 %s\n", argv[1]); return 2; }
    if (!fails) printf("PASS %s\n", argv[1]);
    return fails ? 1 : 0;
}
