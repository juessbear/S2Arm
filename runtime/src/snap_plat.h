// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 即时存档平台接缝（纯 C、头文件即实现）：苹果段与 Linux（安卓）段各一份实现，快照代码只调 snap_plat_*。
//   返回约定：int 型 0 = 成、-1 = 败（errno 已设），另有说明的除外。
//   Linux 段当前实现时钟 / 并行 / 线程名 / 限时等待 / 本程序路径 / 可用字节 / 进程占用 / 驻留 / 映射区 / 只读别名 / 安全读 / 文件块查询 / nocache（回 ENOTSUP）/ 存档树复制 / LZ4。
//   主机单测：android/core-link/runtime-tests/run_snap_plat.py（编译时加 -DSNAP_PLAT_TEST，Linux 段多出 snap_plat_test_fail_threads 钩子）。
#ifndef S2A_SNAP_PLAT_H
#define S2A_SNAP_PLAT_H
#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define SNAP_PLAT_UNIT 0x4000u   // residency 的粒度（16 KiB）

typedef struct { uint64_t lo, hi; uint32_t prot, maxprot; } snap_region;
typedef struct { uint64_t lo, hi; uint32_t prot; uint64_t obj, off; } snap_region_obj;   // obj：后备对象号（匿名 = 0）；off：lo 处的文件偏移
typedef void (*snap_plat_apply_fn)(void *ctx, size_t i);
// 权限位：1 读、2 写、4 执行

#if defined(__APPLE__)
#error "Task 4"
#elif defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/uio.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>
#include "lz4.h"

#define SNAP_RES_INCORE 1
#define SNAP_RES_PAGED_OUT 2

#ifdef SNAP_PLAT_TEST
static int snap_plat_test_fail_threads __attribute__((unused));   // 为 1 时 pthread_create 一律当作失败
#endif

static inline uint64_t snap_plat_now_ns(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

typedef struct { size_t n; void *ctx; snap_plat_apply_fn fn; _Atomic size_t next; } snap_plat_apply_job;
static inline void *snap_plat_apply_worker(void *p) {
    snap_plat_apply_job *j = p; size_t i;
    while ((i = atomic_fetch_add(&j->next, 1)) < j->n) j->fn(j->ctx, i);
    return NULL;
}
// 线程数 = min(n, 在线核数, 16)，各线程用原子计数器领下标；调用线程也干活，所以 pthread_create 全失败时仍全部做完
static inline void snap_plat_apply(size_t n, void *ctx, snap_plat_apply_fn fn) {
    if (n == 0) return;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    size_t nt = n; if (cpus < 1) cpus = 1; if (nt > (size_t)cpus) nt = (size_t)cpus; if (nt > 16) nt = 16;
    snap_plat_apply_job j = { n, ctx, fn, 0 };
    pthread_t th[15]; size_t started = 0;
    for (; started + 1 < nt; started++) {
        int rc;
#ifdef SNAP_PLAT_TEST
        rc = snap_plat_test_fail_threads ? EAGAIN : pthread_create(&th[started], NULL, snap_plat_apply_worker, &j);
#else
        rc = pthread_create(&th[started], NULL, snap_plat_apply_worker, &j);
#endif
        if (rc) break;
    }
    snap_plat_apply_worker(&j);
    for (size_t k = 0; k < started; k++) pthread_join(th[k], NULL);
}

// 内核线程名上限 15 字节（不含结尾 0）；在 UTF-8 字符边界截断，失败忽略
static inline void snap_plat_thread_name(const char *name) {
    char buf[16]; size_t n = strnlen(name, 15);
    if (name[n] != 0) while (n > 0 && ((unsigned char)name[n] & 0xC0) == 0x80) n--;
    memcpy(buf, name, n); buf[n] = 0;
    pthread_setname_np(pthread_self(), buf);
}

// 返回值同 pthread_cond_timedwait（超时 ETIMEDOUT）；截止时刻按 CLOCK_REALTIME 算（cv 未设 condattr 时的默认时钟）
static inline int snap_plat_cond_wait_ns(pthread_cond_t *cv, pthread_mutex_t *mu, uint64_t ns) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t t = (uint64_t)ts.tv_nsec + ns % 1000000000ull;
    ts.tv_sec += (time_t)(ns / 1000000000ull + t / 1000000000ull); ts.tv_nsec = (long)(t % 1000000000ull);
    return pthread_cond_timedwait(cv, mu, &ts);
}

static inline int snap_plat_exe_path(char *buf, size_t cap) {
    if (cap == 0) { errno = EINVAL; return -1; }
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
    if (n < 0) return -1;
    buf[n] = 0;
    return 0;
}

static inline int snap_plat_free_bytes(int fd, uint64_t *out) {
    struct statfs s;
    if (fstatfs(fd, &s) != 0) return -1;
    *out = (uint64_t)s.f_bavail * (uint64_t)s.f_bsize;
    return 0;
}

// /proc/self/status 的 VmRSS + VmSwap（kB）右移 10 得 MB；0 = 取不到
static inline uint64_t snap_plat_footprint_mb(void) {
    FILE *f = fopen("/proc/self/status", "r"); char line[128]; uint64_t kb = 0;
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long long v;
        if (sscanf(line, "VmRSS: %llu kB", &v) == 1 || sscanf(line, "VmSwap: %llu kB", &v) == 1) kb += v;
    }
    fclose(f);
    return kb >> 10;
}

// vec 恰写 len / SNAP_PLAT_UNIT 字节（addr、len 按 16 KiB 对齐）。读 /proc/self/pagemap：第 63 位（在内存）→ INCORE，第 62 位（在交换区）→ PAGED_OUT，
//   每单位取所含宿主页标志的按位或。mincore 在 4 KiB 宿主上按宿主页写 vec（多写 3 倍），且报不出换出页，所以不用
static inline int snap_plat_residency(uint64_t addr, uint64_t len, char *vec) {
    long pg = sysconf(_SC_PAGESIZE);
    if (pg <= 0 || pg > (long)SNAP_PLAT_UNIT || SNAP_PLAT_UNIT % (unsigned long)pg) { errno = EINVAL; return -1; }
    int fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    uint64_t k = SNAP_PLAT_UNIT / (uint64_t)pg, units = len / SNAP_PLAT_UNIT, e[512], per = 512 / k;   // 每次 pread 取 per 个单位的页表项
    for (uint64_t u = 0; u < units; u += per) {
        uint64_t m = units - u < per ? units - u : per;
        off_t at = (off_t)((addr + u * SNAP_PLAT_UNIT) / (uint64_t)pg * 8);
        ssize_t got = pread(fd, e, m * k * 8, at);
        if (got != (ssize_t)(m * k * 8)) { int er = got < 0 ? errno : EIO; close(fd); errno = er; return -1; }
        for (uint64_t i = 0; i < m; i++) {
            char f = 0;
            for (uint64_t j = 0; j < k; j++) f |= (char)(((e[i * k + j] >> 63) & 1 ? SNAP_RES_INCORE : 0) | ((e[i * k + j] >> 62) & 1 ? SNAP_RES_PAGED_OUT : 0));
            vec[u + i] = f;
        }
    }
    close(fd);
    return 0;
}

// 后备对象号：设备号 major（12 位）放 52–63 位、minor（20 位）放 32–51 位，再异或 inode；inode 为 0（匿名）→ 0。inode < 2^32 时不同文件不撞号
static inline uint64_t snap_plat_obj_code(unsigned maj, unsigned min, uint64_t ino) {
    return ino ? ((uint64_t)maj << 52 ^ (uint64_t)min << 32 ^ ino) : 0;
}
// 第一个 hi > addr 的映射区；0 找到、-1 没有（errno = ENOENT）。跳过 2^48 以上的段（x86 的 [vsyscall]）
// ponytail: 每次调用整份重读 /proc/self/maps，开销是 O(调用次数 × 映射数)；阶段 3 量冻结耗时，超了就改成一次扫描只读一遍
static inline int snap_plat_maps_find(uint64_t addr, uint64_t *lo, uint64_t *hi, uint32_t *prot, uint64_t *obj, uint64_t *off) {
    FILE *f = fopen("/proc/self/maps", "re");
    if (!f) return -1;
    char *line = NULL, perm[5]; size_t cap = 0; int rc = -1;
    while (getline(&line, &cap, f) > 0) {
        unsigned long long l, h, o, ino; unsigned maj, min;
        if (sscanf(line, "%llx-%llx %4s %llx %x:%x %llu", &l, &h, perm, &o, &maj, &min, &ino) != 7 || h <= addr || l >= (1ull << 48)) continue;
        *lo = l; *hi = h; *off = o; *obj = snap_plat_obj_code(maj, min, ino);
        *prot = (perm[0] == 'r' ? 1u : 0u) | (perm[1] == 'w' ? 2u : 0u) | (perm[2] == 'x' ? 4u : 0u);
        rc = 0; break;
    }
    free(line); fclose(f);
    if (rc) errno = ENOENT;
    return rc;
}
// maxprot：Linux 没有「最大权限」，可执行段取当前权限（R|X 段因此算代码页，见 imgpack.h s2a_prot_is_code），其余取 R|W
static inline int snap_plat_region_next(uint64_t addr, snap_region *r) {
    uint64_t obj, off;
    if (snap_plat_maps_find(addr, &r->lo, &r->hi, &r->prot, &obj, &off)) return -1;
    r->maxprot = (r->prot & 4) ? r->prot : (1 | 2);
    return 0;
}
static inline int snap_plat_region_obj(uint64_t addr, snap_region_obj *r) { return snap_plat_maps_find(addr, &r->lo, &r->hi, &r->prot, &r->obj, &r->off); }
static inline uint64_t snap_plat_fd_obj(int fd) {
    struct stat st;
    return fstat(fd, &st) ? 0 : snap_plat_obj_code(major(st.st_dev), minor(st.st_dev), (uint64_t)st.st_ino);
}

// [addr, addr + n) 的只读别名：mremap 旧长 0 把同一份共享页再映射一处，再改成只读；原段权限不变。
//   私有映射内核回 EINVAL（并在 dmesg 记一行），这里回 NULL。
//   mremap 旧长 0 从段的文件偏移起取 n 字节、不查段界（主机实测：越过段尾会别名到文件里的下一页，越过文件尾读时 SIGBUS），
//   所以先查 addr 所在段，[addr, addr + n) 不全在这一段里就回 NULL / EINVAL
static inline const uint8_t *snap_plat_alias_ro(uint64_t addr, uint64_t n) {
    uint64_t lo, hi, obj, off; uint32_t prot;
    if (snap_plat_maps_find(addr, &lo, &hi, &prot, &obj, &off) || lo > addr || hi - addr < n) { errno = EINVAL; return NULL; }
    void *p = mremap((void *)(uintptr_t)addr, 0, (size_t)n, MREMAP_MAYMOVE);
    if (p == MAP_FAILED) return NULL;
    if (mprotect(p, (size_t)n, PROT_READ)) { int er = errno; munmap(p, (size_t)n); errno = er; return NULL; }
    return p;
}
static inline void snap_plat_alias_free(const uint8_t *p, uint64_t n) { munmap((void *)(uintptr_t)p, (size_t)n); }
// 1 = 读到一字节（换出的页顺带换回）、0 = 读不到（未映射 / 不可读）；process_vm_readv 读不到回 EFAULT，不触发 SIGSEGV
static inline int snap_plat_probe_read(uint64_t addr) {
    char b; struct iovec l = { &b, 1 }, r = { (void *)(uintptr_t)addr, 1 };
    return process_vm_readv(getpid(), &l, 1, &r, 1, 0) == 1;
}
// 后备文件从 off 起这一段：有数据回 1、空洞回 0（*len = 这一段连续多长，≤ max）；查不了回 -1。用 lseek(SEEK_DATA / SEEK_HOLE)（会挪动 fd 的文件偏移）。
//   SEEK_DATA 回 ENXIO（off 之后再无数据，含 off 在文件尾之后）按「到 max 都是空洞」处理
static inline int snap_plat_file_extent(int fd, off_t off, off_t max, off_t *len) {
    if (max <= 0 || off < 0) { errno = EINVAL; return -1; }
    off_t d = lseek(fd, off, SEEK_DATA);
    if (d < 0) { if (errno != ENXIO) return -1; *len = max; return 0; }
    if (d > off) { *len = d - off < max ? d - off : max; return 0; }
    off_t h = lseek(fd, off, SEEK_HOLE);
    if (h <= off) { if (h >= 0) errno = EIO; return -1; }
    *len = h - off < max ? h - off : max;
    return 1;
}
// ponytail: Linux 写盘走页缓存，阶段 3 有写盘读数后再考虑用 posix_fadvise(DONTNEED)
static inline int snap_plat_nocache(int fd, int on) { (void)fd; (void)on; errno = ENOTSUP; return -1; }
// 递归复制 src 目录到新建的 dst：目录、普通文件（内容 + 权限位）、符号链接（链接目标）；其他类型回 -1 / ENOTSUP。
//   dst 已存在回 -1 / EEXIST；中途失败留下已建的部分（由调用方整个删掉），回 -1 并保留首个 errno
static inline int snap_plat_clone_tree(const char *src, const char *dst) {
    struct stat st;
    if (stat(src, &st)) return -1;
    if (!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }
    if (mkdir(dst, (st.st_mode & 07777) | 0700)) return -1;
    DIR *dir = opendir(src); if (!dir) return -1;
    int rc = 0, er = 0; struct dirent *e;
    while (!rc && (errno = 0, e = readdir(dir))) {   // readdir 出错与读完都回 NULL，靠循环后的 errno 区分
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char s[PATH_MAX], d[PATH_MAX];
        if (snprintf(s, sizeof s, "%s/%s", src, e->d_name) >= (int)sizeof s || snprintf(d, sizeof d, "%s/%s", dst, e->d_name) >= (int)sizeof d) { rc = -1; er = ENAMETOOLONG; break; }
        if (lstat(s, &st)) { rc = -1; er = errno; }
        else if (S_ISDIR(st.st_mode)) { if (snap_plat_clone_tree(s, d)) { rc = -1; er = errno; } }
        else if (S_ISLNK(st.st_mode)) {
            char t[PATH_MAX]; ssize_t k = readlink(s, t, sizeof t - 1);
            if (k < 0) { rc = -1; er = errno; } else { t[k] = 0; if (symlink(t, d)) { rc = -1; er = errno; } }
        } else if (S_ISREG(st.st_mode)) {
            int in = open(s, O_RDONLY | O_CLOEXEC), out = in < 0 ? -1 : open(d, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 07777);
            if (in < 0 || out < 0) { rc = -1; er = errno; }
            else {
                static _Thread_local char buf[1 << 16]; ssize_t r;
                while (!rc && (r = read(in, buf, sizeof buf)) != 0) {
                    if (r < 0) { if (errno == EINTR) continue; rc = -1; er = errno; break; }
                    for (ssize_t w = 0; w < r; ) { ssize_t k = write(out, buf + w, (size_t)(r - w)); if (k < 0) { if (errno == EINTR) continue; rc = -1; er = errno; break; } w += k; }
                    if (rc) break;
                }
                if (!rc && fchmod(out, st.st_mode & 07777)) { rc = -1; er = errno; }   // 创建时受 umask 影响，这里补回原权限位
            }
            if (in >= 0) close(in);
            if (out >= 0 && close(out) && !rc) { rc = -1; er = errno; }
        } else { rc = -1; er = ENOTSUP; }
    }
    if (!rc && errno) { rc = -1; er = errno; }   // readdir 出错，复制不完整
    closedir(dir);
    if (rc) errno = er;
    return rc;
}
// LZ4 块格式（LZ4_compress_default / LZ4_decompress_safe）：encode 放不进 cap 回 0（= 存原样），n 超过 INT_MAX 回 0；decode 出错（含被截断）回 0
static inline size_t snap_plat_lz4_encode(uint8_t *dst, size_t cap, const uint8_t *src, size_t n) {
    if (n > INT_MAX) return 0;
    if (cap > INT_MAX) cap = INT_MAX;
    int r = LZ4_compress_default((const char *)src, (char *)dst, (int)n, (int)cap);
    return r > 0 ? (size_t)r : 0;
}
static inline size_t snap_plat_lz4_decode(uint8_t *dst, size_t cap, const uint8_t *src, size_t n) {
    if (n > INT_MAX) return 0;
    if (cap > INT_MAX) cap = INT_MAX;
    int r = LZ4_decompress_safe((const char *)src, (char *)dst, (int)n, (int)cap);
    return r > 0 ? (size_t)r : 0;
}
#else
#error "snap_plat.h：只支持苹果与 Linux"
#endif
#endif
