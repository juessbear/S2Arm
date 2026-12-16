// 安卓图形存档占位（android/native/nvn/nvn_snap_android.c）：未接时存 / 恢复都失败并打红；只有 S2A_SNAP_NO_GFX 恰好是 "1" 才跳过图形层（回 0，同样打红）。
//   用法：snap_nogfx_test save|restore <期望返回值>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int nvn_snap_save(const char *dir);
int nvn_snap_restore(const char *dir);
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    int rc = !strcmp(argv[1], "save") ? nvn_snap_save("/x") : nvn_snap_restore("/x");
    if (rc != atoi(argv[2])) { fprintf(stderr, "FAIL: %s 回 %d，期望 %s\n", argv[1], rc, argv[2]); return 1; }
    return 0;
}
