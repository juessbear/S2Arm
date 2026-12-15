// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 即时存档平台接缝（runtime/src/snap_plat.h）Linux 段主机单测：argv[1] 选例，通过回 0，失败写原因到 stderr 回 1。
#include "snap_plat.h"
#include "snapfile.h"
#include "imgpack.h"
#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define FAIL(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); return 1; } while (0)

static _Atomic int hits[1000];
static void hit(void *ctx, size_t i) { (void)ctx; atomic_fetch_add(&hits[i], 1); }

static int check_apply(size_t n) {
    for (int i = 0; i < 1000; i++) atomic_store(&hits[i], 0);
    snap_plat_apply(n, NULL, hit);
    for (size_t i = 0; i < 1000; i++) {
        int want = i < n ? 1 : 0, got = atomic_load(&hits[i]);
        if (got != want) FAIL("apply n=%zu：下标 %zu 命中 %d 次，期望 %d", n, i, got, want);
    }
    return 0;
}
static int t_apply(void) {
    static const size_t ns[] = {0, 1, 7, 1000};
    for (size_t k = 0; k < sizeof ns / sizeof *ns; k++) if (check_apply(ns[k])) return 1;
    return 0;
}
static int t_apply_nothread(void) { snap_plat_test_fail_threads = 1; return check_apply(100); }

static int t_cond(void) {
    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
    pthread_mutex_lock(&mu);
    uint64_t t0 = snap_plat_now_ns();
    int rc = snap_plat_cond_wait_ns(&cv, &mu, 50000000ull);
    uint64_t ms = (snap_plat_now_ns() - t0) / 1000000ull;
    pthread_mutex_unlock(&mu);
    if (rc != ETIMEDOUT) FAIL("cond：返回 %d，期望 ETIMEDOUT(%d)", rc, ETIMEDOUT);
    if (ms < 40 || ms > 500) FAIL("cond：耗时 %llu ms，期望 [40, 500]", (unsigned long long)ms);
    return 0;
}

static int t_exe(void) {
    char buf[PATH_MAX], *want = realpath("/proc/self/exe", NULL);
    if (!want) FAIL("exe：realpath(/proc/self/exe) 失败 errno=%d", errno);
    if (snap_plat_exe_path(buf, sizeof buf) != 0) FAIL("exe：snap_plat_exe_path 失败 errno=%d", errno);
    if (strcmp(buf, want)) FAIL("exe：得到 %s，期望 %s", buf, want);
    char small[4]; errno = 0;   // 装不下：不能回截断的路径
    if (snap_plat_exe_path(small, sizeof small) != -1 || errno != ENAMETOOLONG) FAIL("exe：cap=4 期望 -1 / ENAMETOOLONG，实 errno=%d", errno);
    free(want);
    return 0;
}

static int t_free(void) {
    FILE *f = tmpfile(); uint64_t out = 0;
    if (!f) FAIL("free：tmpfile 失败 errno=%d", errno);
    if (snap_plat_free_bytes(fileno(f), &out) != 0) FAIL("free：返回非 0 errno=%d", errno);
    if (out == 0) FAIL("free：可用字节为 0");
    fclose(f);
    return 0;
}

static int t_footprint(void) {
    uint64_t a = snap_plat_footprint_mb();
    size_t n = 64u << 20; volatile char *p = malloc(n);
    if (!p) FAIL("footprint：malloc 失败");
    for (size_t i = 0; i < n; i += 4096) p[i] = 1;
    uint64_t b = snap_plat_footprint_mb();
    if (b < a + 32) FAIL("footprint：写前 %llu MB，写后 %llu MB，期望至少多 32", (unsigned long long)a, (unsigned long long)b);
    free((void *)p);
    return 0;
}

#define U ((size_t)SNAP_PLAT_UNIT)
// 映射 units 个 16 KiB 单位、起址按 16 KiB 对齐：先占 units + 1 个单位，剪掉对齐余量（尾部总留一段空，不与后面的映射合并），再 MAP_FIXED 盖上
static uint8_t *map16(size_t units, int prot, int flags, int fd, off_t off) {
    size_t n = units * U;
    uint8_t *r = mmap(NULL, n + U, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (r == MAP_FAILED) return NULL;
    uint8_t *p = (uint8_t *)(((uintptr_t)r + U - 1) & ~(uintptr_t)(U - 1));
    if (p > r) munmap(r, (size_t)(p - r));
    munmap(p + n, (size_t)(r + n + U - (p + n)));
    return mmap(p, n, prot, flags | MAP_FIXED, fd, off) == MAP_FAILED ? NULL : p;
}
static uint8_t *anon16(size_t units, int prot) { return map16(units, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); }

static int t_res_unit(void) {
    uint8_t *p = anon16(4, PROT_READ | PROT_WRITE); char vec[4 + 16];
    if (!p) FAIL("res-unit：mmap 失败 errno=%d", errno);
    p[U + 3 * 4096] = 1; p[3 * U] = 1;
    memset(vec, 0, 4); memset(vec + 4, 0xA5, 16);
    if (snap_plat_residency((uint64_t)(uintptr_t)p, 4 * U, vec) != 0) FAIL("res-unit：返回非 0 errno=%d", errno);
    if (!(vec[1] & SNAP_RES_INCORE) || !(vec[3] & SNAP_RES_INCORE)) FAIL("res-unit：vec[1]=%d vec[3]=%d，期望含 INCORE", vec[1], vec[3]);
    if (vec[0] || vec[2]) FAIL("res-unit：vec[0]=%d vec[2]=%d，期望 0", vec[0], vec[2]);
    for (int i = 4; i < 20; i++) if ((uint8_t)vec[i] != 0xA5) FAIL("res-unit：vec[%d]=%#x 被写，只该写 4 字节", i, (uint8_t)vec[i]);
    return 0;
}

static int t_res_swap(void) {
    FILE *f = fopen("/proc/swaps", "r"); char line[256]; int lines = 0;
    if (f) { while (fgets(line, sizeof line, f)) lines++; fclose(f); }
    uint8_t *p = anon16(1, PROT_READ | PROT_WRITE); char vec[1] = {0};
    if (!p) FAIL("res-swap：mmap 失败 errno=%d", errno);
    memset(p, 0x11, U);
    if (lines <= 1 || (madvise(p, U, MADV_PAGEOUT) != 0 && errno == EINVAL)) { fprintf(stderr, "未测：主机无交换或内核不支持 MADV_PAGEOUT\n"); return 77; }
    for (uint64_t t0 = snap_plat_now_ns(); ; usleep(10000)) {
        if (snap_plat_residency((uint64_t)(uintptr_t)p, U, vec) != 0) FAIL("res-swap：返回非 0 errno=%d", errno);
        if (!(vec[0] & SNAP_RES_INCORE)) break;
        if (snap_plat_now_ns() - t0 > 2000000000ull) FAIL("res-swap：2 秒后仍驻留 vec[0]=%d", vec[0]);
    }
    if (!(vec[0] & SNAP_RES_PAGED_OUT)) FAIL("res-swap：vec[0]=%d，期望含 PAGED_OUT", vec[0]);
    return 0;
}

static int t_region(void) {
    uint8_t *p = anon16(3, PROT_READ | PROT_WRITE); snap_region r; uint64_t a = (uint64_t)(uintptr_t)p;
    if (!p) FAIL("region：mmap 失败 errno=%d", errno);
    mprotect(p, U, PROT_READ); mprotect(p + 2 * U, U, PROT_NONE);
    static const uint32_t want[3] = {1, 3, 0};
    for (int i = 0; i < 3; i++) {
        if (snap_plat_region_next(a, &r) != 0) FAIL("region：第 %d 段没查到 errno=%d", i, errno);
        if (r.lo != (uint64_t)(uintptr_t)p + i * U || r.hi != r.lo + U) FAIL("region：第 %d 段 [%#llx, %#llx)，期望 [%#llx, +%#zx)", i, (unsigned long long)r.lo, (unsigned long long)r.hi, (unsigned long long)(uintptr_t)(p + i * U), U);
        if (r.prot != want[i] || !(r.maxprot & 1)) FAIL("region：第 %d 段 prot=%u maxprot=%u，期望 prot=%u、maxprot 含读", i, r.prot, r.maxprot, want[i]);
        a = r.hi;
    }
    if (snap_plat_region_next(a, &r) == 0 && r.lo < a) FAIL("region：从 %#llx 查到 [%#llx, %#llx)，落在前三段里", (unsigned long long)a, (unsigned long long)r.lo, (unsigned long long)r.hi);
    uint8_t *x = anon16(1, PROT_READ | PROT_EXEC);
    if (!x) FAIL("region：mmap R|X 失败 errno=%d", errno);
    if (snap_plat_region_next((uint64_t)(uintptr_t)x, &r) != 0 || r.lo > (uint64_t)(uintptr_t)x) FAIL("region：R|X 段没查到 errno=%d", errno);
    if (!s2a_prot_is_code((int)r.prot, (int)r.maxprot)) FAIL("region：R|X 段 prot=%u maxprot=%u 不算代码页", r.prot, r.maxprot);
    return 0;
}

static int t_obj(void) {
    int fd = memfd_create("snap-obj", 0); snap_region_obj r;
    if (fd < 0 || ftruncate(fd, 8 * U)) FAIL("obj：memfd 失败 errno=%d", errno);
    uint8_t *A = map16(4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), *B = map16(4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 4 * U), *C = anon16(1, PROT_READ | PROT_WRITE);
    if (!A || !B || !C) FAIL("obj：mmap 失败 errno=%d", errno);
    uint64_t o = snap_plat_fd_obj(fd);
    if (!o) FAIL("obj：fd_obj 为 0");
    if (snap_plat_region_obj((uint64_t)(uintptr_t)(A + U), &r) != 0) FAIL("obj：A 没查到 errno=%d", errno);
    if (r.obj != o || r.off != 0 || r.lo != (uint64_t)(uintptr_t)A) FAIL("obj：A obj=%#llx off=%#llx lo=%#llx，期望 obj=%#llx off=0 lo=%p", (unsigned long long)r.obj, (unsigned long long)r.off, (unsigned long long)r.lo, (unsigned long long)o, (void *)A);
    if (snap_plat_region_obj((uint64_t)(uintptr_t)B, &r) != 0) FAIL("obj：B 没查到 errno=%d", errno);
    if (r.obj != o || r.off != 4 * U) FAIL("obj：B obj=%#llx off=%#llx，期望 obj=%#llx off=%#zx", (unsigned long long)r.obj, (unsigned long long)r.off, (unsigned long long)o, 4 * U);
    if (snap_plat_region_obj((uint64_t)(uintptr_t)C, &r) != 0) FAIL("obj：匿名段没查到 errno=%d", errno);
    if (r.obj != 0) FAIL("obj：匿名段 obj=%#llx，期望 0", (unsigned long long)r.obj);
    return 0;
}

static int t_alias(void) {
    int fd = memfd_create("snap-alias", 0); snap_region r; uint64_t a;
    if (fd < 0 || ftruncate(fd, U)) FAIL("alias：memfd 失败 errno=%d", errno);
    uint8_t *p = map16(1, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), *q = anon16(1, PROT_READ | PROT_WRITE);
    if (!p || !q) FAIL("alias：mmap 失败 errno=%d", errno);
    a = (uint64_t)(uintptr_t)p; memset(p, 0x5A, U); mprotect(p, U, PROT_NONE);
    const uint8_t *v = snap_plat_alias_ro(a, U);
    if (!v) FAIL("alias：共享映射建别名失败 errno=%d", errno);
    if (v[100] != 0x5A) FAIL("alias：别名 [100]=%#x，期望 0x5a", v[100]);
    if (snap_plat_region_next(a, &r) != 0 || r.lo != a || r.prot != 0) FAIL("alias：建别名后原段 lo=%#llx prot=%u，期望 lo=%#llx prot=0", (unsigned long long)r.lo, r.prot, (unsigned long long)a);
    snap_plat_alias_free(v, U);
    if (snap_plat_region_next(a, &r) != 0 || r.lo != a || r.prot != 0) FAIL("alias：释放别名后原段 lo=%#llx prot=%u，期望 lo=%#llx prot=0", (unsigned long long)r.lo, r.prot, (unsigned long long)a);
    if (snap_plat_alias_ro((uint64_t)(uintptr_t)q, U)) FAIL("alias：私有匿名映射建出了别名，期望 NULL");
    return 0;
}

// 同一 memfd 的共享映射被 mprotect 切成相邻三段（RW / R / 无权限）：跨段别名要建得出、每段读到原字节、原段权限不变。
//   mremap 旧长 0 按段的文件偏移取长度、不看段界：跨到匿名段 / 越过映射尾（文件尾之后未映射）/ 未映射地址必须回 NULL，不能别名成文件里的别的页
static int t_alias_span(void) {
    int fd = memfd_create("snap-alias-span", 0); snap_region r;
    if (fd < 0 || ftruncate(fd, 3 * U)) FAIL("alias-span：memfd 失败 errno=%d", errno);
    uint8_t *p = map16(3, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (!p) FAIL("alias-span：mmap 失败 errno=%d", errno);
    memset(p, 0x11, U); memset(p + U, 0x22, U); memset(p + 2 * U, 0x33, U);
    mprotect(p + U, U, PROT_READ); mprotect(p + 2 * U, U, PROT_NONE);
    static const uint32_t want[3] = {3, 1, 0};
    const uint8_t *v = snap_plat_alias_ro((uint64_t)(uintptr_t)p, 3 * U);
    if (!v) FAIL("alias-span：跨三段（RW / R / 无权限）建别名失败 errno=%d", errno);
    for (int i = 0; i < 3; i++) {
        if (v[i * U] != 0x11 * (i + 1) || v[i * U + U - 1] != 0x11 * (i + 1)) FAIL("alias-span：第 %d 段别名读到 %#x / %#x，期望 %#x", i, v[i * U], v[i * U + U - 1], 0x11 * (i + 1));
        if (snap_plat_region_next((uint64_t)(uintptr_t)(p + i * U), &r) != 0 || r.lo != (uint64_t)(uintptr_t)(p + i * U) || r.prot != want[i]) FAIL("alias-span：建别名后第 %d 段 lo=%#llx prot=%u，期望 prot=%u", i, (unsigned long long)r.lo, r.prot, want[i]);
    }
    snap_plat_alias_free(v, 3 * U);
    if (snap_plat_alias_ro((uint64_t)(uintptr_t)p, 4 * U)) FAIL("alias-span：越过映射尾的 [p, p+4U) 建出了别名，期望 NULL");
    mmap(p + 2 * U, U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    errno = 0;
    if (snap_plat_alias_ro((uint64_t)(uintptr_t)p, 3 * U) || errno != EINVAL) FAIL("alias-span：跨到匿名段的 [p, p+3U) 期望 NULL / EINVAL，实 errno=%d", errno);
    munmap(p, 3 * U);
    if (snap_plat_alias_ro((uint64_t)(uintptr_t)p, U)) FAIL("alias-span：未映射地址建出了别名，期望 NULL");
    return 0;
}

static int t_probe(void) {
    uint8_t *n = anon16(1, PROT_NONE), *r = anon16(1, PROT_READ);
    if (!n || !r) FAIL("probe：mmap 失败 errno=%d", errno);
    if (snap_plat_probe_read((uint64_t)(uintptr_t)n) != 0) FAIL("probe：不可读单位回了非 0");
    if (snap_plat_probe_read((uint64_t)(uintptr_t)r) != 1) FAIL("probe：可读单位没回 1");
    return 0;
}

static int extent_run(int broken, char *marked, size_t np) {
    const uint64_t pg = SNAP_PLAT_UNIT;
    int fd = memfd_create("snap_plat_extent", 0);
    if (fd < 0) FAIL("extent-memfd：memfd_create 失败 errno=%d", errno);
    if (ftruncate(fd, (off_t)(np * pg))) FAIL("extent-memfd：ftruncate 失败 errno=%d", errno);
    uint8_t *buf = malloc(pg);
    static const int nz[] = {1, 5, 6, 20, 30, 47}, zw[] = {10, 11};
    for (size_t k = 0; k < sizeof nz / sizeof *nz; k++) { memset(buf, 0x5A + (int)k, pg); if (pwrite(fd, buf, pg, (off_t)(nz[k] * pg)) != (ssize_t)pg) FAIL("extent-memfd：pwrite 失败 errno=%d", errno); }
    memset(buf, 0, pg);   // 写零：分配了块但内容是零
    for (size_t k = 0; k < sizeof zw / sizeof *zw; k++) if (pwrite(fd, buf, pg, (off_t)(zw[k] * pg)) != (ssize_t)pg) FAIL("extent-memfd：pwrite 失败 errno=%d", errno);
    if (fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)(30 * pg), (off_t)pg)) FAIL("extent-memfd：打洞失败 errno=%d", errno);
    free(buf);
    char vec[48] = {0}; snap_file_stat st = {0};   // 全不驻留
    snap_file_mark(fd, 0, np, pg, vec, &st, NULL, broken);
    for (size_t i = 0; i < np; i++) marked[i] = !!(vec[i] & SNAP_RES_PAGED_OUT);
    close(fd);
    if (st.fallback) FAIL("extent-memfd：fallback=%d（err=%d），期望 0", st.fallback, st.err);
    return 0;
}
static int t_extent_memfd(void) {
    char got[48], want[48] = {0}, none[48];
    static const int w[] = {1, 5, 6, 10, 11, 20, 47};
    for (size_t k = 0; k < sizeof w / sizeof *w; k++) want[w[k]] = 1;
    if (extent_run(0, got, 48)) return 1;
    for (int i = 0; i < 48; i++) if (got[i] != want[i]) FAIL("extent-memfd：单位 %d 标记=%d，期望 %d", i, got[i], want[i]);
    if (extent_run(1, none, 48)) return 1;
    for (int i = 0; i < 48; i++) if (none[i]) FAIL("extent-memfd：负对照 broken=1 仍标了单位 %d", i);
    return 0;
}

static int t_extent_tail(void) {
    const off_t pg = SNAP_PLAT_UNIT; off_t len = -1;
    int fd = memfd_create("snap_plat_tail", 0);
    if (fd < 0) FAIL("extent-tail：memfd_create 失败 errno=%d", errno);
    if (ftruncate(fd, 8 * pg)) FAIL("extent-tail：ftruncate 失败 errno=%d", errno);
    uint8_t *buf = malloc((size_t)(3 * pg)); memset(buf, 0x5A, (size_t)(3 * pg));
    if (pwrite(fd, buf, (size_t)pg, 0) != pg) FAIL("extent-tail：pwrite 失败 errno=%d", errno);
    free(buf);
    // 单位 0 有数据、其后到文件尾都是空洞：从单位 2 起 SEEK_DATA 回 ENXIO，应按「到 max 都是空洞」
    int r = snap_plat_file_extent(fd, 2 * pg, 6 * pg, &len);
    if (r != 0 || len != 6 * pg) FAIL("extent-tail：尾部空洞得到 %d / len=%lld，期望 0 / %lld", r, (long long)len, (long long)(6 * pg));
    // 空洞长度封顶 max：从单位 1 起空洞 7 个单位，max 只给 2 个
    r = snap_plat_file_extent(fd, pg, 2 * pg, &len);
    if (r != 0 || len != 2 * pg) FAIL("extent-tail：空洞封顶得到 %d / len=%lld，期望 0 / %lld", r, (long long)len, (long long)(2 * pg));
    // 数据长度封顶 max：前 3 个单位都是数据，从 0 起 max 只给 1 个
    buf = malloc((size_t)(3 * pg)); memset(buf, 0x5A, (size_t)(3 * pg));
    if (pwrite(fd, buf, (size_t)(3 * pg), 0) != 3 * pg) FAIL("extent-tail：pwrite 失败 errno=%d", errno);
    free(buf);
    r = snap_plat_file_extent(fd, 0, pg, &len);
    if (r != 1 || len != pg) FAIL("extent-tail：数据封顶得到 %d / len=%lld，期望 1 / %lld", r, (long long)len, (long long)pg);
    r = snap_plat_file_extent(fd, 0, 8 * pg, &len);   // 不封顶：数据到单位 3 止
    if (r != 1 || len != 3 * pg) FAIL("extent-tail：数据段得到 %d / len=%lld，期望 1 / %lld", r, (long long)len, (long long)(3 * pg));
    close(fd);
    return 0;
}

static int t_nocache(void) {
    errno = 0;
    if (snap_plat_nocache(0, 1) != -1 || errno != ENOTSUP) FAIL("nocache：期望 -1 / ENOTSUP，得到 errno=%d", errno);
    return 0;
}

static int wfile(const char *path, const uint8_t *p, size_t n) {
    FILE *f = fopen(path, "wb"); if (!f) return -1;
    int bad = fwrite(p, 1, n, f) != n; return fclose(f) || bad ? -1 : 0;
}
static uint8_t *rfile(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc(*n ? *n : 1); if (fread(p, 1, *n, f) != *n) { free(p); p = NULL; }
    fclose(f); return p;
}
static int t_clone(void) {
    char root[] = "/tmp/snap_plat_clone.XXXXXX", a[300], d[300], p[600], q[600];
    if (!mkdtemp(root)) FAIL("clone：mkdtemp 失败 errno=%d", errno);
    snprintf(a, sizeof a, "%s/a", root); snprintf(d, sizeof d, "%s/d", root);
    snprintf(p, sizeof p, "%s/b", a); if (mkdir(a, 0755) || mkdir(p, 0755)) FAIL("clone：建 a/b 失败");
    snprintf(p, sizeof p, "%s/c", a); if (mkdir(p, 0755)) FAIL("clone：建 a/c 失败");
    size_t n = 1 << 20; uint8_t *x = malloc(n); srand(1); for (size_t i = 0; i < n; i++) x[i] = (uint8_t)rand();
    snprintf(p, sizeof p, "%s/x.bin", a); if (wfile(p, x, n)) FAIL("clone：写 x.bin 失败");
    snprintf(p, sizeof p, "%s/b/y.txt", a); if (wfile(p, (const uint8_t *)"hello", 5)) FAIL("clone：写 y.txt 失败");
    snprintf(p, sizeof p, "%s/b/y.txt", a); chmod(p, 0640);
    snprintf(p, sizeof p, "%s/b/ln", a); if (symlink("y.txt", p)) FAIL("clone：建符号链接失败");
    if (snap_plat_clone_tree(a, d)) FAIL("clone：首次复制失败 errno=%d", errno);
    snprintf(p, sizeof p, "%s/x.bin", d); size_t m; uint8_t *y = rfile(p, &m);
    if (!y || m != n || memcmp(x, y, n)) FAIL("clone：x.bin 内容不同");
    free(x); free(y);
    snprintf(p, sizeof p, "%s/b/y.txt", d); y = rfile(p, &m);
    if (!y || m != 5 || memcmp(y, "hello", 5)) FAIL("clone：y.txt 内容不同");
    free(y);
    struct stat sb; if (stat(p, &sb) || (sb.st_mode & 07777) != 0640) FAIL("clone：y.txt 权限 %o，期望 640", (unsigned)(sb.st_mode & 07777));
    snprintf(p, sizeof p, "%s/c", d); if (stat(p, &sb) || !S_ISDIR(sb.st_mode)) FAIL("clone：空目录 c 没复制");
    snprintf(p, sizeof p, "%s/b/ln", d); ssize_t k = readlink(p, q, sizeof q - 1);
    if (k != 5 || memcmp(q, "y.txt", 5)) FAIL("clone：符号链接目标不对 k=%zd", k);
    errno = 0; if (snap_plat_clone_tree(a, d) != -1 || errno != EEXIST) FAIL("clone：二次复制期望 -1 / EEXIST，得到 errno=%d", errno);
    char cmd[700]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", root); if (system(cmd)) {}
    return 0;
}

static int t_lz4(void) {
    size_t n = 1 << 20; uint8_t *src = malloc(n), *enc = malloc(n), *dec = malloc(n);
    for (size_t i = 0; i < n; i++) src[i] = (uint8_t)((i % 64) * 3 + 1);
    size_t e = snap_plat_lz4_encode(enc, n, src, n);
    if (e == 0 || e >= n) FAIL("lz4：可压数据编码得到 %zu，期望 (0, %zu)", e, n);
    if (snap_plat_lz4_decode(dec, n, enc, e) != n || memcmp(src, dec, n)) FAIL("lz4：解码结果不同");
    srand(7); for (size_t i = 0; i < n; i++) src[i] = (uint8_t)rand();
    if ((e = snap_plat_lz4_encode(enc, n, src, n)) != 0) FAIL("lz4：随机数据 cap=n 编码得到 %zu，期望 0", e);
    for (size_t i = 0; i < n; i++) src[i] = (uint8_t)((i % 64) * 3 + 1);
    e = snap_plat_lz4_encode(enc, n, src, n);
    if (snap_plat_lz4_decode(dec, n, enc, e / 2) != 0) FAIL("lz4：截半数据解码期望 0");
    free(src); free(enc); free(dec);
    return 0;
}

int main(int argc, char **argv) {
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        {"apply", t_apply}, {"apply-nothread", t_apply_nothread}, {"cond", t_cond},
        {"exe", t_exe}, {"free", t_free}, {"footprint", t_footprint},
        {"res-unit", t_res_unit}, {"res-swap", t_res_swap}, {"region", t_region}, {"obj", t_obj}, {"alias", t_alias}, {"alias-span", t_alias_span}, {"probe", t_probe},
        {"extent-memfd", t_extent_memfd}, {"extent-tail", t_extent_tail}, {"nocache", t_nocache}, {"clone", t_clone}, {"lz4", t_lz4},
    };
    if (argc < 2) FAIL("用法：%s <例>", argv[0]);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) if (!strcmp(argv[1], cases[i].name)) return cases[i].fn();
    FAIL("未知例 %s", argv[1]);
}
