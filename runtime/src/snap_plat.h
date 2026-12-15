// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 即时存档平台接缝（纯 C、头文件即实现）：苹果段与 Linux（安卓）段各一份实现，快照代码只调 snap_plat_*。
//   返回约定：int 型 0 = 成、-1 = 败（errno 已设），另有说明的除外。
//   Linux 段当前只实现时钟 / 并行 / 线程名 / 限时等待 / 本程序路径 / 可用字节 / 进程占用；其余函数先回 -1 / ENOSYS（或 NULL、0），后续任务补。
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
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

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

// ---- 以下 Task 2–3 实现，先回失败 ----
static inline int snap_plat_residency(uint64_t addr, uint64_t len, char *vec) { (void)addr; (void)len; (void)vec; errno = ENOSYS; return -1; }
static inline int snap_plat_region_next(uint64_t addr, snap_region *r) { (void)addr; (void)r; errno = ENOSYS; return -1; }
static inline int snap_plat_region_obj(uint64_t addr, snap_region_obj *r) { (void)addr; (void)r; errno = ENOSYS; return -1; }
static inline uint64_t snap_plat_fd_obj(int fd) { (void)fd; return 0; }
static inline const uint8_t *snap_plat_alias_ro(uint64_t addr, uint64_t n) { (void)addr; (void)n; return NULL; }
static inline void snap_plat_alias_free(const uint8_t *p, uint64_t n) { (void)p; (void)n; }
static inline int snap_plat_probe_read(uint64_t addr) { (void)addr; return 0; }
static inline int snap_plat_nocache(int fd, int on) { (void)fd; (void)on; errno = ENOSYS; return -1; }
static inline int snap_plat_file_extent(int fd, off_t off, off_t max, off_t *len) { (void)fd; (void)off; (void)max; (void)len; errno = ENOSYS; return -1; }
static inline int snap_plat_clone_tree(const char *src, const char *dst) { (void)src; (void)dst; errno = ENOSYS; return -1; }
static inline size_t snap_plat_lz4_encode(uint8_t *dst, size_t cap, const uint8_t *src, size_t n) { (void)dst; (void)cap; (void)src; (void)n; return 0; }
static inline size_t snap_plat_lz4_decode(uint8_t *dst, size_t cap, const uint8_t *src, size_t n) { (void)dst; (void)cap; (void)src; (void)n; return 0; }
#else
#error "snap_plat.h：只支持苹果与 Linux"
#endif
#endif
