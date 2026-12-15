// 即时存档地址固定的测试替身：快照清单读取的强定义（顶掉 vawin_android.inc 的弱缺省），值从环境变量读，格式同 runtime/src/snapshot.c。
//   S2A_TEST_MAN_WIN = 「窗口」：十六进制 基址+长度；S2A_TEST_MAN_CA = 「命令记录区」：十进制 基址\t长度。没设回 -1。
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int s2a_snap_manifest_win(uint64_t *base, uint64_t *size) {
    const char *v = getenv("S2A_TEST_MAN_WIN"); char *e;
    if (!v) return -1;
    *base = strtoull(v, &e, 16); if (*e != '+') return -1;
    *size = strtoull(e + 1, NULL, 16); return *base && *size ? 0 : -1;
}

int s2a_snap_manifest_u64(const char *key, uint64_t *a, uint64_t *b) {
    const char *v = getenv("S2A_TEST_MAN_CA"); char *e;
    if (!v || strcmp(key, "命令记录区")) return -1;
    *a = strtoull(v, &e, 10); *b = *e == '\t' ? strtoull(e + 1, NULL, 10) : 0; return 0;
}
