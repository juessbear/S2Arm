// 即时存档菜单状态位（runtime/src/snapshot.c 的 s2a_snap_menu_state）：位 0 记日志、位 1–2 关闭原因、位 3 给不给「回到这一刻」、位 4 正在存、位 5 有完整快照。
//   目录由 run_snap_engine.py 按用例造好；snapshot.c 其余符号用 --unresolved-symbols=ignore-all 放过（本用例只走菜单状态，不会调到）。
//   用法：snap_menu_state_test <目录> <期望值>；不一致回 1
#include <stdio.h>
#include <stdlib.h>

int s2a_snap_menu_state(const char *dir) __attribute__((weak));
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    if (!s2a_snap_menu_state) { fprintf(stderr, "FAIL 缺 s2a_snap_menu_state\n"); return 1; }
    int got = s2a_snap_menu_state(argv[1]), want = atoi(argv[2]);
    if (got != want) { fprintf(stderr, "FAIL 菜单状态 %d，期望 %d（目录 %s）\n", got, want, argv[1]); return 1; }
    return 0;
}
