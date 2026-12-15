// 即时存档地址固定：只占地址的两个原语（android/native/memory.c）。用例名由 argv[1] 选，失败 return 1 并往 stderr 打一行原因。
#include "memory.h"
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define GIB (1ull << 30)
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

int main(int argc, char **argv) {
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        {"at-free", at_free}, {"at-busy", at_busy}, {"at-bad", at_bad},
        {"ladder-first", ladder_first}, {"ladder-skip", ladder_skip}, {"ladder-none", ladder_none},
    };
    if (argc != 2) { fprintf(stderr, "用法: %s <用例>\n", argv[0]); return 2; }
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++)
        if (!strcmp(argv[1], cases[i].name)) return cases[i].fn();
    fprintf(stderr, "未知用例 %s\n", argv[1]);
    return 2;
}
