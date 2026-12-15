// 命令记录区 / 虚拟池区切块，苹果（vawin.c）与安卓（vawin_android.inc）窗口共用；苹果段逐字照搬。
// 包含方约定：include 之前定义 `static uint64_t g_ca_base, g_va_cap; static int g_ca_cut;`
//   （命令记录区基址 / 虚拟池区长 / 切不切），并提供 LOG（native.h）、<pthread.h>、<sys/mman.h>。
// 本文件定义 CMD_ARENA、g_ca_used / g_va_used / g_ca_mu 与下面 8 个 s2a_*_arena_* 函数。
#define CMD_ARENA (1ull << 30)
static uint64_t g_ca_used, g_va_used;   // g_ca_base / g_ca_cut / g_va_cap 由包含方在 include 之前定义（vawin.c：s2a_window_snap_late 要用）
static pthread_mutex_t g_ca_mu = PTHREAD_MUTEX_INITIALIZER;
void *s2a_cmd_arena_map(uint64_t len) {   // 录的进程：切一段可读写的；没有区 / 放的进程 / 切满返回 NULL（调用方退回 mmap(NULL)）
    if (!g_ca_base || !g_ca_cut || !len) return NULL;
    uint64_t n = (len + 16383) & ~16383ull; void *r = NULL;
    pthread_mutex_lock(&g_ca_mu);
    if (g_ca_used + n <= CMD_ARENA) {
        void *m = mmap((void *)(g_ca_base + g_ca_used), n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
        if (m == (void *)(g_ca_base + g_ca_used)) { r = m; g_ca_used += n; }
    } else { static int once; if (!once++) LOG("【红】命令记录区 %llu MB 切满：之后的命令记录宿主块回放放不回", (unsigned long long)(CMD_ARENA >> 20)); }
    pthread_mutex_unlock(&g_ca_mu);
    return r;
}
void *s2a_vp_arena_map(uint64_t len) {   // 录的进程：给一段不可访问的地址（区里本来就是本进程的 PROT_NONE 保留）；没有区 / 放的进程 / 切满返回 NULL
    if (!g_ca_base || !g_ca_cut || !len) return NULL;
    uint64_t n = (len + 16383) & ~16383ull; void *r = NULL;
    pthread_mutex_lock(&g_ca_mu);
    if (g_va_used + n <= g_va_cap) { r = (void *)(g_ca_base + CMD_ARENA + g_va_used); g_va_used += n; }
    else { static int once; if (!once++) LOG("【红】虚拟池区 %llu GB 切满：之后的虚拟池回放放不回", (unsigned long long)(g_va_cap >> 30)); }
    pthread_mutex_unlock(&g_ca_mu);
    return r;
}
int s2a_vp_arena_has(const void *p, uint64_t n) { uint64_t a = (uint64_t)(uintptr_t)p, b = g_ca_base + CMD_ARENA; return g_ca_base && a >= b && a + n <= b + g_va_cap; }
// 即时存档：命令记录区 / 虚拟池区的基址与已用量（存时记、恢复后接着切）
uint64_t s2a_snap_arena_len(void) { return g_ca_base ? CMD_ARENA + g_va_cap : 0; }   // 即时存档：命令记录区 + 虚拟池区的总长（记进清单，恢复按它同址占）
void s2a_snap_arena_get(uint64_t *base, uint64_t *used, uint64_t *vused) { pthread_mutex_lock(&g_ca_mu); *base = g_ca_base; *used = g_ca_used; *vused = g_va_used; pthread_mutex_unlock(&g_ca_mu); }
void s2a_snap_arena_set(uint64_t used, uint64_t vused) { pthread_mutex_lock(&g_ca_mu); if (used > g_ca_used) g_ca_used = used; if (vused > g_va_used) g_va_used = vused; pthread_mutex_unlock(&g_ca_mu); }
int s2a_cmd_arena_has(const void *p, uint64_t n) { uint64_t a = (uint64_t)(uintptr_t)p; return g_ca_base && a >= g_ca_base && a + n <= g_ca_base + CMD_ARENA; }
// 区里的块还回：盖回不可访问（地址不再切，录局里会话重建才走到）
void s2a_cmd_arena_unmap(void *p, uint64_t len) { if (s2a_cmd_arena_has(p, len)) mmap(p, len, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0); else munmap(p, len); }
