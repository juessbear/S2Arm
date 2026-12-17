// 工具宿主的安卓钩子替身：走安卓分支的共用 runtime 源码（thread.c / crash.c / loader.c 等）
// 在非安卓平台上引用的安卓原生层入口。工具模式不跑游戏局、不起 VM owner / fault dispatcher，
// 这些钩子在工具路径上要么不被调、要么语义上应为空转——给显式替身，不做隐式链接豁免。
#include "native.h"
#include "s2a_hostapi.h"
#include <stdint.h>

// thread.c（非苹果路径）：VM barrier 在安卓上是 vm owner 的停世界闸；工具宿主没有 vm owner，空转
void android_vm_barrier(void *t) { (void)t; }
void android_vm_barrier_poll(void *sleeper, int (*boundary)(void *)) { (void)sleeper; (void)boundary; }

// crash.c 安卓分支引用的 fault dispatcher 面：工具宿主不装 fault dispatcher（安卓 fault.c 是
// bionic 专用），信号处理退缺省（进程死、抽取段拿非 0 退出）。
__attribute__((weak)) int s2a_android_fault_thread_init(void) { return 0; }
__attribute__((weak)) void s2a_android_fault_dispatch_reset(void) {}
__attribute__((weak)) uint64_t s2a_android_fault_ec(void) { return 0; }
__attribute__((weak)) uint64_t s2a_android_fault_esr(void) { return 0; }
__attribute__((weak)) int s2a_android_fault_handle(void *info, void *ctx) { (void)info; (void)ctx; return 0; }
__attribute__((weak)) void s2a_android_fault_redirect_call(void) {}
__attribute__((weak)) int s2a_android_fault_thread_active(void) { return 0; }
__attribute__((weak)) int s2a_android_is_host_code(uint64_t pc) { (void)pc; return 0; }
__attribute__((weak)) int s2a_android_guest_writers_installed(void) { return 0; }
__attribute__((weak)) const s2a_host_api_v1 *s2a_host_get(void) { return NULL; }

// NRO 现场改写面（android/native/nro_rewrite.c 提供；工具宿主只装 main，nn::ro 不跑）
__attribute__((weak)) int s2a_nro_keep(const uint8_t *bytes, uint64_t size, const uint8_t sha[32]) { (void)bytes; (void)size; (void)sha; return 0; }
__attribute__((weak)) int s2a_nro_map(const uint8_t sha[32], uint64_t size, uint64_t bss, uint64_t *base) { (void)sha; (void)size; (void)bss; (void)base; return 0; }
__attribute__((weak)) void s2a_nro_table_reset(void) {}

// 内存服务钩子（thread.c / gate.c 安卓分支的 svc 面接 android/native/memory.c VM owner；
// 工具宿主没有 VM owner，svc 请求按未处理走）
__attribute__((weak)) void s2a_android_memory_svc_enter(int num, uint64_t *regs) { (void)num; (void)regs; }
__attribute__((weak)) void s2a_android_memory_svc_enter_nested(int num, uint64_t *regs) { (void)num; (void)regs; }
__attribute__((weak)) void s2a_android_memory_svc_finish(int num, uint64_t *regs) { (void)num; (void)regs; }
__attribute__((weak)) int s2a_android_memory_svc_unhandled(int num) { (void)num; return 0; }

// 工具宿主没有的运行面：文件后备窗口（匿名窗口即无后备）、停机闸、宿主内存读数（自检口径）
__attribute__((weak)) void s2a_guest_commit(uint64_t a, uint64_t n) { (void)a; (void)n; }
__attribute__((weak)) int s2a_svc_stopping(void) { return 0; }
__attribute__((weak)) uint64_t s2a_host_mem_avail(void) { return 0; }
__attribute__((weak)) int s2a_track_backing_busy(uint64_t a, uint64_t n) { (void)a; (void)n; return 0; }
__attribute__((weak)) void *s2a_tail_map(uint64_t len, int user, int prot) { (void)user; (void)prot; (void)len; return NULL; }
__attribute__((weak)) void s2a_tail_unmap(void *p, uint64_t len, int user) { (void)user; (void)len; (void)p; }

// 宽屏源登记（loader 安卓分支读宽屏源；宽屏门在工具宿主关闭）
__attribute__((weak)) void s2a_widen_source_begin(void) {}
__attribute__((weak)) void s2a_widen_source_policy(unsigned i, const void *bytes, size_t length) { (void)i; (void)bytes; (void)length; }
__attribute__((weak)) void s2a_widen_load_source(void *m, const void *bytes, size_t length) { (void)m; (void)bytes; (void)length; }
__attribute__((weak)) void s2a_android_fault_thread_fini(void) {}
