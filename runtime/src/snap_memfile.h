// 即时存档页内容文件（mem2.bin / mem.bin）的读法：记录 = {地址, 长, 存盘长, 数据…} 连着排，地址 0 收尾。
//   逐条 pread、不整份映射：大游戏这个文件 3 GB 以上，低区最大连续空洞常只有 1–2 GB，整份 mmap 放不下（一款大型 3D 游戏真机 3.31 GB 对 1560 MB）
#pragma once
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define S2A_MEMFILE_BUF_CAP (64ull << 20)   // 全部读线程的压缩数据缓冲合计上限
typedef struct { uint64_t a, n, cl, o; } s2a_memrec;   // 地址、长、存盘长（== 长 = 没压）、数据在文件里的偏移
static int s2a_memfile_read(int fd, void *to, uint64_t n, uint64_t o) {
    for (uint64_t done = 0; done < n; ) { ssize_t r = pread(fd, (uint8_t *)to + done, (size_t)(n - done), (off_t)(o + done)); if (r <= 0) { if (r < 0 && errno == EINTR) continue; if (!r) errno = EIO; return -1; } done += (uint64_t)r; }
    return 0;
}
// 扫一遍记录头，不读数据。回 0 = 完整；失败回 -1 并写明哪里不对（err）。
//   头经窗口读：小记录（上一条存盘 < 64 KB）用 256 KB 窗口，一次读到几十个头；大记录只读 4 KB——头之后紧跟几 MB 数据，
//   为一个 24 字节的头读 256 KB 等于把文件读一小半（Mac 外置盘上 3689 条、1772 MB 的文件扫头 3.8 秒，盘忙时 36 秒）
#define S2A_MEMFILE_WIN (256u << 10)
#define S2A_MEMFILE_WIN_S (4u << 10)
static int s2a_memfile_index(int fd, s2a_memrec **out, int *nr, uint64_t *raw, uint64_t *maxcl, char *err, size_t en) {
    struct stat st; *out = NULL; *nr = 0; *raw = 0; *maxcl = 0;
    if (fstat(fd, &st)) { snprintf(err, en, "读不了文件大小（errno %d）", errno); return -1; }
    uint64_t off = 0, size = (uint64_t)st.st_size, wo = 0, wn = 0; int cap = 0, small = 0; uint8_t *win = malloc(S2A_MEMFILE_WIN); if (!win) { snprintf(err, en, "头窗口缓冲分配失败"); return -1; }
    while (off + 8 <= size) {
        uint64_t hd[3]; ssize_t hr;
        if (off < wo || off + sizeof hd > wo + wn) { size_t w = small ? S2A_MEMFILE_WIN : S2A_MEMFILE_WIN_S; ssize_t r = pread(fd, win, w, (off_t)off); wo = off; wn = r > 0 ? (uint64_t)r : 0; if (r < 0) { hr = -1; goto rd; } }
        hr = wn - (off - wo) < sizeof hd ? (ssize_t)(wn - (off - wo)) : (ssize_t)sizeof hd; if (hr > 0) memcpy(hd, win + (off - wo), (size_t)hr);
    rd:
        if (hr < 8) { snprintf(err, en, "第 %d 条记录头读不了（偏移 %llu，errno %d）", *nr, (unsigned long long)off, errno); goto bad; }
        if (!hd[0]) { free(win); return 0; }
        if (hr != (ssize_t)sizeof hd || hd[2] > hd[1] || hd[1] > UINT64_MAX - hd[0] || hd[2] > size - off - 24) { snprintf(err, en, "第 %d 条记录不完整（偏移 %llu，长 %llu / 存盘 %llu，文件 %llu）", *nr, (unsigned long long)off, (unsigned long long)hd[1], (unsigned long long)hd[2], (unsigned long long)size); goto bad; }
        if (*nr == cap) { int c = cap ? cap * 2 : 4096; s2a_memrec *t = realloc(*out, sizeof **out * (size_t)c); if (!t) { snprintf(err, en, "记录表分配失败（%d 条）", c); goto bad; } *out = t; cap = c; }
        (*out)[(*nr)++] = (s2a_memrec){hd[0], hd[1], hd[2], off + 24}; off += 24 + hd[2]; *raw += hd[1]; small = hd[2] < (64u << 10); if (hd[2] > *maxcl) *maxcl = hd[2];
    }
    free(win); return 0;
bad:
    free(win); free(*out); *out = NULL; *nr = 0; return -1;
}
// 读线程数：处理器数封顶 16，压缩数据缓冲（每线程 maxcl）合计不超过上限
static size_t s2a_memfile_workers(long ncpu, uint64_t maxcl) {
    size_t n = ncpu < 1 ? 1 : ncpu > 16 ? 16 : (size_t)ncpu; uint64_t lim = maxcl ? S2A_MEMFILE_BUF_CAP / maxcl : n;
    if (lim < 1) lim = 1;
    return n > lim ? (size_t)lim : n;
}
