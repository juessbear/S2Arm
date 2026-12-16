// 调试定时存档（runtime/src/snapshot.c 的 s2a_snap_timer_arm）：开关关时不起定时线程；开关开时一个进程最多起一个。
//   用链接器 --wrap=pthread_create 计数（不真起线程）；snapshot.c 其余符号用 --unresolved-symbols=ignore-all 放过（本用例只走 timer_arm，不会调到）。
//   用法：snap_timer_test <early|late> <期望起线程次数>
//   early = 环境变量进程启动时就有（构造函数那次就读到，苹果的走法）；late = main 里才设（安卓：s2arm.debug_env 在库装载之后才写进环境），再调两次 arm
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void s2a_snap_timer_arm(void);
static int g_created;
int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *arg) { (void)t; (void)a; (void)f; (void)arg; g_created++; return 0; }
int __wrap_pthread_detach(pthread_t t) { (void)t; return 0; }

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    if (!strcmp(argv[1], "late")) { setenv("S2A_SNAP_AT", "1", 1); if (!getenv("S2A_TEST_NO_DIR")) setenv("S2A_SNAP_DIR", "/tmp/s2a-snap-timer-test-unused", 1); }
    s2a_snap_timer_arm(); s2a_snap_timer_arm();
    int want = atoi(argv[2]);
    if (g_created != want) { fprintf(stderr, "FAIL: 起了 %d 个定时线程，期望 %d\n", g_created, want); return 1; }
    return 0;
}
