// 信号帧（ucontext_t）与快照寄存器互换：regs[34] = x0–x28、fp、lr、sp、pc、cpsr（同 thread.c snap_mach_ctx），neon[32*16]，fpsr，fpcr。
//   x18：取原值；写回时不写。游戏代码对 x18 的读写已被改写器改到线程槽 g_key18（entry.S），硬件 x18 归宿主（安卓平台寄存器，可能是影子调用栈指针）。
//   pstate：写回只换 NZCV（0xF0000000），其余位保持帧里原值（内核 sigreturn 校验 pstate）。
//   向量寄存器、fpsr、fpcr 走 __reserved 里的 FPSIMD 记录；没有这条记录两个方向都回 -1，输出和帧都不动。
#ifndef S2A_SNAP_UCTX_H
#define S2A_SNAP_UCTX_H
#if defined(__linux__) && defined(__aarch64__)
#include <ucontext.h>
#if !defined(__OHOS__)   // 鸿蒙 musl 的 signal.h 已带这些记录的定义（同 thread.c）
#include <asm/sigcontext.h>
#endif
#include <stdint.h>
#include <string.h>

// 按字节走 __reserved：musl 把它声明成 long double[256]，bionic / glibc 是 4096 字节
static inline struct fpsimd_context *snap_uc_fpsimd(mcontext_t *mc) {
    uint8_t *base = (uint8_t *)mc->__reserved;
    for (size_t off = 0; off + sizeof(struct _aarch64_ctx) <= sizeof mc->__reserved;) {
        struct _aarch64_ctx *rec = (struct _aarch64_ctx *)(base + off);
        if (!rec->magic || rec->size < sizeof *rec || rec->size > sizeof mc->__reserved - off) break;
        if (rec->magic == FPSIMD_MAGIC && rec->size == sizeof(struct fpsimd_context)) return (struct fpsimd_context *)rec;
        off += rec->size;
    }
    return NULL;
}

static inline int snap_uc_get(const ucontext_t *uc, uint64_t regs[34], uint8_t neon[512], uint32_t *fpsr, uint32_t *fpcr) {
    const mcontext_t *mc = &uc->uc_mcontext;
    const struct fpsimd_context *fp = snap_uc_fpsimd((mcontext_t *)mc);
    if (!fp) return -1;
    for (int i = 0; i < 31; i++) regs[i] = mc->regs[i];
    regs[31] = mc->sp; regs[32] = mc->pc; regs[33] = mc->pstate;
    memcpy(neon, fp->vregs, 512); *fpsr = fp->fpsr; *fpcr = fp->fpcr;
    return 0;
}

static inline int snap_uc_put(ucontext_t *uc, const uint64_t regs[34], const uint8_t neon[512], uint32_t fpsr, uint32_t fpcr) {
    mcontext_t *mc = &uc->uc_mcontext;
    struct fpsimd_context *fp = snap_uc_fpsimd(mc);
    if (!fp) return -1;
    for (int i = 0; i < 31; i++) if (i != 18) mc->regs[i] = regs[i];
    mc->sp = regs[31]; mc->pc = regs[32];
    mc->pstate = (mc->pstate & ~(uint64_t)0xF0000000u) | (regs[33] & 0xF0000000u);
    memcpy(fp->vregs, neon, 512); fp->fpsr = fpsr; fp->fpcr = fpcr;
    return 0;
}
#endif
#endif
