// 即时存档映射对账与重开（D-CC27：恢复局里游戏抛 C++ 异常，SDK 展开器读客体栈区一处地址 SIGBUS，所在 128 MB 块恢复后从没打开过；
//   两边映射表项数一致，快照里又没留窗口的映射，定不了存档那一刻那里是什么）。
//   存档冻结时扫一遍地址窗口，把有访问权限的块（起止、当前 / 最大权限，相邻同权限合并）记进快照的 regions.bin；
//   恢复收尾时逐块对账：快照时可读、现在不可读的部分列出来（数量、大小、前几段）；恢复局崩在缺页上时，崩溃现场按表说出「快照时这里是什么」。
//   恢复收尾按表重开（snap_regions_reopen）：快照时可读、现在不可读的页按快照时的权限打开（内容是零：快照只存非零页，存了的已由页内容写回打开）。
//   写跟踪管着的页（graphics/track/track.c 设的保护）单独一类、照原样不动，不打穿跟踪。
//   宿主（runtime/src/snapshot.c、crash.c）与单测（runtime/tests/t_snap_regions.c）同一份
#ifndef S2A_SNAPREGIONS_H
#define S2A_SNAPREGIONS_H
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "snap_plat.h"   // snap_region（lo / hi / prot / maxprot）与映射区查询；权限位 1 读、2 写、4 执行（苹果 VM_PROT_* 同值）

enum { SNAP_PROT_R = 1, SNAP_PROT_W = 2, SNAP_PROT_X = 4, SNAP_PROT_ALL = 7 };

// 按地址递增问「第一个 hi > addr 的映射区」。苹果逐次问内核；Linux 一次读完 /proc/self/maps 存成表再查
//   （snap_plat_region_next 每次整份重读，几千段时是平方级，且按 16 KB 单元取整，这里要精确段界）
typedef struct { snap_region *v; int n, i; } snap_regions_cur;
#if defined(__APPLE__)
static inline int snap_regions_cur_open(snap_regions_cur *c) { c->v = NULL; c->n = c->i = 0; return 0; }
static inline int snap_regions_cur_next(snap_regions_cur *c, uint64_t addr, snap_region *r) { (void)c; return snap_plat_region_next(addr, r); }
#else
static inline int snap_regions_cur_open(snap_regions_cur *c) {   // 0 成、-1 读不了 / 分配不出
    c->v = NULL; c->n = c->i = 0;
    FILE *f = fopen("/proc/self/maps", "re"); if (!f) return -1;
    char *line = NULL, perm[5]; size_t lc = 0; int cap = 0, bad = 0;
    while (!bad && getline(&line, &lc, f) > 0) {
        unsigned long long l, h; if (sscanf(line, "%llx-%llx %4s", &l, &h, perm) != 3) continue;
        if (c->n == cap) { snap_region *w = realloc(c->v, sizeof *w * (size_t)(cap = cap ? cap * 2 : 256)); if (!w) { bad = 1; break; } c->v = w; }
        const uint32_t p = (perm[0] == 'r' ? SNAP_PROT_R : 0u) | (perm[1] == 'w' ? SNAP_PROT_W : 0u) | (perm[2] == 'x' ? SNAP_PROT_X : 0u);
        c->v[c->n++] = (snap_region){l, h, p, p};   // Linux 没有「最大权限」：填当前权限
    }
    bad |= ferror(f); free(line); fclose(f);
    if (bad) { free(c->v); c->v = NULL; c->n = 0; return -1; }
    return 0;
}
static inline int snap_regions_cur_next(snap_regions_cur *c, uint64_t addr, snap_region *r) {
    while (c->i < c->n && c->v[c->i].hi <= addr) c->i++;
    if (c->i >= c->n) return -1;
    *r = c->v[c->i]; return 0;
}
#endif
static inline void snap_regions_cur_close(snap_regions_cur *c) { free(c->v); c->v = NULL; }

// [base, base + size) 里当前有任何访问权限的块（读 / 写 / 执行任一），相邻且权限相同的并成一块。
//   回块数，*out 由调用方 free；扫描失败（分配不出）回 -1
static inline int snap_regions_scan(uint64_t base, uint64_t size, snap_region **out) {
    int n = 0, cap = 64; snap_regions_cur c; *out = NULL;
    snap_region *v = malloc(sizeof *v * (size_t)cap); if (!v) return -1;
    if (snap_regions_cur_open(&c)) { free(v); return -1; }
    for (uint64_t a = base; a < base + size; ) {
        snap_region r; if (snap_regions_cur_next(&c, a, &r) || r.lo >= base + size) break;
        uint64_t lo = r.lo < base ? base : r.lo, hi = r.hi > base + size ? base + size : r.hi; a = r.hi;
        uint32_t p = r.prot & SNAP_PROT_ALL, m = r.maxprot & SNAP_PROT_ALL;
        if (!p) continue;
        if (n && v[n - 1].hi == lo && v[n - 1].prot == p && v[n - 1].maxprot == m) { v[n - 1].hi = hi; continue; }
        if (n == cap) { snap_region *w = realloc(v, sizeof *v * (size_t)(cap *= 2)); if (!w) { free(v); snap_regions_cur_close(&c); return -1; } v = w; }
        v[n++] = (snap_region){lo, hi, p, m};
    }
    snap_regions_cur_close(&c); *out = v; return n;
}

// 对账：表 a（快照时）里可读的块，在当前进程里不可读（没映射或权限没有读）的部分，按地址顺序写进 miss（最多 max 段，相邻的并成一段；
//   prot 填快照时的权限、maxprot 填现在的当前权限，没映射 = 0）。回不可读的总段数（可多于 max），*bytes 回总字节数；读不了当前映射表回 -1
static inline int snap_regions_diff(const snap_region *a, int na, snap_region *miss, int max, uint64_t *bytes) {
    int n = 0; *bytes = 0; snap_regions_cur c; if (snap_regions_cur_open(&c)) return -1;
    for (int i = 0; i < na; i++) {
        if (!(a[i].prot & SNAP_PROT_R)) continue;
        for (uint64_t x = a[i].lo; x < a[i].hi; ) {
            snap_region r; uint64_t lo = x, hi; uint32_t now = 0;
            if (snap_regions_cur_next(&c, x, &r)) hi = a[i].hi;          // 之后都没映射
            else if (r.lo > x) hi = r.lo < a[i].hi ? r.lo : a[i].hi;     // x 处是空洞，到下一块为止
            else { hi = r.hi < a[i].hi ? r.hi : a[i].hi; now = r.prot & SNAP_PROT_ALL; }
            x = hi;
            if (now & SNAP_PROT_R) continue;
            *bytes += hi - lo;
            if (n && n <= max && miss[n - 1].hi == lo && miss[n - 1].prot == a[i].prot && miss[n - 1].maxprot == now) { miss[n - 1].hi = hi; continue; }
            if (n < max) miss[n] = (snap_region){lo, hi, a[i].prot, now};
            n++;
        }
    }
    snap_regions_cur_close(&c);
    return n;
}

// 按表重开：表 a（快照时）里可读的块，现在不可读的宿主页（pg 对齐）按快照时的权限打开；没映射的空洞补匿名页。
//   skip(页地址) 回非 0 的页照原样不动（写跟踪管着的页）。回打开的页数；*skipped 回跳过的页数，*failed 回打不开的页数
static inline uint64_t snap_regions_reopen(const snap_region *a, int na, uint64_t pg, int (*skip)(uint64_t), uint64_t *skipped, uint64_t *failed) {
    uint64_t n = 0; *skipped = *failed = 0;
    snap_region m[64]; uint64_t bytes = 0; int k = snap_regions_diff(a, na, m, 64, &bytes);
    while (k > 0) {
        for (int i = 0; i < k && i < 64; i++) {
            int prot = (m[i].prot & SNAP_PROT_R ? PROT_READ : 0) | (m[i].prot & SNAP_PROT_W ? PROT_WRITE : 0);   // 执行权不补：代码页不在这一类（快照只记、恢复由加载器重建）
            for (uint64_t p = m[i].lo & ~(pg - 1); p < m[i].hi; p += pg) {
                if (skip && skip(p)) { (*skipped)++; continue; }
                if (!mprotect((void *)(uintptr_t)p, (size_t)pg, prot)) { n++; continue; }
                void *r = mmap((void *)(uintptr_t)p, (size_t)pg, prot, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);   // 空洞：补零页
                if (r == (void *)(uintptr_t)p) n++; else (*failed)++;
            }
        }
        if (k <= 64 || *skipped || *failed) break;   // 一次最多列 64 段：还有就再对账一遍（跳过 / 失败的页会一直在，不再循环）
        k = snap_regions_diff(a, na, m, 64, &bytes);
    }
    return n;
}

// 地址在表里的哪一块（表按地址升序）；不在任何块里回 NULL。崩溃现场也调：不分配、不加锁
static inline const snap_region *snap_regions_find(const snap_region *a, int na, uint64_t addr) {
    int lo = 0, hi = na;
    while (lo < hi) { int mid = (lo + hi) / 2; if (a[mid].hi <= addr) lo = mid + 1; else hi = mid; }
    return lo < na && a[lo].lo <= addr && addr < a[lo].hi ? &a[lo] : NULL;
}

// 权限三个字母（r / w / x，没有的写 -）
static inline void snap_prot_str(uint32_t p, char s[4]) { s[0] = p & SNAP_PROT_R ? 'r' : '-'; s[1] = p & SNAP_PROT_W ? 'w' : '-'; s[2] = p & SNAP_PROT_X ? 'x' : '-'; s[3] = 0; }
#endif
