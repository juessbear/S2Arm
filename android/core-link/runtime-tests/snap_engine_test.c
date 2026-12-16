// 即时存档开关（runtime/src/snapsw.c）：安卓按 debug.s2a.snap（宿主单测读 S2A_TEST_SNAP_PROP）决定能存，只认 "1"；鸿蒙恒关。
//   每个用例由 run_snap_engine.py 起新进程（snap_sw 缓存结果），环境变量决定开关 / 恢复局。
#include <stdio.h>
#include <string.h>

int s2a_snap_saving(void);
int s2a_snap_logging(void);
int s2a_snap_mode(void);
int s2a_snap_save_gate(void);

static int g_fail;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

int main(int argc, char **argv) {
    const char *c = argc > 1 ? argv[1] : "";
    if (!strcmp(c, "off-unset")) {
        CHECK(s2a_snap_saving() == 0); CHECK(s2a_snap_logging() == 0); CHECK(s2a_snap_mode() == 0);
    } else if (!strcmp(c, "off-values") || !strcmp(c, "ohos-off")) {
        CHECK(s2a_snap_saving() == 0); CHECK(s2a_snap_logging() == 0);
    } else if (!strcmp(c, "on")) {
        CHECK(s2a_snap_saving() == 1); CHECK(s2a_snap_logging() == 1); CHECK(s2a_snap_save_gate() == 0);
    } else if (!strcmp(c, "restore-only")) {
        CHECK(s2a_snap_saving() == 0); CHECK(s2a_snap_mode() == 1);
    } else { fprintf(stderr, "未知用例 %s\n", c); return 2; }
    return g_fail;
}
