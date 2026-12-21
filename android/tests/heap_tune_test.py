#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""android/native/bridge.cpp 的 s2a_tune_heap_for_game 宿主单测（起局 Jit thread pool 崩溃，fault addr 0x18）。

把函数原文抠出来编进宿主程序，mallopt / __android_log_print 换成记录参数的桩、进程名判断换成开关，断言：
- :game 进程：不出现 (M_CACHE_COUNT_MAX, 0)，出现 (M_CACHE_SIZE_MAX, 0)；日志行带 M_CACHE_SIZE_MAX 的 rc；
- M_CACHE_SIZE_MAX 回 0（分配器不认）时日志行带【黄】；
- 非 :game 进程：一次 mallopt 都不调。
选项号取 bionic malloc.h 的值（宿主 glibc / macOS 没有这几个宏）。
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
source = (ROOT / 'android/native/bridge.cpp').read_text()
start = source.index('static void s2a_tune_heap_for_game()')
end = source.index('\n}\n', start) + 3
function = source[start:end]

HARNESS = r'''
#include <cstdarg>
#include <cstdio>
#include <cstring>
#define M_DECAY_TIME (-100)
#define M_CACHE_COUNT_MAX (-200)
#define M_CACHE_SIZE_MAX (-201)
enum { ANDROID_LOG_INFO = 4, ANDROID_LOG_WARN = 5 };
static int g_calls[8][2], g_ncalls, g_rc_size = 1;
static bool g_game;
static char g_log[512];
static int rec_mallopt(int param, int value) {
    if (g_ncalls < 8) { g_calls[g_ncalls][0] = param; g_calls[g_ncalls][1] = value; }
    g_ncalls++;
    return param == M_CACHE_SIZE_MAX ? g_rc_size : 1;
}
#define mallopt rec_mallopt
static int __android_log_print(int, const char *, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vsnprintf(g_log, sizeof g_log, fmt, ap); va_end(ap); return 0;
}
static bool s2a_is_game_process() { return g_game; }
FUNCTION
static bool called(int param, int value) {
    for (int i = 0; i < g_ncalls && i < 8; i++) if (g_calls[i][0] == param && g_calls[i][1] == value) return true;
    return false;
}
static int fails;
#define CHECK(c) do { if (!(c)) { printf("【红】%s（日志：%s）\n", #c, g_log); fails++; } else printf("通过：%s\n", #c); } while (0)
static void run(bool game, int rc_size) { g_game = game; g_rc_size = rc_size; g_ncalls = 0; g_log[0] = 0; s2a_tune_heap_for_game(); }
int main() {
    run(true, 1);
    CHECK(!called(M_CACHE_COUNT_MAX, 0));   // 与 scudo 释放大块竞态：store 把缓存清空后取空表尾，读 0x18
    CHECK(called(M_CACHE_SIZE_MAX, 0));
    CHECK(called(M_DECAY_TIME, -1));
    CHECK(strstr(g_log, "M_CACHE_SIZE_MAX=0 rc=1") != nullptr);
    CHECK(strstr(g_log, "【黄】") == nullptr);
    run(true, 0);
    CHECK(strstr(g_log, "M_CACHE_SIZE_MAX=0 rc=0") != nullptr);
    CHECK(strstr(g_log, "【黄】") != nullptr);
    run(false, 1);
    CHECK(g_ncalls == 0);
    return fails ? 1 : 0;
}
'''

with tempfile.TemporaryDirectory(prefix='s2a-heap-tune-') as tmp:
    tmp = Path(tmp)
    src = tmp / 'heap_tune.cpp'
    src.write_text(HARNESS.replace('FUNCTION', function))
    exe = tmp / 'heap_tune'
    subprocess.run([*shlex.split(os.environ.get('CXX', 'c++')), '-std=c++17', '-Wall', '-Wextra', '-Werror', str(src), '-o', str(exe)], check=True)
    result = subprocess.run([str(exe)], text=True, capture_output=True, timeout=30)
    print(result.stdout + result.stderr, end='')
    if result.returncode:
        raise SystemExit(f'heap_tune_test: rc={result.returncode}')
    print('heap_tune_test：通过')
