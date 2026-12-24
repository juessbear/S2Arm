// 坏 gfx_codec.bin（graphics/nvn/gfx/nvn/nvn2_codec.c nvn2_snap_codec_restore）：编码格式、计数器号、两条缓冲环、上一帧缓冲号、图像的池号从文件读出后直接当下标用，
//   损坏时要回 -1、不越界。收进真源文件（要用它的表大小排文件），其余符号 --unresolved-symbols=ignore-all 放过；按 ASan 编。
//   用法：snap_codec_test <用例>
#include CODEC_SRC
#include <stdarg.h>
// 建解码器这条路要调到的宿主端点：只给不崩的替身（出帧线程停在条件变量上，不会真解码）
uint64_t nvn2_sev_attach(void *sev, int autoclear) { (void)sev; (void)autoclear; return 1; }
void nvn2_chat_video_register(void *size, void *init, void *fini, void *handle) { (void)size; (void)init; (void)fini; (void)handle; }
void s2a_event_signal(uint64_t ev) { (void)ev; }
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const char *c = argv[1]; static uint8_t guest[4096]; static struct { int r[2]; uint8_t rest[sizeof g_slot[0].want + sizeof g_slot[0].ev + 4]; } slot;
    uint64_t r[6] = {(uint64_t)(uintptr_t)guest, 0, 64, 64, 3, 0}; cvdec d; memset(&d, 0, sizeof d); d.last = -1; d.ring[0] = d.fill[0] = 1; d.rn = d.fn = 0; int want = -1;
    if (!strcmp(c, "ok")) want = 1;
    else if (!strcmp(c, "codec")) r[1] = 1000;
    else if (!strcmp(c, "counter")) r[4] = SP_COUNTERS;
    else if (!strcmp(c, "ring-head")) d.rh = -5;
    else if (!strcmp(c, "ring-count")) d.rn = CV_BUFS + 1;
    else if (!strcmp(c, "fill-entry")) { d.fn = 1; d.fill[0] = 1000000; }
    else if (!strcmp(c, "last")) { d.last = 1000000; }
    else if (strcmp(c, "pool")) return 2;
    FILE *f = tmpfile(); if (!f) return 2;
    fwrite(g_ctr, sizeof g_ctr, 1, f); for (int i = 0; i < SP_SLOTS; i++) fwrite(&slot, sizeof(int) * 2 + sizeof slot.rest, 1, f);
    uint32_t n = 1; fwrite(&n, 4, 1, f); fwrite(r, sizeof r, 1, f);
    fwrite(d.buf, sizeof d.buf, 1, f); fwrite(d.ring, sizeof d.ring, 1, f); fwrite(&d.rh, 4, 1, f); fwrite(&d.rn, 4, 1, f); fwrite(d.fill, sizeof d.fill, 1, f); fwrite(&d.fh, 4, 1, f); fwrite(&d.fn, 4, 1, f);
    fwrite(&d.started, 4, 1, f); fwrite(&d.gen, 4, 1, f); fwrite(&d.last, 4, 1, f); fwrite(&d.nsub, 8, 1, f);
    if (!strcmp(c, "pool")) { g_img_used[0] = 1; g_img[0].pool = CV_POOLS; }
    fwrite(g_img, sizeof g_img, 1, f); fwrite(g_img_used, sizeof g_img_used, 1, f); fwrite(&g_img_next, sizeof g_img_next, 1, f); fwrite(g_cvp, sizeof g_cvp, 1, f); rewind(f);
    int rc = nvn2_snap_codec_restore(f); fflush(NULL);
    if (rc != want) { fprintf(stderr, "FAIL %s：期望 %d → 实 %d\n", c, want, rc); _exit(1); }
    printf("PASS %s\n", c); fflush(stdout); _exit(0);   // 解码线程还等着，不走正常收尾
}
