// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 即时存档的远端段（安卓、鸿蒙）：这两个平台没有远端机制（远端 = 别名区伸出宿主窗口的那段，runtime/src/far.c，只在苹果编），
//   但 snapshot.c 存 / 取快照时按固定段序读写 "far" 段。本文件给这三个符号的无远端实现：
//   - s2a_far_shadow_in_window：没有影子块，回 0；
//   - s2a_snap_far_save：写出与 far.c 在 g_dir == NULL（没开远端）时逐字节相同的 "far" 段（一条记录：字段 1 = 0、字段 2 = 0，没有页记录），
//     苹果与安卓的快照因此格式互通、同一份读取代码都认；
//   - s2a_snap_far_load：只认「lo / hi 都是 0、没有页记录」的段；快照里有远端页（苹果存的）本平台放不回去，打红、回 -1，不丢页成功。
// 读写格式照 far.c（snapfmt.h 的 sfw / sfr）。
#include "native.h"
#include "snapfmt.h"
#include <stdio.h>

int s2a_far_shadow_in_window(uint64_t *lo, uint64_t *hi) { (void)lo; (void)hi; return 0; }

int s2a_snap_far_save(FILE *f) {
    sfw w; sfw_sec(&w, f, "far", 1);
    sfw_rec(&w); sfw_u64(&w, 1, 0); sfw_u64(&w, 2, 0); sfw_end_rec(&w);
    LOG("即时存档：远端 没开（本平台没有远端机制），已给游戏的页 0 个");
    return sfw_end(&w);
}

int s2a_snap_far_load(FILE *f) {
    sfr r; int rc = sfr_sec(&r, f, "far", 1);
    if (rc || sfr_rec(&r) != 1) { LOG("【红】即时存档恢复：远端段读不了%s", rc == -2 ? "（格式比本版新）" : ""); sfr_done(&r); return -1; }
    uint64_t lo = sfr_u64(&r, 1, 0), hi = sfr_u64(&r, 2, 0);
    int t = lo || hi ? 1 : sfr_rec(&r);   // 范围为 0 时下一条必须是段尾（0）；还有记录 = 页记录，-1 = 坏
    sfr_done(&r);
    if (t) { LOG("【红】即时存档恢复：快照里有远端页，本平台没有远端机制"); return -1; }
    LOG("即时存档恢复：远端 没开（快照里也没有远端页）");
    return 0;
}
