// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 即时存档平台接缝（runtime/src/snap_plat.h）Linux 段主机单测：argv[1] 选例，通过回 0，失败写原因到 stderr 回 1。
#include "snap_plat.h"
#include "snapfile.h"
#include "imgpack.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/capability.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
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

// 本款程序号：Linux 段取 svc_mem.c 的 s2a_program_id；这里给强定义当替身，回一个哨兵值，断言接缝原样回它
#define PROG_SENTINEL 0x0100A0F001234000ull
uint64_t s2a_program_id(void) { return PROG_SENTINEL; }
static int t_program_id(void) {
    uint64_t v = snap_plat_program_id();
    if (v != PROG_SENTINEL) FAIL("program-id：回 %#llx，期望 %#llx", (unsigned long long)v, (unsigned long long)PROG_SENTINEL);
    return 0;
}
// 宿主余量：MemAvailable，> 0 且不超过整机内存（sysinfo）
#include <sys/sysinfo.h>
static int t_mem_avail(void) {
    struct sysinfo si; if (sysinfo(&si) != 0) FAIL("mem-avail：sysinfo 失败 errno=%d", errno);
    uint64_t total = (uint64_t)si.totalram * si.mem_unit, v = snap_plat_mem_avail();
    if (v == 0) FAIL("mem-avail：回 0");
    if (v > total) FAIL("mem-avail：回 %llu 超过整机内存 %llu", (unsigned long long)v, (unsigned long long)total);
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

// res-shmem-swap（12-20 真机惊奇：恢复局崩在全零对象上）：窗口是背板 memfd 的 MAP_SHARED 映射。共享页换出到交换区后页表项是空的，
//   pagemap「在内存」「在交换区」两位都是 0（res-swap 测的匿名私有页才报换出），原先 dump_mem 只看页表，这些单元不存、恢复后是零。
//   6 个单元：0、1 写满非零，2 从没写（空洞），3 写零（文件里有页、内容全零），4 只写第 3 个宿主页，5 空洞；全部 MADV_PAGEOUT 到页表不报，
//   再走 dump_mem 同一套挑页（snap_plat_residency + 按背板补标 snap_bseg_list / snap_bseg_mark）：0、1、3、4 要标成要存，2、5 不标（空洞不进快照）。
//   主机没有交换区 / 换不出：回 77（未测）。末尾打一行读数：换出的 64 MB 经映射读回的耗时（存档时多读回这些页的代价）
static int pm_present(const uint8_t *p, size_t n) {   // [p, p + n) 里页表报「在内存」或「在交换区」的宿主页数
    int fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC), c = 0; long hp = sysconf(_SC_PAGESIZE); if (fd < 0) return -1;
    for (size_t o = 0; o < n; o += (size_t)hp) { uint64_t e = 0; if (pread(fd, &e, 8, (off_t)((uintptr_t)(p + o) / (uintptr_t)hp * 8)) == 8 && (e >> 62)) c++; }
    close(fd); return c;
}
static int pageout_all(uint8_t *p, size_t n) {   // 换出到页表一页不报；2 秒换不出回 -1
    for (uint64_t t0 = snap_plat_now_ns(); ; usleep(10000)) {
        if (madvise(p, n, MADV_PAGEOUT) && errno == EINVAL) return -1;
        if (!pm_present(p, n)) return 0;
        if (snap_plat_now_ns() - t0 > 2000000000ull) return -1;
    }
}
static int t_res_shmem_swap(void) {
    FILE *f = fopen("/proc/swaps", "r"); char line[256]; int lines = 0;
    if (f) { while (fgets(line, sizeof line, f)) lines++; fclose(f); }
    if (lines <= 1) { fprintf(stderr, "未测：主机无交换区\n"); return 77; }
    long hp = sysconf(_SC_PAGESIZE);
    int fd = memfd_create("s2a-guest", MFD_CLOEXEC); if (fd < 0 || ftruncate(fd, (off_t)(6 * U))) FAIL("res-shmem-swap：memfd 建不出 errno=%d", errno);
    uint8_t *p = map16(6, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); if (!p) FAIL("res-shmem-swap：映射失败 errno=%d", errno);
    memset(p, 0x11, U); memset(p + U, 0x22, U); memset(p + 3 * U, 0, U); memset(p + 4 * U + 2 * (size_t)hp, 0x44, (size_t)hp);
    if (pageout_all(p, 6 * U)) { fprintf(stderr, "未测：主机换不出 memfd 共享页（MADV_PAGEOUT）\n"); return 77; }
    char vec[6]; if (snap_plat_residency((uint64_t)(uintptr_t)p, 6 * U, vec)) FAIL("res-shmem-swap：snap_plat_residency 失败 errno=%d", errno);
#ifdef SNAP_FILE_MARK_VA
    { int fds[1] = {fd}, miss = 0; snap_bseg *sg = NULL; int ns = snap_bseg_list(fds, 1, &sg, &miss); snap_file_stat st = {0};
      if (ns < 1) FAIL("res-shmem-swap：背板映射段表 %d 段，期望 ≥ 1", ns);
      if (snap_bseg_mark(sg, ns, (uint64_t)(uintptr_t)p, 6, U, vec, &st)) FAIL("res-shmem-swap：按背板补标回错 errno=%d", st.err);
      free(sg); }
#endif
    static const int want[6] = {1, 1, 0, 1, 1, 0};
    static const char *what[6] = {"写满、已换出", "写满、已换出", "空洞", "写零、已换出", "只写第 3 个宿主页、已换出", "空洞"};
    for (int i = 0; i < 6; i++) if (!!(vec[i] & (SNAP_RES_INCORE | SNAP_RES_PAGED_OUT)) != want[i])
        FAIL("res-shmem-swap：单元 %d（%s）要存=%d，期望 %d（vec=%#x；页表此刻报的宿主页 %d 个）", i, what[i], !want[i], want[i], (unsigned)(uint8_t)vec[i], pm_present(p + i * U, U));
    if (p[0] != 0x11 || p[U] != 0x22 || p[4 * U + 2 * (size_t)hp] != 0x44) FAIL("res-shmem-swap：换出的页读回内容不对");
    munmap(p, 6 * U); close(fd);
    // 读数：64 MB 写满（每 8 字节不同，压缩比接近真实数据）换出后单线程读回
    const size_t big = 64u << 20; int bf = memfd_create("s2a-guest-rate", MFD_CLOEXEC); uint8_t *b = bf >= 0 && !ftruncate(bf, (off_t)big) ? map16(big / U, PROT_READ | PROT_WRITE, MAP_SHARED, bf, 0) : NULL;
    if (b) { uint64_t x = 0x9E3779B97F4A7C15ull; for (size_t o = 0; o < big; o += 8) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; memcpy(b + o, &x, 8); }
        if (!pageout_all(b, big)) { uint64_t t0 = snap_plat_now_ns(); volatile uint8_t sink = 0; for (size_t o = 0; o < big; o += (size_t)hp) sink ^= b[o]; (void)sink;
            double ms = (snap_plat_now_ns() - t0) / 1e6; printf("res-shmem-swap 读数：换出的 64 MB memfd 共享页单线程读回 %.0f ms（%.0f MB/s）\n", ms, 64.0 / (ms / 1000.0)); }
        munmap(b, big); }
    if (bf >= 0) close(bf);
    return 0;
}

// bseg-subunit：背板段不按 16 KB 单元对齐（宿主 4 KB 页；别名区 / MapMemory 别名按 4 KB 映射）。占位 5 个单元 ---p 匿名，其中：
//   段 A [1U+4K, 1U+8K) 文件偏移 20U：空洞；段 B [1U+12K, 3U) 文件偏移 30U：文件 30U（= 1U+12K，单元 1）、30U+12K（= 2U+8K，单元 2 的第 3 个宿主页）有数据；
//   段 C [3U+8K, 4U) 文件偏移 40U：空洞，文件 40U+8K（段尾之外、不在任何映射里）有数据；单元 0、4 及其余缝隙是 ---p 匿名。
//   期望只标 1、2（单元 1 跨 A、B 两段）：3 不能因段 C 之外的文件数据被标、相邻匿名单元 4 不能被标；补标只问文件不读页，背板已分配块数前后不变
static int t_bseg_subunit(void) {
#ifdef SNAP_FILE_MARK_VA
    const size_t K = 4096; if (getpagesize() != 4096) { fprintf(stderr, "未测：宿主页不是 4 KB\n"); return 77; }
    int fd = memfd_create("bseg-sub", MFD_CLOEXEC); if (fd < 0 || ftruncate(fd, (off_t)(48 * U))) FAIL("bseg-subunit：memfd 建不出 errno=%d", errno);
    static uint8_t pg_[4096]; memset(pg_, 0x5A, K);
    if (pwrite(fd, pg_, K, (off_t)(30 * U)) != (ssize_t)K || pwrite(fd, pg_, K, (off_t)(30 * U + 3 * K)) != (ssize_t)K || pwrite(fd, pg_, K, (off_t)(40 * U + 2 * K)) != (ssize_t)K)
        FAIL("bseg-subunit：写背板失败 errno=%d", errno);
    uint8_t *p = anon16(5, PROT_NONE); if (!p) FAIL("bseg-subunit：占位失败 errno=%d", errno);
    if (mmap(p + U + K, K, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, (off_t)(20 * U)) != p + U + K
        || mmap(p + U + 3 * K, 2 * U - 3 * K, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, (off_t)(30 * U)) != p + U + 3 * K
        || mmap(p + 3 * U + 2 * K, U - 2 * K, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, (off_t)(40 * U)) != p + 3 * U + 2 * K) FAIL("bseg-subunit：映射失败 errno=%d", errno);
    struct stat s0, s1; fstat(fd, &s0);
    int fds[1] = {fd}, miss = 0; snap_bseg *sg = NULL; int ns = snap_bseg_list(fds, 1, &sg, &miss); snap_file_stat st = {0}; char vec[5] = {0};
    if (ns != 3) FAIL("bseg-subunit：背板映射段表 %d 段，期望 3", ns);
    if (snap_bseg_mark(sg, ns, (uint64_t)(uintptr_t)p, 5, U, vec, &st)) FAIL("bseg-subunit：按背板补标回错 errno=%d", st.err);
    free(sg); fstat(fd, &s1);
    static const int want[5] = {0, 1, 1, 0, 0};
    static const char *what[5] = {"---p 匿名", "跨段 A（空洞）、B（有数据）", "段 B 中间有数据", "段 C 空洞、段尾之外的文件有数据", "相邻 ---p 匿名"};
    for (int i = 0; i < 5; i++) if (!!(vec[i] & SNAP_RES_PAGED_OUT) != want[i]) FAIL("bseg-subunit：单元 %d（%s）补标=%d，期望 %d", i, what[i], !want[i], want[i]);
    if (st.nfile != 2) FAIL("bseg-subunit：补标计数 %llu，期望 2", (unsigned long long)st.nfile);
    if (s1.st_blocks != s0.st_blocks) FAIL("bseg-subunit：补标让背板分配了块（%lld → %lld）", (long long)s0.st_blocks, (long long)s1.st_blocks);
    munmap(p, 5 * U); close(fd);
#endif
    return 0;
}
// bseg-oom：段表扩容（realloc）失败回 -1、*out 置空（不回半张表，dump_mem 按 -1 打红）。链接时 --wrap=realloc，开关开着时回 NULL
static int g_realloc_fail;
void *__real_realloc(void *q, size_t n);
void *__wrap_realloc(void *q, size_t n) { if (g_realloc_fail) { errno = ENOMEM; return NULL; } return __real_realloc(q, n); }
static int t_bseg_oom(void) {
#ifdef SNAP_FILE_MARK_VA
    int fd = memfd_create("bseg-oom", MFD_CLOEXEC); if (fd < 0 || ftruncate(fd, (off_t)U)) FAIL("bseg-oom：memfd 建不出 errno=%d", errno);
    uint8_t *p = map16(1, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); if (!p) FAIL("bseg-oom：映射失败 errno=%d", errno);
    int fds[1] = {fd}, miss = 0; snap_bseg *sg = (snap_bseg *)1;
    g_realloc_fail = 1; int ns = snap_bseg_list(fds, 1, &sg, &miss); g_realloc_fail = 0;
    if (ns != -1 || sg) FAIL("bseg-oom：段表扩容失败时回 %d、表 %s，期望 -1、空（回半张表会让后面的段悄悄漏标）", ns, sg ? "非空" : "空");
    munmap(p, U); close(fd);
#endif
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
    // 有数据的私有段（安卓窗口里的 TLR / TLS 块 / 栈：12-18 小米真机窗口起点 rw-p 16 KB 建不出别名、整次存档放弃）：
    //   可读写（rw-p）与只读（r--p，游戏 SetMemoryPermission 收成只读的栈页）都要建得出，逐字节等于原页，别名只读，原段权限不变
    for (int k = 0; k < 2; k++) {
        const int sp = k ? PROT_READ : PROT_READ | PROT_WRITE; const char *nm = k ? "r--p" : "rw-p";
        uint8_t *s = k ? anon16(1, PROT_READ | PROT_WRITE) : q; if (!s) FAIL("alias：mmap 失败 errno=%d", errno);
        for (size_t i = 0; i < U; i++) s[i] = (uint8_t)(i * 7 + 3 + k);
        if (k) mprotect(s, U, sp);
        uint64_t sa = (uint64_t)(uintptr_t)s;
        const uint8_t *w = snap_plat_alias_ro(sa, U);
        if (!w) FAIL("alias：私有 %s 段建别名失败 步骤「%s」errno %d，期望建得出", nm, snap_plat_alias_step(snap_alias_why.step), snap_alias_why.err);
        if (memcmp(w, s, U)) FAIL("alias：私有 %s 段别名与原页不等", nm);
        if (snap_plat_region_next((uint64_t)(uintptr_t)w, &r) != 0 || r.lo != (uint64_t)(uintptr_t)w || r.prot != 1) FAIL("alias：私有 %s 段的别名 prot=%u，期望 1（只读）", nm, r.prot);
        if (snap_plat_region_next(sa, &r) != 0 || r.lo != sa || r.prot != (uint32_t)(k ? 1 : 3)) FAIL("alias：私有 %s 段建别名后原段 prot=%u，期望 %d", nm, r.prot, k ? 1 : 3);
        snap_plat_alias_free(w, U);
        if (snap_plat_region_next(sa, &r) != 0 || r.lo != sa || r.prot != (uint32_t)(k ? 1 : 3)) FAIL("alias：私有 %s 段释放别名后原段 prot=%u", nm, r.prot);
    }
    // 失败原因（dump_mem 打红定因用）：占位 mmap 失败（请求大到地址空间放不下 → ENOMEM）时步骤 = 占位、errno 原样、请求区间原样、段行为空
    { const uint64_t big = 1ull << 62; errno = 0;
      if (snap_plat_alias_ro(a, big)) FAIL("alias：请求 2^62 字节建出了别名，期望 NULL");
      if (snap_alias_why.step != SNAP_ALIAS_RESERVE || snap_alias_why.err != ENOMEM || errno != ENOMEM || snap_alias_why.addr != a || snap_alias_why.n != big || snap_alias_why.line[0])
          FAIL("alias：失败原因 期望 步骤「%s」errno %d 区间 %#llx+%#llx 段行空 → 实 步骤「%s」errno %d / %d 区间 %#llx+%#llx 段行「%s」",
               snap_plat_alias_step(SNAP_ALIAS_RESERVE), ENOMEM, (unsigned long long)a, (unsigned long long)big,
               snap_plat_alias_step(snap_alias_why.step), snap_alias_why.err, errno, (unsigned long long)snap_alias_why.addr, (unsigned long long)snap_alias_why.n, snap_alias_why.line); }
    return 0;
}

// 同一 memfd 的共享映射被 mprotect 切成相邻三段（RW / R / 无权限）：跨段别名要建得出、每段读到原字节、原段权限不变。
//   mremap 旧长 0 按段的文件偏移取长度、不看段界：跨到私有匿名段要按拷贝读到匿名段自己的字节、未映射的空隙读成零，不能别名成文件里的别的页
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
    // 第三段换成有数据的私有匿名：跨进去的部分按拷贝取，读到的必须是匿名段自己的 0x44，不能是 memfd 第三页的旧字节 0x33
    mmap(p + 2 * U, U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0); memset(p + 2 * U, 0x44, U);
    v = snap_plat_alias_ro((uint64_t)(uintptr_t)p, 3 * U);
    if (!v) FAIL("alias-span：跨到私有匿名段的 [p, p+3U) 建别名失败 步骤「%s」errno %d", snap_plat_alias_step(snap_alias_why.step), snap_alias_why.err);
    for (int i = 0; i < 3; i++) { const uint8_t e = i == 2 ? 0x44 : (uint8_t)(0x11 * (i + 1));
        for (size_t j = 0; j < U; j++) if (v[i * U + j] != e) FAIL("alias-span：跨到私有段 第 %d 段 +%zu = %#x，期望 %#x", i, j, v[i * U + j], e); }
    snap_plat_alias_free(v, 3 * U);
    munmap(p, 3 * U);
    // 混合块「共享 | 私有 | 占位」（安卓窗口：memfd 堆 / 别名区、私有的 TLR / 栈、PROT_NONE 保留占位）：一次建别名，三段依次读到 0x11 / 0x55 / 0，
    //   整块只读，原段权限依次 RW / RW / 无不变
    { int mf = memfd_create("snap-alias-mix", 0); uint8_t *m = anon16(3, PROT_NONE);
      if (mf < 0 || ftruncate(mf, U) || !m || mmap(m, U, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, mf, 0) == MAP_FAILED
          || mmap(m + U, U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) FAIL("alias-span：混合块造映射失败 errno=%d", errno);
      memset(m, 0x11, U); memset(m + U, 0x55, U);
      const uint8_t *w = snap_plat_alias_ro((uint64_t)(uintptr_t)m, 3 * U);
      if (!w) FAIL("alias-span：混合块（共享 | 私有 | 占位）建别名失败 步骤「%s」errno %d", snap_plat_alias_step(snap_alias_why.step), snap_alias_why.err);
      static const uint8_t ev[3] = {0x11, 0x55, 0}; static const uint32_t mp[3] = {3, 3, 0};
      for (int i = 0; i < 3; i++) {
          for (size_t j = 0; j < U; j++) if (w[i * U + j] != ev[i]) FAIL("alias-span：混合块第 %d 段 +%zu = %#x，期望 %#x", i, j, w[i * U + j], ev[i]);
          if (snap_plat_region_next((uint64_t)(uintptr_t)(w + i * U), &r) != 0 || r.prot != 1) FAIL("alias-span：混合块别名第 %d 段 prot=%u，期望 1（只读）", i, r.prot);
          if (snap_plat_region_next((uint64_t)(uintptr_t)(m + i * U), &r) != 0 || r.lo != (uint64_t)(uintptr_t)(m + i * U) || r.prot != mp[i]) FAIL("alias-span：混合块原第 %d 段 prot=%u，期望 %u", i, r.prot, mp[i]);
      }
      snap_plat_alias_free(w, 3 * U); munmap(m, 3 * U); close(mf); }
    // 未映射的空隙留在占位里读成零（窗口里没分配的地方没有内容），不再回 NULL
    v = snap_plat_alias_ro((uint64_t)(uintptr_t)p, U);
    if (!v) FAIL("alias-span：未映射的空隙期望建出全零别名，实 NULL errno=%d", errno);
    for (size_t i = 0; i < U; i += 4096) if (v[i] || v[i + 4095]) FAIL("alias-span：空隙别名 +%#zx 非零", i);
    snap_plat_alias_free(v, U);
    return 0;
}

// 16 KB 单位跨两个 maps 段（宿主页 4 KB，Switch 段界按 4 KB 对齐）：第 1 个 4 KB 页只读后 maps 在 4 KB 处切段，
//   从第 2 页查到的区间要向下取整到 16 KB 起点、向上取整到 16 KB 倍数
static int t_region_16k(void) {
    if (getpagesize() != 4096) { fprintf(stderr, "未测：宿主页不是 4 KB\n"); return 77; }
    int fd = memfd_create("snap-r16", 0); snap_region r;
    if (fd < 0 || ftruncate(fd, 2 * U)) FAIL("region-16k：memfd 失败 errno=%d", errno);
    uint8_t *p = map16(2, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); uint64_t b = (uint64_t)(uintptr_t)p;
    if (!p) FAIL("region-16k：mmap 失败 errno=%d", errno);
    if (mprotect(p, 0x1000, PROT_READ)) FAIL("region-16k：mprotect 失败 errno=%d", errno);
    if (snap_plat_region_next(b + 0x1000, &r) != 0) FAIL("region-16k：没查到 errno=%d", errno);
    if (r.lo != b || (r.hi & (U - 1)) || r.hi < b + U) FAIL("region-16k：[%#llx, %#llx)，期望 lo=%#llx、hi 是 16 KB 倍数且 ≥ %#llx", (unsigned long long)r.lo, (unsigned long long)r.hi, (unsigned long long)b, (unsigned long long)(b + U));
    if (r.prot != 3) FAIL("region-16k：prot=%u，期望取包含 addr 那一段的 3（RW）", r.prot);
    if (snap_plat_region_next(b, &r) != 0 || r.lo != b || r.prot != 1) FAIL("region-16k：只读页 lo=%#llx prot=%u，期望 lo=%#llx prot=1", (unsigned long long)r.lo, r.prot, (unsigned long long)b);
    return 0;
}

// 按 dump_mem 的走法（a = r.hi 逐段推进）遍历一块 memfd 共享映射，逐 4 KB 页给定权限：
//   ① 每个非代码页都落在某个非代码区里（混合单元算数据，不能因代码段取整丢数据）；② 每个 16 KB 单元至多出现在一个区里（不重复）；
//   ③ 区的 lo / hi 都按 16 KB 对齐、a 严格推进（不空转）；④ 代码区只含整个单元都是代码的单元
#define X PROT_EXEC
static int cover_check(const char *tag, size_t units, const int *pp) {
    int fd = memfd_create("snap-cover", 0); size_t np = units * U / 4096; snap_region r;
    if (fd < 0 || ftruncate(fd, (off_t)(units * U))) FAIL("%s：memfd 失败 errno=%d", tag, errno);
    uint8_t *p = map16(units, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); uint64_t b = (uint64_t)(uintptr_t)p, e = b + units * U;
    if (!p) FAIL("%s：mmap 失败 errno=%d", tag, errno);
    for (size_t i = 0; i < np; i++) if (mprotect(p + i * 4096, 4096, pp[i])) FAIL("%s：mprotect 页 %zu 失败 errno=%d", tag, i, errno);
    int cnt[64] = {0}, codeu[64] = {0}; int it = 0;
    for (uint64_t a = b; a < e; ) {
        if (++it > 32) FAIL("%s：走了 32 步还没走完（a=%#llx 不推进？）", tag, (unsigned long long)a);
        if (snap_plat_region_next(a, &r) != 0 || r.lo >= e) break;
        if ((r.lo | r.hi) & (U - 1) || r.hi <= a || r.lo < b || r.hi > e) FAIL("%s：区 [%#llx, %#llx) 越界 / 没按 16 KB 对齐 / 不推进（a=%#llx，映射 [%#llx, %#llx)）", tag, (unsigned long long)r.lo, (unsigned long long)r.hi, (unsigned long long)a, (unsigned long long)b, (unsigned long long)e);
        int code = s2a_prot_is_code((int)r.prot, (int)r.maxprot);
        for (uint64_t u = r.lo; u < r.hi; u += U) { cnt[(u - b) / U]++; codeu[(u - b) / U] = code; }
        a = r.hi;
    }
    for (size_t u = 0; u < units; u++) {
        if (cnt[u] > 1) FAIL("%s：单元 %zu 出现在 %d 个区里，期望至多 1 个", tag, u, cnt[u]);
        int allcode = 1;
        for (size_t i = u * 4; i < u * 4 + 4; i++) { int c = (pp[i] & X) && !(pp[i] & PROT_WRITE); allcode &= c; if (!c && !(cnt[u] && !codeu[u])) FAIL("%s：非代码页 %zu（权限 %d）没落进任何非代码区（单元 %zu 被丢 / 被当代码）", tag, i, pp[i], u); }
        if (cnt[u] && codeu[u] && !allcode) FAIL("%s：单元 %zu 含非代码页却在代码区里", tag, u);
    }
    munmap(p, units * U); close(fd);
    return 0;
}
#define R_ PROT_READ
#define RW (PROT_READ | PROT_WRITE)
#define RX (PROT_READ | PROT_EXEC)
// 代码段后面紧跟数据段、数据段起点在同一个 16 KB 单元里：[0, 0x5000) R-X、[0x5000, 0x8000) RW、[0x8000, 0x10000) r--。
//   代码区向内取整只含单元 0；单元 1（0x4000–0x8000，含 1 页代码 + 3 页数据）算数据，不能被代码区吞掉
static int t_region_16k_code(void) {
    if (getpagesize() != 4096) { fprintf(stderr, "未测：宿主页不是 4 KB\n"); return 77; }
    int pp[16]; for (int i = 0; i < 16; i++) pp[i] = i < 5 ? RX : i < 8 ? RW : R_;
    return cover_check("region-16k-code", 4, pp);
}
// 相邻两个非代码段在单元内按 4 KB 切开（[0, 0x1000) RW、[0x1000, 0x8000) r--）：单元 0 只能出现在一个区里
static int t_region_16k_nodup(void) {
    if (getpagesize() != 4096) { fprintf(stderr, "未测：宿主页不是 4 KB\n"); return 77; }
    int pp[8]; for (int i = 0; i < 8; i++) pp[i] = i < 1 ? RW : R_;
    return cover_check("region-16k-nodup", 2, pp);
}
// 4 KB 的代码段整个落在一个单元里、前后是数据（RW / R-X / r--）：向内取整后不足一个单元，不产生空区、a 照常推进，这个单元按数据算
static int t_region_16k_tinycode(void) {
    if (getpagesize() != 4096) { fprintf(stderr, "未测：宿主页不是 4 KB\n"); return 77; }
    int pp[12]; for (int i = 0; i < 12; i++) pp[i] = i == 1 ? RX : i < 8 ? RW : R_;
    int rc = cover_check("region-16k-tinycode", 3, pp);
    if (rc) return rc;
    int q[8]; for (int i = 0; i < 8; i++) q[i] = i == 0 ? RX : R_;   // 代码页在单元开头、后面是数据
    return cover_check("region-16k-tinycode", 2, q);
}

// 32 KB 占位（PROT_NONE 私有匿名）里前 16 KB 换成 memfd 共享映射：别名前半是 0xAB、后半（保留占位）是零；
//   后半换成有数据的私有匿名（可读写 / 只读）则按拷贝读到原字节，不能悄悄存成零
static uint8_t *reserve_with_shared_head(int *fdout) {
    int fd = memfd_create("snap-reserve", 0);
    if (fd < 0 || ftruncate(fd, U)) return NULL;
    uint8_t *p = anon16(2, PROT_NONE);
    if (!p || mmap(p, U, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED) return NULL;
    memset(p, 0xAB, U); *fdout = fd;
    return p;
}
static int t_alias_reserve_zero(void) {
    int fd; uint8_t *p = reserve_with_shared_head(&fd);
    if (!p) FAIL("alias-reserve-zero：造映射失败 errno=%d", errno);
    const uint8_t *v = snap_plat_alias_ro((uint64_t)(uintptr_t)p, 2 * U);
    if (!v) FAIL("alias-reserve-zero：共享段 + 保留占位建别名失败 errno=%d", errno);
    for (size_t i = 0; i < U; i++) if (v[i] != 0xAB) FAIL("alias-reserve-zero：前 16 KB +%zu = %#x，期望 0xab", i, v[i]);
    for (size_t i = U; i < 2 * U; i++) if (v[i]) FAIL("alias-reserve-zero：后 16 KB +%zu = %#x，期望 0", i, v[i]);
    snap_plat_alias_free(v, 2 * U);
    return 0;
}
static int t_alias_private_data(void) {
    int fd; uint8_t *p = reserve_with_shared_head(&fd);
    if (!p) FAIL("alias-private-data：造映射失败 errno=%d", errno);
    if (mmap(p + U, U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) FAIL("alias-private-data：mmap 失败 errno=%d", errno);
    memset(p + U, 0xCD, U);
    // 有数据的私有段不能当保留占位读成零：按拷贝取，后半读到 0xcd；只读（r--p）同样
    for (int k = 0; k < 2; k++) {
        if (k) mprotect(p + U, U, PROT_READ);
        const uint8_t *v = snap_plat_alias_ro((uint64_t)(uintptr_t)p, 2 * U);
        if (!v) FAIL("alias-private-data：%s 私有段建别名失败 errno=%d", k ? "只读" : "可读写", errno);
        for (size_t i = 0; i < 2 * U; i++) if (v[i] != (i < U ? 0xAB : 0xCD)) FAIL("alias-private-data：%s 私有段 +%zu = %#x，期望 %#x", k ? "只读" : "可读写", i, v[i], i < U ? 0xAB : 0xCD);
        snap_plat_alias_free(v, 2 * U);
    }
    return 0;
}
// 被 mlock 的共享段（12-19 小米真机 D2，惊奇：游戏音频内存池由 GuestMemory.AudioPoolResident 锁进物理内存，VM_LOCKED 把同一 memfd 切成单独一段）：
//   mremap 旧长 0 从 VM_LOCKED 段复制时内核按 RLIMIT_MEMLOCK 记账（mlock_future_ok），已锁 + 新长度超上限回 EAGAIN，别名建不出、整次存档放弃。
//   造同样的形状：memfd 共享 8 页、锁第 5–6 页、上限 lim 页；别名 [0, 6 页)，块尾落进锁住段 1 页（已锁 2 + 新 1 = 3 页）。
//   先核前提（直接 mremap 那一页：上限 2 页回 EAGAIN、上限 4 页成功），证明用例真由 memlock 触发；再要求别名建得出、逐字节相等、只读，原段仍锁着
//   门禁以 root 跑时有 CAP_IPC_LOCK、不受上限，先从本进程的有效 / 允许集里去掉它
static int smaps_locked(uint64_t a) {   // a 所在段的 VmFlags 含 lo 回 1，不含回 0，找不到回 -1
    FILE *f = fopen("/proc/self/smaps", "re"); if (!f) return -1;
    char ln[512]; int in = 0, r = -1; unsigned long long l, h;
    while (fgets(ln, sizeof ln, f)) {
        if (sscanf(ln, "%llx-%llx ", &l, &h) == 2) { in = a >= l && a < h; continue; }
        if (in && !strncmp(ln, "VmFlags:", 8)) { r = strstr(ln, " lo") != NULL; break; }
    }
    fclose(f); return r;
}
static int alias_locked(const char *tag, size_t lim) {
    const size_t P = (size_t)sysconf(_SC_PAGESIZE);
    struct __user_cap_header_struct ch = { _LINUX_CAPABILITY_VERSION_3, 0 }; struct __user_cap_data_struct cd[2];
    if (syscall(SYS_capget, &ch, cd)) FAIL("%s：capget 失败 errno=%d", tag, errno);
    cd[0].effective &= ~(1u << CAP_IPC_LOCK); cd[0].permitted &= ~(1u << CAP_IPC_LOCK);
    if (syscall(SYS_capset, &ch, cd)) FAIL("%s：capset 去 CAP_IPC_LOCK 失败 errno=%d", tag, errno);
    struct rlimit rl = { lim * P, lim * P };
    if (setrlimit(RLIMIT_MEMLOCK, &rl)) FAIL("%s：setrlimit %zu 页失败 errno=%d", tag, lim, errno);
    int fd = memfd_create("s2a-guest", 0);
    if (fd < 0 || ftruncate(fd, (off_t)(8 * P))) FAIL("%s：memfd 失败 errno=%d", tag, errno);
    uint8_t *m = mmap(NULL, 8 * P, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), *t = mmap(NULL, P, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED || t == MAP_FAILED) FAIL("%s：mmap 失败 errno=%d", tag, errno);
    for (size_t i = 0; i < 8 * P; i++) m[i] = (uint8_t)(i * 13 + i / P);
    if (mlock(m + 5 * P, 2 * P)) FAIL("%s：mlock 2 页失败 errno=%d（上限 %zu 页）", tag, errno, lim);
    void *r = mremap(m + 5 * P, 0, P, MREMAP_MAYMOVE | MREMAP_FIXED, t); const int re = errno;
    if (lim < 3 ? r != MAP_FAILED || re != EAGAIN : r == MAP_FAILED)
        FAIL("%s：前提不成立：上限 %zu 页、已锁 2 页时直接 mremap 锁住段 1 页 期望 %s → 实 %s errno %d", tag, lim, lim < 3 ? "EAGAIN" : "成功", r == MAP_FAILED ? "失败" : "成功", r == MAP_FAILED ? re : 0);
    munmap(t, P);
    const uint64_t a = (uint64_t)(uintptr_t)m; snap_region sr;
    const uint8_t *v = snap_plat_alias_ro(a, 6 * P);
    if (!v) FAIL("%s：锁住段建别名失败 步骤「%s」errno %d 段「%s」（上限 %zu 页），期望建得出", tag, snap_plat_alias_step(snap_alias_why.step), snap_alias_why.err, snap_alias_why.line, lim);
    if (memcmp(v, m, 6 * P)) FAIL("%s：别名与原页不等（上限 %zu 页）", tag, lim);
    if (snap_plat_region_next((uint64_t)(uintptr_t)v, &sr) != 0 || sr.prot != 1) FAIL("%s：别名 prot=%u，期望 1（只读）", tag, sr.prot);
    { const int lk = smaps_locked(a + 5 * P); if (lk != 1) FAIL("%s：建别名后原锁住段 VmFlags 没有 lo（%d），期望仍锁着", tag, lk); }
    if (snap_plat_region_next(a + 5 * P, &sr) != 0 || sr.prot != 3) FAIL("%s：建别名后原锁住段 prot=%u，期望 3", tag, sr.prot);
    snap_plat_alias_free(v, 6 * P);
    return 0;
}
static int t_alias_locked(void) { return alias_locked("alias-locked", 2); }
static int t_alias_locked_roomy(void) { return alias_locked("alias-locked-roomy", 4); }   // 负对照 ①：上限放宽到 4 页，不靠回退也建得出（修前即绿）
// ---- 旧内核的 mremap 顺序（链接时 -Wl,--wrap=mremap，run_snap_plat.py）----
// v6.16 及以前，带 MREMAP_FIXED 的 mremap 先 do_munmap 目标、再查 mlock_future_ok 等（v6.17 起先查后解）：失败返回时目标已是空洞。
//   12-19 小米真机 D2（惊奇，5ed94ecac）：锁页段回 EAGAIN 时占位已被解掉，拷贝回退的 mprotect 在空洞上回 ENOMEM（errno 12），整次存档放弃。
//   主机内核是新顺序，这里按开关模拟：g_mr_old = 1 时带 FIXED 的 mremap 失败就先解掉目标再回原 errno；
//   g_mr_move = 1 / 2：第 g_mr_nth 次「旧长 = 新长、带 FIXED」（挪进占位）先解目标再回 ENOMEM，2 另模拟别的线程随即在空洞里 mmap 了自己的页；
//   g_mr_d0 记第一次挪进的目标（占位起点）。其余透传
static int g_mr_old, g_mr_move, g_mr_nth = 1, g_mr_moves;
static void *g_mr_t, *g_mr_d, *g_mr_d0; static size_t g_mr_n;
void *__real_mremap(void *old, size_t os, size_t ns, int fl, ...);
void *__wrap_mremap(void *old, size_t os, size_t ns, int fl, ...) {
    void *d = NULL;
    if (fl & MREMAP_FIXED) { va_list ap; va_start(ap, fl); d = va_arg(ap, void *); va_end(ap); }
    if (g_mr_move && (fl & MREMAP_FIXED) && os && os == ns && !g_mr_moves++) g_mr_d0 = d;
    if (g_mr_move && (fl & MREMAP_FIXED) && os && os == ns && g_mr_moves == g_mr_nth) {
        g_mr_t = old; g_mr_d = d; g_mr_n = ns; munmap(d, ns);
        if (g_mr_move == 2) {   // 共享匿名：不与相邻段合并，VMA 数可数
            void *f = mmap(d, ns, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (f == d) memset(f, 0x77, ns); }
        errno = ENOMEM; return MAP_FAILED;
    }
    void *r = (fl & MREMAP_FIXED) ? __real_mremap(old, os, ns, fl, d) : __real_mremap(old, os, ns, fl);
    if (r == MAP_FAILED && g_mr_old && (fl & MREMAP_FIXED)) { int e = errno; munmap(d, ns); errno = e; }
    return r;
}
static int is_mapped(const void *p) { return msync((void *)((uintptr_t)p & ~(uintptr_t)(sysconf(_SC_PAGESIZE) - 1)), 1, MS_ASYNC) == 0; }
static long maps_lines(void) { long n = 0, mx; snap_plat_vma_count(&n, &mx); return n; }
// 旧内核顺序 + 锁页超额：锁页段在别处建副本回 EAGAIN、不碰占位，拷贝回退照常；5ed94ecac（单次带 FIXED）红在 errno 12
static int t_alias_locked_oldkernel(void) { g_mr_old = 1; return alias_locked("alias-locked-oldkernel", 2); }
static int t_alias_locked_oldkernel_roomy(void) { g_mr_old = 1; return alias_locked("alias-locked-oldkernel-roomy", 4); }   // 负对照 ①：上限 4 页，不走回退，修前即绿
// 挪进占位那一步失败（旧内核：目标已先被解掉）：回 NULL、步骤「挪进占位」、errno 原样；别处建的副本解掉；
//   空洞补回占位后随整块一起解（take = 0：之后 d 处没有映射、VMA 数不变）；
//   空洞已被别的线程占走（take = 1）：那段映射原样留着、内容不动，别的 VMA 数不变（多出来的只有它自己）。
//   mid = 1：源切成三段（中段只读），第 2 段挪进失败、被占走：头段（已挪进的别名）和尾段（还没轮到的占位）都要解掉，只留中段
static int alias_move_fail(const char *tag, int take, int mid) {
    const size_t P = (size_t)sysconf(_SC_PAGESIZE), np = mid ? 3 : 4;
    int fd = memfd_create("s2a-guest", 0);
    if (fd < 0 || ftruncate(fd, (off_t)(np * P))) FAIL("%s：memfd 失败 errno=%d", tag, errno);
    uint8_t *m = mmap(NULL, np * P, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) FAIL("%s：mmap 失败 errno=%d", tag, errno);
    memset(m, 0x3C, np * P);
    if (mid && mprotect(m + P, P, PROT_READ)) FAIL("%s：mprotect 失败 errno=%d", tag, errno);
    const long v0 = maps_lines();
    g_mr_move = take ? 2 : 1; g_mr_nth = mid ? 2 : 1;
    const uint8_t *v = snap_plat_alias_ro((uint64_t)(uintptr_t)m, np * P); const int er = errno;
    g_mr_move = 0;
    if (v) FAIL("%s：挪进占位失败时建出了别名，期望 NULL", tag);
    if (!g_mr_d) FAIL("%s：没走到挪进占位那一步", tag);
    if (snap_alias_why.step != SNAP_ALIAS_MOVE || snap_alias_why.err != ENOMEM || er != ENOMEM)
        FAIL("%s：失败原因 期望 步骤「%s」errno %d → 实 步骤「%s」errno %d / %d", tag, snap_plat_alias_step(SNAP_ALIAS_MOVE), ENOMEM, snap_plat_alias_step(snap_alias_why.step), snap_alias_why.err, er);
    if (is_mapped(g_mr_t)) FAIL("%s：别处建的副本 %p 没解掉（泄漏）", tag, g_mr_t);
    if (take) {
        if (!is_mapped(g_mr_d)) FAIL("%s：别的线程占走空洞的映射 %p 被解掉了", tag, g_mr_d);
        for (size_t i = 0; i < g_mr_n; i++) if (((volatile uint8_t *)g_mr_d)[i] != 0x77) FAIL("%s：别的线程的映射 +%zu 被改了", tag, i);
        if (mid && is_mapped(g_mr_d0)) FAIL("%s：头段 %p（已挪进的别名）没解掉", tag, g_mr_d0);
        if (mid && is_mapped((uint8_t *)g_mr_d + g_mr_n)) FAIL("%s：尾段 %p（还没轮到的占位）没解掉", tag, (void *)((uint8_t *)g_mr_d + g_mr_n));
        if (maps_lines() != v0 + 1) FAIL("%s：VMA 数 %ld，期望 %ld（只多别的线程那一段）", tag, maps_lines(), v0 + 1);
        munmap(g_mr_d, g_mr_n);
    } else {
        if (is_mapped(g_mr_d)) FAIL("%s：占位 %p 没随整块解掉", tag, g_mr_d);
        if (maps_lines() != v0) FAIL("%s：VMA 数 %ld，期望 %ld（不留占位、不留副本）", tag, maps_lines(), v0);
    }
    return 0;
}
static int t_alias_move_fail(void) { return alias_move_fail("alias-move-fail", 0, 0); }
static int t_alias_move_fail_taken(void) { return alias_move_fail("alias-move-fail-taken", 1, 0); }
static int t_alias_move_fail_mid(void) { return alias_move_fail("alias-move-fail-mid", 1, 1); }

// ---- 远端段（snap_far_none.c）与目录交换（snapdel.c）----
int s2a_snap_busy(void) { return 0; }   // snapdel.c 的弱引用在 gcc 编译单元里按强引用处理，单测补一个
int s2a_snap_far_save(FILE *f); int s2a_snap_far_load(FILE *f); int s2a_far_shadow_in_window(uint64_t *lo, uint64_t *hi);
int s2a_snap_swap_in(const char *neu, const char *final);
// far.c 在没开远端（g_dir == NULL）时写出的字节，按 snapfmt.h 的编码手写：
//   段头 'S' u32 段名长=3 "far" u32 版本=1；记录 'R' u32 字段数=2，字段 {u16 号=1, u32 长=8, 8 字节 0}、{u16 号=2, u32 长=8, 8 字节 0}；段尾 'E'
static const uint8_t FAR_NONE_BYTES[] = {
    'S', 3, 0, 0, 0, 'f', 'a', 'r', 1, 0, 0, 0,
    'R', 2, 0, 0, 0,
    1, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    2, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    'E',
};
static int t_far_none_roundtrip(void) {
    FILE *f = tmpfile(); uint8_t got[128];
    if (!f) FAIL("far-none-roundtrip：tmpfile 失败 errno=%d", errno);
    uint64_t lo = 1, hi = 1;
    if (s2a_far_shadow_in_window(&lo, &hi) != 0) FAIL("far-none-roundtrip：s2a_far_shadow_in_window 期望 0");
    if (s2a_snap_far_save(f) != 0) FAIL("far-none-roundtrip：save 失败");
    long n = ftell(f);
    if (n != (long)sizeof FAR_NONE_BYTES) FAIL("far-none-roundtrip：写出 %ld 字节，期望 %zu", n, sizeof FAR_NONE_BYTES);
    rewind(f);
    if (fread(got, 1, (size_t)n, f) != (size_t)n || memcmp(got, FAR_NONE_BYTES, sizeof FAR_NONE_BYTES)) FAIL("far-none-roundtrip：写出的字节与 far.c 无远端时的不同");
    rewind(f);
    if (s2a_snap_far_load(f) != 0) FAIL("far-none-roundtrip：load 期望 0");
    fclose(f);
    // 手写字节（苹果端存的无远端快照）同样能读
    f = tmpfile(); fwrite(FAR_NONE_BYTES, 1, sizeof FAR_NONE_BYTES, f); rewind(f);
    if (s2a_snap_far_load(f) != 0) FAIL("far-none-roundtrip：读手写的无远端字节期望 0");
    fclose(f);
    return 0;
}
// 手写 far 段（不借 snapfmt.h 的写入函数，独立核对编码）：记录 = 'R' u32 字段数 {u16 号 u32 长 值}
static void put_u64_field(FILE *f, uint16_t id, uint64_t v) { uint32_t n = 8; fwrite(&id, 2, 1, f); fwrite(&n, 4, 1, f); fwrite(&v, 8, 1, f); }
static FILE *far_sec(uint64_t lo, uint64_t hi, int npages) {   // lo / hi 一条记录 + npages 条页记录（字段 50=1、1=地址、2=权限）
    FILE *f = tmpfile(); if (!f) return NULL;
    fwrite(FAR_NONE_BYTES, 1, 12, f);   // 段头
    uint32_t nf = 2; fputc('R', f); fwrite(&nf, 4, 1, f); put_u64_field(f, 1, lo); put_u64_field(f, 2, hi);
    for (int i = 0; i < npages; i++) { nf = 3; fputc('R', f); fwrite(&nf, 4, 1, f); put_u64_field(f, 50, 1); put_u64_field(f, 1, 0x7000000000ull + (uint64_t)i * U); put_u64_field(f, 2, 3); }
    fputc('E', f); rewind(f);
    return f;
}
static int t_far_none_reject(void) {
    FILE *f = far_sec(0, 0, 1);
    if (!f) FAIL("far-none-reject：tmpfile 失败");
    if (s2a_snap_far_load(f) != -1) FAIL("far-none-reject：带一条页记录的段期望 -1");
    fclose(f);
    f = far_sec(0x7000000000ull, 0x7100000000ull, 0);   // 范围非零（苹果开了远端、但没有页）也放不回
    if (s2a_snap_far_load(f) != -1) FAIL("far-none-reject：lo / hi 非零的段期望 -1");
    fclose(f);
    f = tmpfile(); fputs("garbage", f); rewind(f);
    if (s2a_snap_far_load(f) != -1) FAIL("far-none-reject：坏段期望 -1");
    fclose(f);
    return 0;
}

static int write_file(const char *dir, const char *name, const char *text) {
    char p[256]; snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "w"); if (!f) return -1;
    int rc = fputs(text, f) < 0; return fclose(f) || rc ? -1 : 0;
}
static int file_is(const char *dir, const char *name, const char *text) {
    char p[256], b[64] = {0}; snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "r"); if (!f) return 0;
    size_t n = fread(b, 1, sizeof b - 1, f); fclose(f);
    return n == strlen(text) && !memcmp(b, text, n);
}
// s2a_snap_swap_in(neu, final)：交换后 final 里是 neu 原来的内容、换下来的旧目录（此时在 neu 名下）被删；首存（final 不在）退回改名；neu 不在回 -1
static int t_swap_in(void) {
    char root[] = "/tmp/snap_swap_XXXXXX", a[300], b[300], c[300];
    if (!mkdtemp(root)) FAIL("swap-in：mkdtemp 失败 errno=%d", errno);
    snprintf(a, sizeof a, "%s/a", root); snprintf(b, sizeof b, "%s/b", root); snprintf(c, sizeof c, "%s/c", root);
    if (mkdir(a, 0700) || mkdir(b, 0700) || write_file(a, "x", "NEW") || write_file(b, "y", "OLD")) FAIL("swap-in：造目录失败 errno=%d", errno);
    if (s2a_snap_swap_in(a, b) != 0) FAIL("swap-in：两边都在，交换期望 0，实 errno=%d", errno);
    if (!file_is(b, "x", "NEW") || file_is(b, "y", "OLD")) FAIL("swap-in：交换后 final 里期望只有 x=NEW");
    if (!access(a, F_OK)) FAIL("swap-in：换下来的旧目录（neu 名下）期望已删");
    if (mkdir(a, 0700) || write_file(a, "z", "FIRST")) FAIL("swap-in：造首存目录失败 errno=%d", errno);
    if (s2a_snap_swap_in(a, c) != 0 || !file_is(c, "z", "FIRST") || !access(a, F_OK)) FAIL("swap-in：首存（final 不在）期望改名成功");
    if (s2a_snap_swap_in(a, b) != -1) FAIL("swap-in：neu 不存在期望 -1");
    if (!file_is(b, "x", "NEW")) FAIL("swap-in：失败后 final 应原样不动");
    char cmd[400]; snprintf(cmd, sizeof cmd, "rm -rf %s", root); if (system(cmd)) return 1;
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
        {"exe", t_exe}, {"free", t_free}, {"footprint", t_footprint}, {"program-id", t_program_id}, {"mem-avail", t_mem_avail},
        {"res-unit", t_res_unit}, {"res-swap", t_res_swap}, {"res-shmem-swap", t_res_shmem_swap}, {"bseg-subunit", t_bseg_subunit}, {"bseg-oom", t_bseg_oom}, {"region", t_region}, {"obj", t_obj}, {"alias", t_alias}, {"alias-span", t_alias_span}, {"probe", t_probe},
        {"region-16k", t_region_16k}, {"region-16k-code", t_region_16k_code}, {"region-16k-nodup", t_region_16k_nodup}, {"region-16k-tinycode", t_region_16k_tinycode}, {"alias-reserve-zero", t_alias_reserve_zero}, {"alias-private-data", t_alias_private_data},
        {"alias-locked", t_alias_locked}, {"alias-locked-roomy", t_alias_locked_roomy},
        {"alias-locked-oldkernel", t_alias_locked_oldkernel}, {"alias-locked-oldkernel-roomy", t_alias_locked_oldkernel_roomy},
        {"alias-move-fail", t_alias_move_fail}, {"alias-move-fail-taken", t_alias_move_fail_taken}, {"alias-move-fail-mid", t_alias_move_fail_mid},
        {"far-none-roundtrip", t_far_none_roundtrip}, {"far-none-reject", t_far_none_reject}, {"swap-in", t_swap_in},
        {"extent-memfd", t_extent_memfd}, {"extent-tail", t_extent_tail}, {"nocache", t_nocache}, {"clone", t_clone}, {"lz4", t_lz4},
    };
    if (argc < 2) FAIL("用法：%s <例>", argv[0]);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) if (!strcmp(argv[1], cases[i].name)) return cases[i].fn();
    FAIL("未知例 %s", argv[1]);
}
