// 即时存档恢复忙标志（runtime/src/snapshot.c 的 s2a_snap_restore_busy）：s2a_snap_restore 从进入到返回期间回 1，其余回 0。
//   stop_game（android/native/bridge.cpp）靠它在恢复改写存档时不 _exit 截断存档。
//   空的 mem2.bin / nro.bin 能过 memfile_check；s2a_snap_nro_preload 由本文件替身提供（记下当时的忙标志、回 -1 让恢复在这里失败），
//   snapshot.c 其余符号用 --unresolved-symbols=ignore-all 放过（本用例走不到）。
//   用法：snap_restore_busy_test <临时目录>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int s2a_snap_restore_busy(void) __attribute__((weak));
int s2a_snap_restore(const char *dir);
static int g_seen = -1, g_called;
int s2a_snap_nro_preload(FILE *f) { (void)f; g_called++; g_seen = s2a_snap_restore_busy(); return -1; }

#define CHECK(c, m) do { if (!(c)) { fprintf(stderr, "FAIL %s\n", m); return 1; } } while (0)
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    if (!s2a_snap_restore_busy) { fprintf(stderr, "FAIL 缺 s2a_snap_restore_busy\n"); return 1; }
    char p[1024]; const char *d = argv[1];
    snprintf(p, sizeof p, "%s/mem2.bin", d); FILE *f = fopen(p, "wb"); if (!f) return 2; fclose(f);
    snprintf(p, sizeof p, "%s/nro.bin", d); f = fopen(p, "wb"); if (!f) return 2; fclose(f);
    CHECK(s2a_snap_restore_busy() == 0, "调用前忙标志不是 0");
    CHECK(s2a_snap_restore(d) == -1, "恢复应回 -1（替身让 nro 预装失败）");
    CHECK(g_called == 1, "nro 预装替身没被调到");
    CHECK(g_seen == 1, "恢复进行中忙标志不是 1");
    CHECK(s2a_snap_restore_busy() == 0, "恢复返回后忙标志不是 0");
    // 第二个用例：目录里没有 mem2.bin / mem.bin → memfile_check 失败，早退也要放掉标志
    snprintf(p, sizeof p, "%s/mem2.bin", d); remove(p);
    int called = g_called;
    CHECK(s2a_snap_restore(d) == -1, "缺页内容文件应回 -1");
    CHECK(g_called == called, "缺页内容文件时不该走到 nro 预装");
    CHECK(s2a_snap_restore_busy() == 0, "早退后忙标志不是 0");
    puts("PASS restore-busy");
    return 0;
}
