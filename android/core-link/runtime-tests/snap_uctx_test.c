// 信号帧（ucontext_t）与快照寄存器互换（runtime/src/snap_uctx.h），本机真信号往返。
//   装：SIGUSR1 处理器用 snap_uc_put 把造好的现场写进帧，sigreturn 后落到 land；land 把 x0–x30、sp、q0–q31、fpcr、fpsr、NZCV 存进 g_land，
//   再用 svc 发 tgkill(SIGUSR1)（x0–x2、x8 被占）；取：处理器用 snap_uc_get 取第二份现场，把帧的 pc / sp 改到 land_back，由它 siglongjmp 回测试主体。
//   用例由 run_snap_engine.py 逐个起新进程。不是 Linux aarch64 时打 SKIP 回 0。
#include <stdio.h>
#include <string.h>
#include "snap_uctx.h"

#if defined(__linux__) && defined(__aarch64__)
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

// g_land：[0..30] x0–x30、[31] sp、[32..95] q0–q31、[96] fpcr、[97] fpsr、[98] nzcv
uint64_t g_land[99] __attribute__((aligned(16)));
void land(void);
__asm__(
    ".text\n.p2align 2\n.globl land\n.type land, %function\nland:\n"
    "hint #34\n"                                   // bti c
    "str x0, [sp, #-16]!\n"
    "adrp x0, g_land\nadd x0, x0, :lo12:g_land\n"
    "stp x1, x2, [x0, #8]\nstp x3, x4, [x0, #24]\nstp x5, x6, [x0, #40]\nstp x7, x8, [x0, #56]\n"
    "stp x9, x10, [x0, #72]\nstp x11, x12, [x0, #88]\nstp x13, x14, [x0, #104]\nstp x15, x16, [x0, #120]\n"
    "stp x17, x18, [x0, #136]\nstp x19, x20, [x0, #152]\nstp x21, x22, [x0, #168]\nstp x23, x24, [x0, #184]\n"
    "stp x25, x26, [x0, #200]\nstp x27, x28, [x0, #216]\nstp x29, x30, [x0, #232]\n"
    "ldr x1, [sp], #16\nstr x1, [x0]\nmov x1, sp\nstr x1, [x0, #248]\n"
    "add x1, x0, #256\n"
    "stp q0, q1, [x1, #0]\nstp q2, q3, [x1, #32]\nstp q4, q5, [x1, #64]\nstp q6, q7, [x1, #96]\n"
    "stp q8, q9, [x1, #128]\nstp q10, q11, [x1, #160]\nstp q12, q13, [x1, #192]\nstp q14, q15, [x1, #224]\n"
    "stp q16, q17, [x1, #256]\nstp q18, q19, [x1, #288]\nstp q20, q21, [x1, #320]\nstp q22, q23, [x1, #352]\n"
    "stp q24, q25, [x1, #384]\nstp q26, q27, [x1, #416]\nstp q28, q29, [x1, #448]\nstp q30, q31, [x1, #480]\n"
    "mrs x1, fpcr\nstr x1, [x0, #768]\nmrs x1, fpsr\nstr x1, [x0, #776]\nmrs x1, nzcv\nstr x1, [x0, #784]\n"
    "mov x8, #178\nsvc #0\nmov x1, x0\n"          // gettid
    "mov x8, #172\nsvc #0\n"                       // getpid
    "mov x2, #10\nmov x8, #131\nsvc #0\n"          // tgkill(pid, tid, SIGUSR1)
    "brk #0\n"
    ".size land, .-land\n");

enum { M_LOAD, M_CAPTURE };
static volatile int g_mode;
static sigjmp_buf g_back;
static uint64_t g_regs[34], g_cap[34], g_x18_before;
static uint8_t g_neon[512], g_cap_neon[512];
static uint32_t g_fpsr, g_fpcr, g_cap_fpsr, g_cap_fpcr;
static int g_put_rc = -2, g_get_rc = -2;
static uint8_t g_stack[64 * 1024] __attribute__((aligned(16)));

static void land_back(void) { siglongjmp(g_back, 1); }

static void on_usr1(int sig, siginfo_t *si, void *ctx) {
    (void)sig; (void)si; ucontext_t *uc = ctx;
    if (g_mode == M_LOAD) {
        g_x18_before = uc->uc_mcontext.regs[18];
        g_put_rc = snap_uc_put(uc, g_regs, g_neon, g_fpsr, g_fpcr);
        g_mode = M_CAPTURE;
        if (g_put_rc) siglongjmp(g_back, 2);
    } else {
        g_get_rc = snap_uc_get(uc, g_cap, g_cap_neon, &g_cap_fpsr, &g_cap_fpcr);
        uc->uc_mcontext.pc = (uint64_t)(uintptr_t)land_back;
        uc->uc_mcontext.sp = (uint64_t)(uintptr_t)(g_stack + sizeof g_stack);
    }
}

// 装 → 落到 land → 取；回 0 表示两次信号都走完
static int roundtrip(void) {
    for (int i = 0; i < 31; i++) g_regs[i] = 0x5A00000000000000ull | (uint64_t)(i + 1) * 0x0001000100010001ull;
    g_regs[31] = (uint64_t)(uintptr_t)(g_stack + sizeof g_stack); g_regs[32] = (uint64_t)(uintptr_t)land; g_regs[33] = 0xA0000000u;
    for (int i = 0; i < 512; i++) g_neon[i] = (uint8_t)(i * 7 + 3);
    g_fpcr = 0x02C00000u; g_fpsr = 0x0800009Fu;   // fpcr：DN + 向零舍入；fpsr：QC + IDC + 五个累计异常位
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_usr1; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask);
    if (sigaction(SIGUSR1, &sa, NULL)) { perror("sigaction"); return -1; }
    g_mode = M_LOAD;
    int r = sigsetjmp(g_back, 1);
    if (r == 0) { raise(SIGUSR1); fprintf(stderr, "FAIL 信号返回后没有落到 land\n"); return -1; }
    __asm__ volatile("msr fpcr, xzr\nmsr fpsr, xzr");   // 现场装进去的舍入方式不留给后面的 C 代码
    if (r == 2) { fprintf(stderr, "FAIL snap_uc_put 回 %d\n", g_put_rc); return -1; }
    return 0;
}

int main(int argc, char **argv) {
    const char *c = argc > 1 ? argv[1] : "";
    if (!strcmp(c, "uctx-roundtrip")) {
        if (roundtrip()) return 1;
        CHECK(g_put_rc == 0); CHECK(g_get_rc == 0);
        // land 在 tgkill 之前存，只有 x18 不是装进去的值
        for (int i = 0; i < 31; i++) if (i != 18 && g_land[i] != g_regs[i]) { fprintf(stderr, "FAIL land x%d = %#llx，装进去 %#llx\n", i, (unsigned long long)g_land[i], (unsigned long long)g_regs[i]); g_fail = 1; }
        CHECK(g_land[31] == g_regs[31]);
        CHECK(!memcmp(&g_land[32], g_neon, 512));
        CHECK(g_land[96] == g_fpcr); CHECK(g_land[97] == g_fpsr); CHECK(g_land[98] == 0xA0000000u);
        // 第二份现场：x0–x2、x8 被 tgkill 占用，x18 见 uctx-x18-kept，pc 是 svc 之后
        for (int i = 0; i < 31; i++) if (i > 2 && i != 8 && i != 18 && g_cap[i] != g_regs[i]) { fprintf(stderr, "FAIL 取回 x%d = %#llx，装进去 %#llx\n", i, (unsigned long long)g_cap[i], (unsigned long long)g_regs[i]); g_fail = 1; }
        CHECK(g_cap[31] == g_regs[31]);
        CHECK((g_cap[33] & 0xF0000000u) == 0xA0000000u);
        CHECK(!memcmp(g_cap_neon, g_neon, 512));
        CHECK(g_cap_fpcr == g_fpcr); CHECK(g_cap_fpsr == g_fpsr);
    } else if (!strcmp(c, "uctx-x18-kept")) {
        if (roundtrip()) return 1;
        CHECK(g_x18_before != g_regs[18]);   // 否则本用例分不出写没写
        CHECK(g_land[18] == g_x18_before);
        CHECK(g_cap[18] == g_x18_before);
    } else if (!strcmp(c, "uctx-no-fpsimd")) {
        static ucontext_t uc, zero;
        uint64_t regs[34], regs0[34]; uint8_t neon[512], neon0[512]; uint32_t fpsr = 0x11, fpcr = 0x22;
        memset(regs, 0xCC, sizeof regs); memcpy(regs0, regs, sizeof regs); memset(neon, 0xDD, sizeof neon); memcpy(neon0, neon, sizeof neon);
        CHECK(snap_uc_get(&uc, regs, neon, &fpsr, &fpcr) == -1);
        CHECK(!memcmp(regs, regs0, sizeof regs)); CHECK(!memcmp(neon, neon0, sizeof neon)); CHECK(fpsr == 0x11); CHECK(fpcr == 0x22);
        CHECK(snap_uc_put(&uc, regs, neon, fpsr, fpcr) == -1);
        CHECK(!memcmp(&uc, &zero, sizeof uc));
    } else if (!strcmp(c, "uctx-pstate-nzcv")) {
        // 造的帧：pstate 带非 NZCV 位，__reserved 开头放一条 FPSIMD 记录；写入全 1 的 cpsr，只应换掉 NZCV
        static ucontext_t uc;
        struct fpsimd_context *rec = (struct fpsimd_context *)(void *)uc.uc_mcontext.__reserved;
        rec->head.magic = FPSIMD_MAGIC; rec->head.size = sizeof *rec;
        uc.uc_mcontext.pstate = 0x3C5;
        uint64_t regs[34] = {0}; uint8_t neon[512] = {0}; regs[33] = 0xFFFFFFFFu;
        CHECK(snap_uc_put(&uc, regs, neon, 0, 0) == 0);
        CHECK(uc.uc_mcontext.pstate == (0x3C5u | 0xF0000000u));
    } else { fprintf(stderr, "未知用例 %s\n", c); return 2; }
    return g_fail;
}
#else
int main(int argc, char **argv) { printf("SKIP %s：不是 Linux aarch64\n", argc > 1 ? argv[1] : ""); return 0; }
#endif
