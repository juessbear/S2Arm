// 即时存档读入端的坏输入（runtime/src/snapfmt.h sfr_rec / snap_lay_read、runtime/src/snap_memfile.h s2a_memfile_index）：
//   长度、个数、偏移都从文件读出，损坏的文件要回 -1，不能写 / 读出缓冲区。每例一个子进程，按 ASan 编：越界即中止、记红，其余照跑。
//   文件字节由本文件手写（格式见 snapfmt.h 的 sfw），不经被测的写端；期望值手算。
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../src/snapfmt.h"
#include "../src/snap_memfile.h"

snap_conv *s2a_snap_conv_get(const char *name) { (void)name; return NULL; }
#define NEED(c, ...) do { if (!(c)) { printf("  不符："); printf(__VA_ARGS__); printf("\n"); return 1; } } while (0)
static void put(FILE *f, const void *p, size_t n) { if (n && fwrite(p, 1, n, f) != n) abort(); }
static void u8(FILE *f, uint8_t v) { put(f, &v, 1); }
static void u16(FILE *f, uint16_t v) { put(f, &v, 2); }
static void u32(FILE *f, uint32_t v) { put(f, &v, 4); }
static void u64(FILE *f, uint64_t v) { put(f, &v, 8); }
static void fill(FILE *f, size_t n) { static uint8_t z[1 << 16]; memset(z, 0x5A, sizeof z); while (n) { size_t k = n < sizeof z ? n : sizeof z; put(f, z, k); n -= k; } }
static FILE *tmp(void) { FILE *f = tmpfile(); if (!f) abort(); return f; }

// 一条记录：第一个字段长 a（内容齐），第二个字段声明长 b、后面只跟 tail 字节。回 sfr_rec 的返回值，cap = 读完时缓冲多大
static int rec2(uint32_t a, uint32_t b, size_t tail, uint32_t *cap) {
    FILE *f = tmp(); u8(f, 'R'); u32(f, 2); u16(f, 1); u32(f, a); fill(f, a); u16(f, 2); u32(f, b); fill(f, tail); rewind(f);
    sfr r; memset(&r, 0, sizeof r); r.f = f; int rc = sfr_rec(&r); *cap = r.cap; sfr_done(&r); fclose(f); return rc;
}
static int t_wrap_small(void) {   // 16 + 0xFFFFFFF8 按 32 位算 = 8，小于已有缓冲：旧代码不扩容、直接按 0xFFFFFFF8 字节读进来
    uint32_t cap; int rc = rec2(16, 0xFFFFFFF8u, 8192, &cap); NEED(rc == -1, "回绕到小值：期望 -1 → 真结果 %d", rc); return 0;
}
static int t_wrap_double(void) {   // 16 + 0x7FFFFFF0 = 0x80000000，乘 2 回绕到 0，加 256 = 256：旧代码把缓冲改成 256 字节再读
    uint32_t cap; int rc = rec2(16, 0x7FFFFFF0u, 8192, &cap); NEED(rc == -1, "乘 2 回绕：期望 -1 → 真结果 %d", rc); return 0;
}
static int t_cap_exact(void) {   // 总长刚好等于上限：过检查、扩容，然后因文件短回 -1（缓冲已扩到装得下）；多 1 字节：不扩容就回 -1
    uint32_t cap; int rc = rec2(16, 0x7FFFFF7Fu - 16, 64, &cap); NEED(rc == -1 && cap >= 0x7FFFFF7Fu, "等于上限：期望 -1 且缓冲 ≥ 0x7fffff7f → 真结果 %d、%#x", rc, cap);
    rc = rec2(16, 0x7FFFFF80u - 16, 64, &cap); NEED(rc == -1 && cap == 16 * 2 + 256, "上限加 1：期望 -1 且缓冲停在 288 → 真结果 %d、%u", rc, cap); return 0;
}
static int t_big_ok(void) {   // 合法大记录：64 MB 一个字段，前后各一个小字段，逐字节对
    enum { BIG = 64 << 20 }; FILE *f = tmp(); u8(f, 'R'); u32(f, 3); u16(f, 1); u32(f, 8); u64(f, 0x1122334455667788ull); u16(f, 2); u32(f, BIG); fill(f, BIG); u16(f, 3); u32(f, 4); u32(f, 77); u8(f, 'E'); rewind(f);
    sfr r; memset(&r, 0, sizeof r); r.f = f; int rc = sfr_rec(&r); uint32_t n = 0; const uint8_t *p = rc == 1 ? sfr_get(&r, 2, &n) : NULL;
    int same = p && n == BIG; for (uint32_t i = 0; same && i < BIG; i++) same = p[i] == 0x5A;
    NEED(rc == 1 && same && sfr_u64(&r, 1, 0) == 0x1122334455667788ull && sfr_u64(&r, 3, 0) == 77 && sfr_rec(&r) == 0, "64 MB 合法记录：期望 读到且内容相同 → 真结果 %d、长 %u", rc, n);
    sfr_done(&r); fclose(f); return 0;
}
static int lay(uint32_t size, uint8_t kind, uint32_t off, uint32_t len) {   // 一条布局、一个字段
    FILE *f = tmp(); u16(f, 1); put(f, "t", 1); u32(f, size); u8(f, 0); u32(f, 1); u8(f, kind); u32(f, off); u32(f, len); u8(f, 1); put(f, "a", 1); u8(f, 1); put(f, "b", 1); rewind(f);
    char nm[8]; snap_lay L; int rc = snap_lay_read(f, nm, sizeof nm, &L); snap_lay_free(&L); fclose(f); return rc;
}
static int t_layout(void) {   // 字段要落在结构里（写端 sl_finish 的自查同一条）；浮点只有 4 / 8 字节，非原样段不能零长
    static const struct { uint32_t size; uint8_t kind; uint32_t off, len; int want; const char *what; } T[] = {
        {16, SL_UINT, 8, 8, 1, "贴着结构尾"}, {16, SL_RAW, 16, 0, 1, "尾部零长原样段"}, {16, SL_UINT, 12, 8, -1, "伸出结构尾"}, {16, SL_UINT, 0xFFFFFFF8u, 8, -1, "偏移加长度回绕"},
        {16, SL_RAW, 0, 17, -1, "比结构长"}, {16, SL_FLT, 0, 2, -1, "2 字节浮点"}, {16, SL_UINT, 0, 0, -1, "零长整数"} };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) { int rc = lay(T[i].size, T[i].kind, T[i].off, T[i].len); NEED(rc == T[i].want, "布局 %s：期望 %d → 真结果 %d", T[i].what, T[i].want, rc); }
    return 0;
}
static int t_memfile(void) {   // 页内容记录：地址 + 原长回绕的拒绝；正常一条照收
    for (int bad = 0; bad < 2; bad++) {
        FILE *f = tmp(); u64(f, bad ? 0xFFFFFFFFFFFFF000ull : 0x10000); u64(f, 0x4000); u64(f, 4); u32(f, 0); u64(f, 0); fflush(f);
        s2a_memrec *v; int n; uint64_t raw, mc; char err[256] = ""; int rc = s2a_memfile_index(fileno(f), &v, &n, &raw, &mc, err, sizeof err);
        NEED(rc == (bad ? -1 : 0) && n == (bad ? 0 : 1), "页内容记录 %s：期望 %d → 真结果 %d（%d 条，%s）", bad ? "回绕" : "正常", bad ? -1 : 0, rc, n, err); free(v); fclose(f);
    }
    return 0;
}
static int t_left(void) {   // 个数 × 每项字节 ≤ 文件剩下的字节；查完读位置不动
    FILE *f = tmp(); fill(f, 100); if (fseek(f, 20, SEEK_SET)) abort();
    NEED(sf_left(f, 10, 8) && !sf_left(f, 11, 8) && !sf_left(f, 0x2000000000000001ull, 8) && sf_left(f, 0, 8) && ftell(f) == 20, "剩 80 字节：期望 10 项 × 8 收、11 项与乘法回绕的拒、位置仍 20 → 真结果 %d %d %d %d 位置 %ld",
         sf_left(f, 10, 8), sf_left(f, 11, 8), sf_left(f, 0x2000000000000001ull, 8), sf_left(f, 0, 8), ftell(f));
    fclose(f); return 0;
}
int main(void) {
    static const struct { const char *name; int (*fn)(void); } T[] = { {"长度回绕到小值", t_wrap_small}, {"乘 2 回绕", t_wrap_double}, {"刚好等于上限", t_cap_exact}, {"合法大记录", t_big_ok},
        {"布局字段越界", t_layout}, {"页内容记录地址回绕", t_memfile}, {"剩余字节核个数", t_left} };
    int bad = 0; setvbuf(stdout, NULL, _IONBF, 0);
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        pid_t p = fork(); if (p < 0) return 2; if (!p) _exit(T[i].fn());
        int st = 0; if (waitpid(p, &st, 0) != p) return 2;
        int ok = WIFEXITED(st) && !WEXITSTATUS(st); bad += !ok; printf("%s %s%s\n", ok ? "✓" : "✗", T[i].name, ok ? "" : WIFEXITED(st) && WEXITSTATUS(st) == 1 ? "" : "（子进程中止：越界）");
    }
    printf("t_snap_badrec：%zu 例，%d 例红\n", sizeof T / sizeof T[0], bad); return bad != 0;
}
