// 安卓图形存档入口（android/native/nvn/nvn_snap_android.c）：S2A_SNAP_NO_GFX 恰好是 "1" 时跳过图形层（回 0，打红）；否则转给回放核 rp_snap_save / rp_snap_restore（这里的替身回 7）。
//   用法：snap_nogfx_test save|restore <期望返回值>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "direct/selection.h"
int nvn_snap_save(const char *dir);
int nvn_snap_restore(const char *dir);
int rp_snap_save(const char *dir) { (void)dir; return 7; }
int rp_snap_restore(const char *dir) { (void)dir; return 7; }
int rp_snap_grab(uint8_t **rgb, uint32_t *w, uint32_t *h, uint64_t wait_ns) { (void)wait_ns; *rgb = NULL; *w = *h = 0; return -1; }
int nvk_session_ready(void) { return 1; }
// T_GL=1：本局选的是 GL 直通，图形状态存不到，存 / 恢复都要拒（回 -1）
const struct s2a_direct_selection *s2a_direct_selection_current(void) {
    static struct s2a_direct_selection s; s.mode = 1; s.kind = getenv("T_GL") ? S2A_DIRECT_KIND_GL : 0; return &s; }
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    int rc = !strcmp(argv[1], "save") ? nvn_snap_save("/x") : nvn_snap_restore("/x");
    if (rc != atoi(argv[2])) { fprintf(stderr, "FAIL: %s 回 %d，期望 %s\n", argv[1], rc, argv[2]); return 1; }
    return 0;
}
