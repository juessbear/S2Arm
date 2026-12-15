// 即时存档地址固定：只占地址的两个原语（android/native/memory.c）+ 命令记录区切块（runtime/src/cmd_arena_cut.inc）。用例名由 argv[1] 选，失败 return 1 并往 stderr 打一行原因。
#include "memory.h"
#include "native.h"   // LOG（命令记录区切块用）
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define GIB (1ull << 30)
#define MIB (1ull << 20)

// 包含方的约定：include 之前定义命令记录区基址 / 切不切 / 虚拟池区长。
static uint64_t g_ca_base, g_va_cap = 64ull << 30; static int g_ca_cut;
#include "cmd_arena_cut.inc"
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; } } while (0)

// 找一段 1 GiB 的空地址：占住再放掉，返回起点。
static uint64_t find_free(void) {
    void *p = mmap(NULL, GIB, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return 0;
    munmap(p, GIB);
    return (uint64_t)(uintptr_t)p;
}

static int at_free(void) {
    uint64_t at = find_free();
    CHECK(at);
    void *out = (void *)1;
    CHECK(s2a_android_reserve_at(at, GIB, &out) == 0);
    CHECK((uint64_t)(uintptr_t)out == at);
    // 不带 MAP_FIXED 提示到占位段中间：占位生效的话，内核必须把它放到段外。
    void *h = mmap((void *)(uintptr_t)(at + GIB / 2), 4096, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    CHECK(h != MAP_FAILED);
    uint64_t hp = (uint64_t)(uintptr_t)h;
    int inside = hp >= at && hp < at + GIB;
    munmap(h, 4096);
    CHECK(!inside);
    munmap(out, GIB);
    return 0;
}

static int at_busy(void) {
    uint64_t at = find_free();
    CHECK(at);
    uint8_t *mid = (uint8_t *)(uintptr_t)(at + GIB / 2);
    // 刚放掉的地址，单线程，直接 MAP_FIXED 摆一页可写映射。
    CHECK(mmap(mid, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == (void *)mid);
    memset(mid, 0x5a, 4096);
    void *out = (void *)1;
    CHECK(s2a_android_reserve_at(at, GIB, &out) == EEXIST);
    CHECK(out == NULL);
    for (int i = 0; i < 4096; i++) CHECK(mid[i] == 0x5a);
    CHECK(munmap(mid, 4096) == 0);
    CHECK(s2a_android_reserve_at(at, GIB, &out) == 0);   // 失败没留下映射：整段能原址占回
    CHECK((uint64_t)(uintptr_t)out == at);
    munmap(out, GIB);
    return 0;
}

static int at_bad(void) {
    uint64_t pg = (uint64_t)sysconf(_SC_PAGESIZE);
    void *out = (void *)1;
    CHECK(s2a_android_reserve_at(0, pg, &out) == EINVAL);
    CHECK(s2a_android_reserve_at(pg + 1, pg, &out) == EINVAL);
    CHECK(s2a_android_reserve_at(pg, 0, &out) == EINVAL);
    CHECK(s2a_android_reserve_at(pg, pg + 1, &out) == EINVAL);
    CHECK(s2a_android_reserve_at(UINT64_MAX - pg + 1, 2 * pg, &out) == EINVAL);
    CHECK(s2a_android_reserve_at(pg, pg, NULL) == EINVAL);
    CHECK(out == NULL);
    return 0;
}

static int ladder_first(void) {
    void *out = NULL;
    unsigned rung = 0;
    CHECK(s2a_android_reserve_ladder(GIB, GIB, 1ull << 39, &out, &rung) == 0);
    CHECK(rung == 1);
    CHECK((uint64_t)(uintptr_t)out == 0x1000000000ull);
    printf("base=%#llx\n", (unsigned long long)(uintptr_t)out);
    munmap(out, GIB);
    return 0;
}

static int ladder_skip(void) {
    void *blk = mmap((void *)0x1000000000ull, 4096, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    CHECK(blk == (void *)0x1000000000ull);
    void *out = NULL;
    unsigned rung = 0;
    CHECK(s2a_android_reserve_ladder(GIB, GIB, 1ull << 39, &out, &rung) == 0);
    CHECK(rung == 2);
    CHECK((uint64_t)(uintptr_t)out == 0x2000000000ull);
    munmap(out, GIB);
    munmap(blk, 4096);
    return 0;
}

static int ladder_none(void) {
    void *out = (void *)1;
    unsigned rung = 0;
    CHECK(s2a_android_reserve_ladder(GIB, (size_t)sysconf(_SC_PAGESIZE), 1ull << 30, &out, &rung) == ENOMEM);
    CHECK(out == NULL);
    return 0;
}

// 命令记录区 + 虚拟池区的测试地盘：PROT_NONE 的 1 GiB + 64 MiB，重置切块状态。
static uint8_t *arena_setup(void) {
    void *p = mmap(NULL, GIB + 64 * MIB, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return NULL;
    g_ca_base = (uint64_t)(uintptr_t)p; g_ca_cut = 1; g_va_cap = 64 * MIB; g_ca_used = g_va_used = 0;
    return p;
}

static int cut_seq(void) {
    uint8_t *b = arena_setup(); CHECK(b);
    CHECK(s2a_cmd_arena_map(100) == b);
    CHECK(s2a_cmd_arena_map(16385) == b + 16384);
    uint8_t *c = s2a_cmd_arena_map(1);
    CHECK(c == b + 16384 + 32768);
    memset(c, 0x11, 16384); memset(b, 0x22, 16384);   // 切出的块可写
    CHECK(c[16383] == 0x11 && b[16383] == 0x22);
    return 0;
}

static int cut_full(void) {
    uint8_t *b = arena_setup(); CHECK(b);
    CHECK(s2a_cmd_arena_map(GIB) == b);
    CHECK(s2a_cmd_arena_map(1) == NULL);
    return 0;
}

static int cut_off(void) {
    uint8_t *b = arena_setup(); CHECK(b);
    g_ca_cut = 0;
    CHECK(s2a_cmd_arena_map(100) == NULL);
    g_ca_cut = 1; g_ca_base = 0;
    CHECK(s2a_cmd_arena_map(100) == NULL);
    CHECK(s2a_vp_arena_map(100) == NULL);
    CHECK(s2a_snap_arena_len() == 0);
    return 0;
}

static int vp_seq(void) {
    uint8_t *b = arena_setup(); CHECK(b);
    CHECK(s2a_vp_arena_map(MIB) == b + GIB);
    CHECK(s2a_vp_arena_map(63 * MIB) == b + GIB + MIB);
    CHECK(s2a_vp_arena_map(1) == NULL);   // 64 MiB 切满
    CHECK(s2a_vp_arena_has(b + GIB, 1) == 1);
    CHECK(s2a_vp_arena_has(b + GIB + 64 * MIB - 1, 1) == 1);
    CHECK(s2a_vp_arena_has(b + GIB + 64 * MIB, 1) == 0);
    CHECK(s2a_snap_arena_len() == GIB + 64 * MIB);
    return 0;
}

static int has_bounds(void) {
    uint8_t *b = arena_setup(); CHECK(b);
    CHECK(s2a_cmd_arena_has(b + GIB - 1, 1) == 1);
    CHECK(s2a_cmd_arena_has(b + GIB - 1, 2) == 0);
    return 0;
}

static int unmap_reserved(void) {
    uint8_t *b = arena_setup(); CHECK(b);
    uint8_t *c = s2a_cmd_arena_map(16384); CHECK(c == b);
    memset(c, 0x33, 16384);
    unsigned char vec[1];
    CHECK(mincore(c, 4096, vec) == 0 && (vec[0] & 1));   // 写过：常驻
    s2a_cmd_arena_unmap(c, 16384);
    CHECK(mincore(c, 4096, vec) == 0 && !(vec[0] & 1));   // 盖回 PROT_NONE 匿名映射：不常驻
    // 地址仍被占着：带提示的 mmap 不会落进区里。
    void *h = mmap(c, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    CHECK(h != MAP_FAILED);
    uint64_t hp = (uint64_t)(uintptr_t)h;
    int inside = hp >= g_ca_base && hp < g_ca_base + GIB;
    munmap(h, 4096);
    CHECK(!inside);
    return 0;
}

static int set_raises(void) {
    uint8_t *b = arena_setup(); CHECK(b);
    uint64_t base, used, vused;
    s2a_snap_arena_set(32768, 0);
    s2a_snap_arena_get(&base, &used, &vused);
    CHECK(base == (uint64_t)(uintptr_t)b && used == 32768 && vused == 0);
    s2a_snap_arena_set(16384, 0);   // 只升不降
    s2a_snap_arena_get(&base, &used, &vused);
    CHECK(used == 32768);
    return 0;
}

int main(int argc, char **argv) {
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        {"at-free", at_free}, {"at-busy", at_busy}, {"at-bad", at_bad},
        {"ladder-first", ladder_first}, {"ladder-skip", ladder_skip}, {"ladder-none", ladder_none},
        {"cut-seq", cut_seq}, {"cut-full", cut_full}, {"cut-off", cut_off}, {"vp-seq", vp_seq},
        {"has-bounds", has_bounds}, {"unmap-reserved", unmap_reserved}, {"set-raises", set_raises},
    };
    if (argc != 2) { fprintf(stderr, "用法: %s <用例>\n", argv[0]); return 2; }
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++)
        if (!strcmp(argv[1], cases[i].name)) return cases[i].fn();
    fprintf(stderr, "未知用例 %s\n", argv[1]);
    return 2;
}
