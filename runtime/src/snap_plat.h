// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 即时存档平台接缝（纯 C、头文件即实现）：苹果段与 Linux（安卓）段各一份实现，快照代码只调 snap_plat_*。
//   返回约定：int 型 0 = 成、-1 = 败（errno 已设），另有说明的除外。
//   Linux 段当前实现时钟 / 并行 / 线程名 / 限时等待 / 本程序路径 / 可用字节 / 进程占用 / 驻留 / 映射区 / 只读别名 / 安全读 / 文件块查询 / nocache（回 ENOTSUP）/ 存档树复制 / LZ4。
//   主机单测：android/core-link/runtime-tests/run_snap_plat.py（编译时加 -DSNAP_PLAT_TEST，Linux 段多出 snap_plat_test_fail_threads 钩子）。
//   glibc：包含方要在第一个系统头之前定义 _GNU_SOURCE（mremap / process_vm_readv / pthread_setname_np / SEEK_DATA 要它）。
//   苹果段每个函数逐字照搬接缝之前 snapshot.c / snapalias.h / snap_dw.h / snap_wq.h / snapfile.h 里的原调用（参数、队列、压缩算法、错误判据不变）。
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
#include <compression.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <sys/clonefile.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <time.h>
#include <unistd.h>

#define SNAP_RES_INCORE MINCORE_INCORE
#define SNAP_RES_PAGED_OUT MINCORE_PAGED_OUT

static inline uint64_t snap_plat_now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static inline void snap_plat_apply(size_t n, void *ctx, snap_plat_apply_fn fn) { dispatch_apply_f(n, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ctx, fn); }
static inline void snap_plat_thread_name(const char *name) { pthread_setname_np(name); }
// 返回值同 pthread_cond_timedwait_relative_np（超时 ETIMEDOUT）
static inline int snap_plat_cond_wait_ns(pthread_cond_t *cv, pthread_mutex_t *mu, uint64_t ns) {
    struct timespec ts = {(time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull)};
    return pthread_cond_timedwait_relative_np(cv, mu, &ts);
}
static inline int snap_plat_exe_path(char *buf, size_t cap) {
    uint32_t n = cap > UINT32_MAX ? UINT32_MAX : (uint32_t)cap;
    if (_NSGetExecutablePath(buf, &n)) { errno = ENAMETOOLONG; return -1; }
    return 0;
}
static inline int snap_plat_free_bytes(int fd, uint64_t *out) {
    struct statfs s;
    if (fstatfs(fd, &s) != 0) return -1;
    *out = (uint64_t)s.f_bavail * (uint64_t)s.f_bsize;
    return 0;
}
// 本款程序号（NPDM 的程序号）：苹果取 runtime/src/gfxmode.c 的 s2a_npdm_program_id
uint64_t s2a_npdm_program_id(void);
static inline uint64_t snap_plat_program_id(void) { return s2a_npdm_program_id(); }
// 宿主还能用的内存字节数：苹果取 runtime/src/hostmem_apple.c 的 s2a_host_mem_avail（iPhone：os_proc_available_memory；Mac：空闲 + 可回收页）
uint64_t s2a_host_mem_avail(void);
static inline uint64_t snap_plat_mem_avail(void) { return s2a_host_mem_avail(); }
// 进程实占（phys_footprint，MB）；0 = 取不到
static inline uint64_t snap_plat_footprint_mb(void) {
    task_vm_info_data_t vi; mach_msg_type_number_t c = TASK_VM_INFO_COUNT;
    return task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vi, &c) == KERN_SUCCESS ? vi.phys_footprint >> 20 : 0;
}
// 苹果宿主页就是 16 KiB：mincore 每页一字节即每单位一字节；宿主页不是 16 KiB 时回 -1 / EINVAL（vec 按单位分的大小装不下）
static inline int snap_plat_residency(uint64_t addr, uint64_t len, char *vec) {
    if (getpagesize() != (int)SNAP_PLAT_UNIT) { errno = EINVAL; return -1; }
    return mincore((void *)(uintptr_t)addr, (size_t)len, vec);
}
// vm_region_*_64：iOS SDK 不给 mach_vm.h（同 vawin.c / far.c）
static inline int snap_plat_region_next(uint64_t addr, snap_region *r) {
    vm_address_t a = (vm_address_t)addr; vm_size_t sz = 0; natural_t depth = 0; vm_region_submap_info_data_64_t info; mach_msg_type_number_t cnt = VM_REGION_SUBMAP_INFO_COUNT_64;
    if (vm_region_recurse_64(mach_task_self(), &a, &sz, &depth, (vm_region_recurse_info_t)&info, &cnt) != KERN_SUCCESS) { errno = ENOENT; return -1; }
    r->lo = a; r->hi = a + sz; r->prot = (uint32_t)info.protection; r->maxprot = (uint32_t)info.max_protection;
    return 0;
}
// 基本信息取权限与偏移；VM_REGION_TOP_INFO 取 VM 对象号（同一区起点才算，取不到 = 0）
static inline int snap_plat_region_obj(uint64_t addr, snap_region_obj *r) {
    vm_address_t a = (vm_address_t)addr; vm_size_t sz = 0; vm_region_basic_info_data_64_t bi; mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t o;
    if (vm_region_64(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&bi, &cnt, &o) != KERN_SUCCESS) { errno = ENOENT; return -1; }
    r->lo = a; r->hi = a + sz; r->prot = (uint32_t)bi.protection; r->off = bi.offset; r->obj = 0;
    vm_address_t a2 = (vm_address_t)addr; vm_size_t sz2 = 0; vm_region_top_info_data_t ti; mach_msg_type_number_t c2 = VM_REGION_TOP_INFO_COUNT; mach_port_t o2;
    if (vm_region_64(mach_task_self(), &a2, &sz2, VM_REGION_TOP_INFO, (vm_region_info_t)&ti, &c2, &o2) == KERN_SUCCESS && a2 == a) r->obj = ti.obj_id;
    return 0;
}
// 另映射文件一页取 VM_REGION_TOP_INFO 的 obj_id（同一文件的各处映射是同一个对象）；取不到 = 0
static inline uint64_t snap_plat_fd_obj(int fd) {
    uint64_t obj = 0; void *v = mmap(NULL, 0x4000, PROT_READ, MAP_SHARED, fd, 0);
    if (v != MAP_FAILED) { vm_address_t r = (vm_address_t)v; vm_size_t sz = 0; vm_region_top_info_data_t ti; mach_msg_type_number_t cnt = VM_REGION_TOP_INFO_COUNT; mach_port_t o;
        if (vm_region_64(mach_task_self(), &r, &sz, VM_REGION_TOP_INFO, (vm_region_info_t)&ti, &cnt, &o) == KERN_SUCCESS && r == (vm_address_t)v) obj = ti.obj_id;
        munmap(v, 0x4000); }
    return obj;
}
// [addr, addr + n) 的只读别名（vm_remap 同一物理页，原页权限不动）；源段最大权限没有读 / 地址空间不够回 NULL
static inline const uint8_t *snap_plat_alias_ro(uint64_t addr, uint64_t n) {
    vm_address_t al = 0; vm_prot_t cur = 0, max = 0;
    if (vm_remap(mach_task_self(), &al, (vm_size_t)n, 0, VM_FLAGS_ANYWHERE, mach_task_self(), (vm_address_t)addr, FALSE, &cur, &max, VM_INHERIT_NONE) != KERN_SUCCESS) return NULL;
    if (!(max & VM_PROT_READ) || mprotect((void *)al, (size_t)n, PROT_READ)) { vm_deallocate(mach_task_self(), al, (vm_size_t)n); return NULL; }
    return (const uint8_t *)al;
}
static inline void snap_plat_alias_free(const uint8_t *p, uint64_t n) { vm_deallocate(mach_task_self(), (vm_address_t)p, (vm_size_t)n); }
// 1 = 读到一字节（换出的页顺带换回）、0 = 读不到；vm_read_overwrite 由内核替我们读，读不到只回失败、不崩
static inline int snap_plat_probe_read(uint64_t addr) {
    uint8_t one = 0; vm_size_t got = 0;
    return vm_read_overwrite(mach_task_self(), (vm_address_t)addr, 1, (vm_address_t)&one, &got) == KERN_SUCCESS && got == 1;
}
// 后备文件从 off 起这一段：有数据回 1、空洞回 0（*len = 这一段连续多长，≤ max）；查不了回 -1。问文件实际分配的块（F_LOG2PHYS_EXT：空洞回物理位置 -1 和到下一段数据的长度）
static inline int snap_plat_file_extent(int fd, off_t off, off_t max, off_t *len) {
    struct log2phys l = {0}; l.l2p_contigbytes = max; l.l2p_devoffset = off;
    if (fcntl(fd, F_LOG2PHYS_EXT, &l) || l.l2p_contigbytes <= 0) return -1;
    *len = l.l2p_contigbytes < max ? l.l2p_contigbytes : max;
    return l.l2p_devoffset != -1;
}
static inline int snap_plat_nocache(int fd, int on) { return fcntl(fd, F_NOCACHE, on) == -1 ? -1 : 0; }
static inline int snap_plat_clone_tree(const char *src, const char *dst) { return clonefile(src, dst, 0); }
// 苹果 libcompression 的 LZ4（COMPRESSION_LZ4）：encode 放不进 cap 回 0（= 存原样）；decode 出错回 0
static inline size_t snap_plat_lz4_encode(uint8_t *dst, size_t cap, const uint8_t *src, size_t n) { return compression_encode_buffer(dst, cap, src, n, NULL, COMPRESSION_LZ4); }
static inline size_t snap_plat_lz4_decode(uint8_t *dst, size_t cap, const uint8_t *src, size_t n) { return compression_decode_buffer(dst, cap, src, n, NULL, COMPRESSION_LZ4); }
#elif defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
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
// ponytail: 每次调用最多 pthread_create 15 次，pretouch / prescan 每个 64 MB 窗口各调一次；阶段 3 量出建线程开销要紧时改成常驻线程池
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
    if ((size_t)n == cap - 1) { errno = ENAMETOOLONG; return -1; }   // 填满 = 可能被截断（readlink 不报截断）
    buf[n] = 0;
    return 0;
}

static inline int snap_plat_free_bytes(int fd, uint64_t *out) {
    struct statfs s;
    if (fstatfs(fd, &s) != 0) return -1;
    *out = (uint64_t)s.f_bavail * (uint64_t)s.f_bsize;
    return 0;
}

// 本款程序号：runtime/src/svc_mem.c 的 s2a_program_id（NPDM ACI0 的程序号，安卓起局已在用，见 android/native/runtime/runtime.c）；
//   安卓没有苹果的 s2a_npdm_program_id（gfxmode.c 不在安卓核心里），也不另定义它：别处对它的弱引用会因此改变行为
uint64_t s2a_program_id(void);
static inline uint64_t snap_plat_program_id(void) { return s2a_program_id(); }
// 宿主还能用的内存字节数：/proc/meminfo 的 MemAvailable（kB，内核估的「不换出就能给新进程用」的量）；读不到退回 sysconf(_SC_AVPHYS_PAGES) * 页大小
static inline uint64_t snap_plat_mem_avail(void) {
    FILE *f = fopen("/proc/meminfo", "r"); char line[128]; unsigned long long kb;
    if (f) {
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1) { fclose(f); return (uint64_t)kb << 10; }
        fclose(f);
    }
    long pg = sysconf(_SC_AVPHYS_PAGES), sz = sysconf(_SC_PAGESIZE);
    return pg > 0 && sz > 0 ? (uint64_t)pg * (uint64_t)sz : 0;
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
// 区间按 16 KB（快照格式单位）取整，规则让「dump_mem 从窗口基址起 a = r.hi 逐段推进」满足：每个非代码字节都落在某个非代码区里，
//   每个 16 KB 单元至多出现在一个区里。宿主页是 4 KB 的机型上 Switch 段界按 4 KB 对齐，一个单元会跨几个 maps 段；规则：
//   - 含任何非代码页的单元算数据（混合单元）：非代码段 lo 向下、hi 向上取整（尾页不丢）；
//   - 代码段（可执行且不可写，同 imgpack.h s2a_prot_is_code）向内取整：lo 向上、hi 向下，只含整个单元都是代码的单元（代码区被 dump_mem 整个跳过，
//     取整向外会把相邻数据页一起吞掉、恢复成零）；向内取整后不足一个单元的代码段不返回，接着找下一段（它的单元归相邻的数据段）；
//   - lo 不低于 addr 所在单元的起点：上一个区的 hi 已经是单元边界，后面的段与它共用的单元不再出现第二次（dump_mem 不会把同一单元存两遍）。
//   prot / maxprot 取返回的那一段的（maxprot：Linux 没有「最大权限」，可执行段取当前权限，其余取 R|W）
static inline int snap_plat_region_next(uint64_t addr, snap_region *r) {
    const uint64_t m = SNAP_PLAT_UNIT - 1, from = addr & ~m;
    for (uint64_t cur = addr; ; ) {
        uint64_t l, h, obj, off; uint32_t prot;
        if (snap_plat_maps_find(cur, &l, &h, &prot, &obj, &off)) return -1;
        int code = (prot & 4) && !(prot & 2);
        uint64_t lo = code ? (l + m) & ~m : l & ~m, hi = code ? h & ~m : (h + m) & ~m;
        if (lo < from) lo = from;
        if (lo < hi) { r->lo = lo; r->hi = hi; r->prot = prot; r->maxprot = (prot & 4) ? prot : (1 | 2); return 0; }
        cur = h;   // 不足一个整单元的代码段
    }
}
static inline int snap_plat_region_obj(uint64_t addr, snap_region_obj *r) { return snap_plat_maps_find(addr, &r->lo, &r->hi, &r->prot, &r->obj, &r->off); }
static inline uint64_t snap_plat_fd_obj(int fd) {
    struct stat st;
    return fstat(fd, &st) ? 0 : snap_plat_obj_code(major(st.st_dev), minor(st.st_dev), (uint64_t)st.st_ino);
}

// [addr, addr + n) 的只读别名：先占 n 字节 PROT_NONE，再把区间内每一段（按 /proc/self/maps 分段，读一遍）用 mremap 旧长 0
//   原样映射到占位里的对应偏移，最后整块改成只读；原段权限不变。mprotect 会把同一 memfd 映射切成相邻多段，dump_mem 又把跨段的
//   连续页并成一块，所以要逐段拼（苹果 vm_remap 本身就跨映射项）。
//   mremap 旧长 0 从段的文件偏移起取长度、不查段界（主机实测：越过段尾会别名到文件里的下一页，越过文件尾读时 SIGBUS），所以每段只取段内部分。
//   跳过、留在占位里读成零的：未映射的空隙，和「---p 且 inode 为 0」的私有匿名段（窗口的 PROT_NONE 保留占位，没有内容）。
//   其余私有段（有数据；mremap 旧长 0 对私有段回 EINVAL，这里先按 maps 的 p 标志认出）：占位里对应那段先改读写，用 process_vm_readv 拷进来，
//   最后随整块一起改只读。安卓窗口里 TLS/IO 区（TLR 页、TLS 块 / 线程对象）与栈区是私有匿名（svc_mem.c s2a_tlr_alloc / 主线程栈 / MapMemory 拷贝路径：
//   安卓 GUEST_COMMIT 为空，直接 mprotect 窗口占位；栈区不迁 memfd 见 #1217 Q8），12-18 小米真机窗口起点的 TLR 页 rw-p 16 KB 建不出别名，每次存档都放弃。
//   拷贝与别名读到的相同：私有页不受宿主写跟踪改权限（跟踪只管 memfd 背板页），游戏线程在 dump_mem 读完之前一直冻住。
//   拷不满（段不可读等，process_vm_readv 回 EFAULT）：回 NULL，步骤记「私有段」、errno 原样，调用方放弃这次存档，不存成零。
//   被 mlock 的共享段（VM_LOCKED：游戏音频内存池，GuestMemory.AudioPoolResident 挂着期间锁进物理内存）：mremap 旧长 0 从这种段复制时内核按
//   RLIMIT_MEMLOCK 记账（mlock_future_ok），已锁 + 新长度超上限回 EAGAIN——按目前内核源码，mremap 回 EAGAIN 只有这一个来源。12-19 小米真机 D2（惊奇）
//   块 [0x2084000000, 0x20847d8000) 尾 8 KB 落进 56 KB 的锁住段，回 EAGAIN、整次存档放弃。这种段同样按拷贝放进占位（锁住的页常驻，拷贝读得到；
//   段里有被写跟踪设成不可访问的页时 process_vm_readv 回 EFAULT，照旧放弃）；拷不满时步骤记「锁页段改拷贝」、errno 记拷贝的。其余 errno 原样打红，不拷。
//   共享段分两步：先不带 MREMAP_FIXED 在别处建副本，再「旧长 = 新长、带 FIXED」挪进占位。v6.16 及以前的内核带 FIXED 时先 do_munmap 目标、
//   再查 mlock_future_ok 等（v6.17 起先查后解）：原先一步到位，回 EAGAIN 时占位里那段已是空洞，拷贝回退的 mprotect 在空洞上回 ENOMEM
//   （12-19 小米真机 D2，5ed94ecac：同一锁页段、errno 12）。不带 FIXED 失败不碰任何映射；挪进时旧长 = 新长，内核在查锁页额度之前就放行。
//   挪进失败（旧内核上目标已先被解掉）：解掉副本，按 MAP_FIXED_NOREPLACE 把空洞补回占位、随整块一起解；补不回（EEXIST：占位还在，
//   或空洞已被别的线程 mmap 占走，两者分不清）就不碰这一段，整块收尾时绕开它——宁可漏 len 字节 PROT_NONE 地址空间（另占 1 个 VMA），也不解掉别人的映射
// 最近一次建别名失败的原因（本线程；dump_mem 打红时读，定因用）：哪一步、errno、请求的 [addr, addr + n)、出事那一段的 maps 原样行（占位 / mprotect 失败时为空）
enum { SNAP_ALIAS_OK = 0, SNAP_ALIAS_RESERVE, SNAP_ALIAS_MAPS, SNAP_ALIAS_PRIVATE, SNAP_ALIAS_MREMAP, SNAP_ALIAS_MPROTECT, SNAP_ALIAS_LOCKCOPY, SNAP_ALIAS_MOVE };
typedef struct { int step, err; uint64_t addr, n; char line[256]; } snap_alias_fail;
static _Thread_local snap_alias_fail snap_alias_why;
static inline const char *snap_plat_alias_step(int step) {
    static const char *const s[] = { "无", "占位 mmap", "读 /proc/self/maps", "私有段（只能别名共享段）", "mremap", "整块改只读 mprotect",
                                     "锁页段改拷贝（mremap 回 EAGAIN）", "副本挪进占位 mremap" };
    return step >= 0 && step <= SNAP_ALIAS_MOVE ? s[step] : "?";
}
static inline const uint8_t *snap_plat_alias_fail_at(int step, int er, uint64_t addr, uint64_t n, const char *line) {
    snap_alias_why.step = step; snap_alias_why.err = er; snap_alias_why.addr = addr; snap_alias_why.n = n;
    snprintf(snap_alias_why.line, sizeof snap_alias_why.line, "%s", line ? line : "");
    size_t k = strlen(snap_alias_why.line); if (k && snap_alias_why.line[k - 1] == '\n') snap_alias_why.line[k - 1] = 0;
    errno = er; return NULL;
}
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000   // 内核 4.17 起；更老的内核当提示、不按原址给，按「补不回」处理
#endif
// [at, at + len) 按拷贝放进占位 d（先改读写，随整块一起改只读）：拷满回 0，否则回 errno（拷不满记 EFAULT）
static inline int snap_plat_alias_copy(uint8_t *d, uint64_t at, size_t len) {
    struct iovec lv = { d, len }, rv = { (void *)(uintptr_t)at, len };
    ssize_t got = mprotect(d, len, PROT_READ | PROT_WRITE) ? -1 : process_vm_readv(getpid(), &lv, 1, &rv, 1, 0);
    return got == (ssize_t)len ? 0 : got < 0 ? errno : EFAULT;
}
// [at, at + len) 拷进 buf，不建映射、不读 maps：拷满回 0；拷不满（不可读、有没映射的空隙）回 -1，调用方改走只读别名
static inline int snap_plat_read(uint64_t at, uint8_t *buf, size_t len) {
    struct iovec l = { buf, len }, r = { (void *)(uintptr_t)at, len };
    return process_vm_readv(getpid(), &l, 1, &r, 1, 0) == (ssize_t)len ? 0 : -1;
}
static inline const uint8_t *snap_plat_alias_ro(uint64_t addr, uint64_t n) {
    uint8_t *dst = mmap(NULL, (size_t)n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (dst == MAP_FAILED) return snap_plat_alias_fail_at(SNAP_ALIAS_RESERVE, errno, addr, n, NULL);
    FILE *f = fopen("/proc/self/maps", "re");
    uint64_t at = addr, end = addr + n; int ok = f != NULL, er = f ? EINVAL : errno, step = f ? SNAP_ALIAS_OK : SNAP_ALIAS_MAPS; char *line = NULL; size_t cap = 0;
    uint8_t *keep = NULL; size_t keep_n = 0;   // 挪进失败、空洞补不回的那一段：收尾不解（见上）
    while (ok && at < end && getline(&line, &cap, f) > 0) {
        unsigned long long l, h, ino; char perm[5];
        if (sscanf(line, "%llx-%llx %4s %*x %*x:%*x %llu", &l, &h, perm, &ino) != 4 || h <= at) continue;
        if (l >= end) break;
        if (l > at) at = l;   // 空隙：占位里读出来是零
        uint64_t e = h < end ? h : end;
        if (perm[3] != 's') {
            if (strcmp(perm, "---p") || ino) {   // 有数据的私有段：拷进占位
                if ((er = snap_plat_alias_copy(dst + (at - addr), at, (size_t)(e - at)))) { ok = 0; step = SNAP_ALIAS_PRIVATE; break; }
            }
            at = e; continue;   // 保留占位：留零
        }
        uint8_t *d = dst + (at - addr); size_t len = (size_t)(e - at);
        void *t = mremap((void *)(uintptr_t)at, 0, len, MREMAP_MAYMOVE);   // 副本建在别处（见上：不带 FIXED，失败不碰占位）
        if (t == MAP_FAILED) {
            er = errno;   // EAGAIN = 被 mlock 的段超 RLIMIT_MEMLOCK（见上）：按拷贝放进占位
            if (er != EAGAIN) { ok = 0; step = SNAP_ALIAS_MREMAP; break; }
            if ((er = snap_plat_alias_copy(d, at, len))) { ok = 0; step = SNAP_ALIAS_LOCKCOPY; break; }
        } else if (mremap(t, len, len, MREMAP_MAYMOVE | MREMAP_FIXED, d) == MAP_FAILED) {
            er = errno; munmap(t, len); ok = 0; step = SNAP_ALIAS_MOVE;
            void *r = mmap(d, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
            if (r != d) { if (r != MAP_FAILED) munmap(r, len); keep = d; keep_n = len; }
            break;
        }
        at = e;
    }
    if (f) fclose(f);
    if (ok && !mprotect(dst, (size_t)n, PROT_READ)) { free(line); return dst; }
    if (ok) { er = errno; step = SNAP_ALIAS_MPROTECT; }
    if (keep_n) { munmap(dst, (size_t)(keep - dst)); munmap(keep + keep_n, (size_t)(dst + n - (keep + keep_n))); }
    else munmap(dst, (size_t)n);
    snap_plat_alias_fail_at(step, er, addr, n, step != SNAP_ALIAS_MPROTECT ? line : NULL);
    free(line); errno = er;
    return NULL;
}
// 本进程 VMA 总数（/proc/self/maps 行数）与 vm.max_map_count；读不到回 -1（应用内 SELinux 可能拒读 max_map_count，如实报不可读）
static inline void snap_plat_vma_count(long *n, long *max) {
    *n = *max = -1; FILE *f = fopen("/proc/self/maps", "re");
    if (f) { long k = 0; int c; while ((c = getc(f)) != EOF) k += c == '\n'; fclose(f); *n = k; }
    f = fopen("/proc/sys/vm/max_map_count", "re");
    if (f) { if (fscanf(f, "%ld", max) != 1) *max = -1; fclose(f); }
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
//   dst 已存在回 -1 / EEXIST；中途失败留下已建的部分（由调用方整个删掉），回 -1 并保留首个 errno。
//   复制缓冲每次顶层调用 malloc 一块、递归共用：头文件里的 _Thread_local 会给游戏进程的每个线程都分一份（同 snapshot.c sha_file 的说明）
static inline int snap_plat_clone_tree_r(const char *src, const char *dst, char *buf, size_t bufn) {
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
        else if (S_ISDIR(st.st_mode)) { if (snap_plat_clone_tree_r(s, d, buf, bufn)) { rc = -1; er = errno; } }
        else if (S_ISLNK(st.st_mode)) {
            char t[PATH_MAX]; ssize_t k = readlink(s, t, sizeof t - 1);
            if (k < 0) { rc = -1; er = errno; } else { t[k] = 0; if (symlink(t, d)) { rc = -1; er = errno; } }
        } else if (S_ISREG(st.st_mode)) {
            int in = open(s, O_RDONLY | O_CLOEXEC), out = in < 0 ? -1 : open(d, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 07777);
            if (in < 0 || out < 0) { rc = -1; er = errno; }
            else {
                ssize_t r;
                while (!rc && (r = read(in, buf, bufn)) != 0) {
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
static inline int snap_plat_clone_tree(const char *src, const char *dst) {
    char *buf = malloc(1 << 16);
    if (!buf) return -1;
    int rc = snap_plat_clone_tree_r(src, dst, buf, 1 << 16), er = errno;
    free(buf); errno = er;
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
