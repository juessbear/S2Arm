// 安卓即时存档入口（android/native/nvn/nvn_snap_android.c）的截图 PNG / 缩略图 / 恢复前查图形会话：直接收进源文件测（截图与缩放的 CPU 部分是 static），
//   回放核的 rp_snap_*、nvk_session_ready 由这里给替身。PNG 内容由 run_snap_engine.py 按 PNG 规范解开核对（不经被测实现）。
//   用法：snap_png_test png-write <路径> | png-thumb <整帧> <缩略图> | png-thumb-tall <整帧> <缩略图> | png-thumb-wrong-src <整帧> <别的路径> <缩略图> | restore-no-session
#include "../../native/nvn/nvn_snap_android.c"
static uint8_t g_img[8 * 4 * 3]; static uint32_t g_iw, g_ih;
int rp_snap_grab(uint8_t **rgb, uint32_t *w, uint32_t *h, uint64_t wait_ns) {
    (void)wait_ns; *rgb = malloc((size_t)g_iw * g_ih * 3); if (!*rgb) return -1;
    memcpy(*rgb, g_img, (size_t)g_iw * g_ih * 3); *w = g_iw; *h = g_ih; return 0;
}
int rp_snap_save(const char *dir) { (void)dir; return 7; }
int rp_snap_restore(const char *dir) { (void)dir; return 7; }
static int g_ready = 1;
int nvk_session_ready(void) { return g_ready; }
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const char *c = argv[1];
    if (!strcmp(c, "png-write") && argc == 3) {   // 3×2，第 i 字节 = i × 13 + 5
        g_iw = 3; g_ih = 2; for (int i = 0; i < 18; i++) g_img[i] = (uint8_t)(i * 13 + 5);
        return nvn_snap_grab(argv[2]) ? 1 : 0;
    }
    if ((!strcmp(c, "png-thumb") && argc == 4) || (!strcmp(c, "png-thumb-wrong-src") && argc == 5)) {   // 8×4：左半 (200,0,0)，右半 (0,0,100)
        g_iw = 8; g_ih = 4;
        for (uint32_t y = 0; y < 4; y++) for (uint32_t x = 0; x < 8; x++) { uint8_t *p = g_img + (y * 8 + x) * 3; p[0] = x < 4 ? 200 : 0; p[1] = 0; p[2] = x < 4 ? 0 : 100; }
        if (nvn_snap_grab(argv[2])) return 1;
        if (argc == 4) return nvn_snap_thumb(argv[2], argv[3], 4, 4) ? 1 : 0;
        return nvn_snap_thumb(argv[3], argv[4], 4, 4) == -1 ? 0 : 1;
    }
    if (!strcmp(c, "png-thumb-tall") && argc == 4) {   // 4×8：第 0–1 行 (200,0,0)、第 2–5 行 (0,150,0)、第 6–7 行 (0,0,100)
        g_iw = 4; g_ih = 8;
        for (uint32_t y = 0; y < 8; y++) for (uint32_t x = 0; x < 4; x++) { uint8_t *p = g_img + (y * 4 + x) * 3; p[0] = y < 2 ? 200 : 0; p[1] = y >= 2 && y < 6 ? 150 : 0; p[2] = y >= 6 ? 100 : 0; }
        if (nvn_snap_grab(argv[2])) return 1;
        return nvn_snap_thumb(argv[2], argv[3], 4, 4) ? 1 : 0;
    }
    if (!strcmp(c, "restore-no-session")) { g_ready = 0; return nvn_snap_restore("/x") == -1 ? 0 : 1; }
    return 2;
}
