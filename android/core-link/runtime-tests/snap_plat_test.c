// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 即时存档平台接缝（runtime/src/snap_plat.h）Linux 段主机单测：argv[1] 选例，通过回 0，失败写原因到 stderr 回 1。
#include "snap_plat.h"
#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

int main(int argc, char **argv) {
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        {"apply", t_apply}, {"apply-nothread", t_apply_nothread}, {"cond", t_cond},
        {"exe", t_exe}, {"free", t_free}, {"footprint", t_footprint},
    };
    if (argc < 2) FAIL("用法：%s <例>", argv[0]);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) if (!strcmp(argv[1], cases[i].name)) return cases[i].fn();
    FAIL("未知例 %s", argv[1]);
}
