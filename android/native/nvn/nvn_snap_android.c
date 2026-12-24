// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 安卓即时存档的图形层入口：runtime/src/snapshot.c 弱引用 nvn_snap_save / nvn_snap_restore / nvn_snap_grab / nvn_snap_thumb，这里转给回放核（graphics/nvn/replay/rp_snap.inc）。
//   调试环境变量 S2A_SNAP_NO_GFX 恰好是 "1" 时跳过图形层（回 0，打红：这份快照恢复后画面不对），用来先量引擎其余层。
//   截图：nvn_snap_grab 取下一次出图的整张画面写 PNG（zlib），nvn_snap_thumb 用同一份像素出 cover-fit 缩略图（苹果 nvn_snap.inc 同名两个函数的安卓版）。
// 其余弱引用（nvn_snap_guest_nvmaps / nvn_snap_redump）不在这里给：snapshot.c 调它们之前都判了空。nvn_be_drain 由回放核 rp_entry.c 给。
#include "native.h"
#include "direct/selection.h"
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

int rp_snap_save(const char *dir);      // graphics/nvn/replay/rp_snap.inc
int rp_snap_restore(const char *dir);   // 同上
int rp_snap_grab(uint8_t **rgb, uint32_t *w, uint32_t *h, uint64_t wait_ns);   // 同上：等下一次出图交来每像素 3 字节 RGB
// 弱引用 nvk_session_ready（android/native/gfx_plat/nvk_session.c；正常起局由服务启动时的 DirectSession.Activate() 打开，在恢复之前）
int nvk_session_ready(void) __attribute__((weak));

static int no_gfx(void) { const char *v = getenv("S2A_SNAP_NO_GFX"); return v && !strcmp(v, "1"); }

// GL 直通（S2A_DIRECT_KIND_GL）的贴图 / 上下文在宿主 GLES 驱动里，回放核存不到：存下来的恢复后画面不对。拒存 / 拒恢复并说明原因
const struct s2a_direct_selection *s2a_direct_selection_current(void) __attribute__((weak));   // 只链本文件的单测没有它
static int gl_session(const char *what) {
    const struct s2a_direct_selection *sel = s2a_direct_selection_current ? s2a_direct_selection_current() : NULL;
    if (!sel || sel->mode != 1 || sel->kind != S2A_DIRECT_KIND_GL) return 0;
    LOG("【红】%s：这款是 OpenGL 游戏（GL 直通），图形状态在系统 GLES 驱动里、还不支持即时存档", what); return 1;
}

int nvn_snap_save(const char *dir) {
    if (no_gfx()) { LOG("【红】即时存档：按调试开关 S2A_SNAP_NO_GFX 跳过图形层；这份快照恢复后画面不对"); return 0; }
    if (gl_session("即时存档")) return -1;
    return rp_snap_save(dir);
}

int nvn_snap_restore(const char *dir) {
    if (no_gfx()) { LOG("【红】即时存档恢复：按调试开关 S2A_SNAP_NO_GFX 跳过图形层；恢复后画面不对"); return 0; }
    if (gl_session("即时存档恢复")) return -1;
    if (!nvk_session_ready || !nvk_session_ready()) { LOG("【红】即时存档恢复：恢复时图形会话没开，图形状态载不回"); return -1; }
    return rp_snap_restore(dir);
}

// PNG：8 位 RGB（颜色类型 2），每行滤波 0，IDAT 一块（compress2 级别 6），CRC 用 zlib 的 crc32（覆盖类型 + 内容）
static int png_chunk(FILE *f, const char *typ, const uint8_t *data, uint32_t n) {
    const uint8_t len[4] = {(uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
    uLong crc = crc32(crc32(0L, Z_NULL, 0), (const Bytef *)typ, 4); if (n) crc = crc32(crc, data, n);
    const uint8_t c[4] = {(uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8), (uint8_t)crc};
    return fwrite(len, 4, 1, f) == 1 && fwrite(typ, 4, 1, f) == 1 && (!n || fwrite(data, n, 1, f) == 1) && fwrite(c, 4, 1, f) == 1 ? 0 : -1;
}
static int snap_png_write(const char *path, const uint8_t *rgb, uint32_t w, uint32_t h) {
    const size_t stride = (size_t)w * 3 + 1, rawn = stride * h; uLongf zn = compressBound((uLong)rawn);
    uint8_t *raw = malloc(rawn), *z = malloc(zn); int e = !raw || !z;
    for (uint32_t y = 0; !e && y < h; y++) { uint8_t *row = raw + y * stride; row[0] = 0; memcpy(row + 1, rgb + (size_t)y * w * 3, (size_t)w * 3); }
    if (!e) e = compress2(z, &zn, raw, (uLong)rawn, 6) != Z_OK;
    FILE *f = e ? NULL : fopen(path, "wb");
    if (!f) e = 1;
    else {
        static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
        const uint8_t ihdr[13] = {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w, (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h, 8, 2, 0, 0, 0};
        e = fwrite(sig, 8, 1, f) != 1 || png_chunk(f, "IHDR", ihdr, 13) || png_chunk(f, "IDAT", z, (uint32_t)zn) || png_chunk(f, "IEND", NULL, 0);
        if (fclose(f)) e = 1;
    }
    free(raw); free(z);
    return e ? -1 : 0;
}

// 上一次截图（路径 + 像素）：nvn_snap_thumb 只认这一张，不回读 PNG
//   g_grab_mu 管这四样：恢复后 grab_thread（snapshot.c）按秒截 b_after_*.png 时玩家可以存档，存档线程的 nvn_snap_grab / nvn_snap_thumb 与它并发；
//   不上锁时缩略图正缩放旧像素，另一边截完把它 free 掉
static pthread_mutex_t g_grab_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_grab_path[2048]; static uint8_t *g_grab_rgb; static uint32_t g_grab_w, g_grab_h;

// 取下一次出图写 PNG。每次等 3 秒、最多 3 次（同苹果 nvn_snap_grab：兜出图停住的局）。0 = 写好了
int nvn_snap_grab(const char *path) {
    for (int attempt = 1; attempt <= 3; attempt++) {
        uint8_t *rgb = NULL; uint32_t w = 0, h = 0;
        if (rp_snap_grab(&rgb, &w, &h, 3000000000ull)) continue;
        if (snap_png_write(path, rgb, w, h)) { free(rgb); LOG("【红】即时存档：截图 %s 写不进去", path); return -1; }
        pthread_mutex_lock(&g_grab_mu);
        free(g_grab_rgb); g_grab_rgb = rgb; g_grab_w = w; g_grab_h = h; snprintf(g_grab_path, sizeof g_grab_path, "%s", path);
        pthread_mutex_unlock(&g_grab_mu);
        LOG("即时存档：截图 %s %ux%u（第 %d 次请求）", path, w, h, attempt);
        return 0;
    }
    LOG("【红】即时存档：截图 %s 请求 3 次都没取到（原因见上面几行），这份快照不带画面", path);
    return -1;
}

// 盖满 w×h：取大的缩放比，多出的一边居中裁掉（同苹果 nvn_snap_thumb）；每个输出像素取它覆盖的源像素块的平均（放大时块不足 1 像素取 1 个）
// 输出第 i 格（缩放后坐标 [i + o, i + 1 + o)）覆盖的源下标 [*a, *b)，夹进 [0, n)，至少 1 个
static void snap_span(int i, double o, double k, uint32_t n, int *a, int *b) {
    const double lo = (i + o) / k + 1e-9, hi = (i + 1 + o) / k - 1e-9;
    int x0 = lo > 0 ? (int)lo : 0, x1 = (int)hi; if (x1 < hi) x1++;   // 下取整 / 上取整
    if (x1 > (int)n) x1 = (int)n;
    if (x0 > (int)n - 1) x0 = (int)n - 1;
    if (x1 <= x0) x1 = x0 + 1;
    *a = x0; *b = x1;
}
static void snap_thumb_scale(const uint8_t *src, uint32_t sw, uint32_t sh, uint8_t *dst, int w, int h) {
    const double kx = (double)w / sw, ky = (double)h / sh, k = kx > ky ? kx : ky, ox = (sw * k - w) / 2, oy = (sh * k - h) / 2;
    for (int y = 0; y < h; y++) {
        int y0, y1; snap_span(y, oy, k, sh, &y0, &y1);
        for (int x = 0; x < w; x++) {
            int x0, x1; snap_span(x, ox, k, sw, &x0, &x1);
            uint64_t s[3] = {0, 0, 0};
            for (int yy = y0; yy < y1; yy++) for (int xx = x0; xx < x1; xx++) for (int c = 0; c < 3; c++) s[c] += src[((size_t)yy * sw + (size_t)xx) * 3 + (size_t)c];
            const uint64_t n = (uint64_t)(y1 - y0) * (uint64_t)(x1 - x0);
            for (int c = 0; c < 3; c++) dst[((size_t)y * (size_t)w + (size_t)x) * 3 + (size_t)c] = (uint8_t)((s[c] + n / 2) / n);
        }
    }
}

// 缩略图：src 必须是上一次 nvn_snap_grab 写的那张（像素留在内存里，不回读 PNG）。0 = 写好了
static int snap_thumb_locked(const char *src, const char *dst, int w, int h) {
    if (!g_grab_path[0] || strcmp(src, g_grab_path)) { LOG("【红】即时存档：缩略图的源 %s 不是上一次截图（%s），不出缩略图", src, g_grab_path[0] ? g_grab_path : "还没截过"); return -1; }
    if (w <= 0 || h <= 0 || !g_grab_w || !g_grab_h) { LOG("【红】即时存档：缩略图尺寸 %d×%d / 截图 %ux%u 不对，不出缩略图", w, h, g_grab_w, g_grab_h); return -1; }
    uint8_t *t = malloc((size_t)w * (size_t)h * 3);
    if (!t) { LOG("【红】即时存档：缩略图缓冲分配不了"); return -1; }
    snap_thumb_scale(g_grab_rgb, g_grab_w, g_grab_h, t, w, h);
    const int e = snap_png_write(dst, t, (uint32_t)w, (uint32_t)h); free(t);
    if (e) { LOG("【红】即时存档：缩略图 %s 写不进去", dst); return -1; }
    LOG("即时存档：缩略图 %d×%d 存到 %s", w, h, dst);
    return 0;
}
int nvn_snap_thumb(const char *src, const char *dst, int w, int h) {
    pthread_mutex_lock(&g_grab_mu); const int r = snap_thumb_locked(src, dst, w, h); pthread_mutex_unlock(&g_grab_mu);
    return r;
}
