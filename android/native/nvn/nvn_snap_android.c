// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 安卓即时存档的图形层占位（阶段 4 换成真实现）。runtime/src/snapshot.c 存档 / 恢复时弱引用 nvn_snap_save / nvn_snap_restore；
//   安卓的图形层（nvk 回放层）还没有存 / 取实时状态的实现，这里不假装成功：存、恢复都失败并打红。
//   只有调试环境变量 S2A_SNAP_NO_GFX 恰好是 "1" 时跳过图形层（回 0，同样打红：这份快照恢复后画面不对），用来先量引擎其余层。
// 其余弱引用（nvn_be_drain / nvn_snap_thumb / nvn_snap_grab / nvn_snap_guest_nvmaps / nvn_snap_redump）不在这里给：snapshot.c 调它们之前都判了空。
#include "native.h"
#include <stdlib.h>
#include <string.h>

static int no_gfx(void) { const char *v = getenv("S2A_SNAP_NO_GFX"); return v && !strcmp(v, "1"); }

int nvn_snap_save(const char *dir) {
    (void)dir;
    if (no_gfx()) { LOG("【红】即时存档：安卓图形存档未接（阶段 4），按调试开关 S2A_SNAP_NO_GFX 跳过图形层；这份快照恢复后画面不对"); return 0; }
    LOG("【红】即时存档：安卓图形存档未接（阶段 4），不存");
    return -1;
}

int nvn_snap_restore(const char *dir) {
    (void)dir;
    if (no_gfx()) { LOG("【红】即时存档恢复：安卓图形存档未接（阶段 4），按调试开关 S2A_SNAP_NO_GFX 跳过图形层；恢复后画面不对"); return 0; }
    LOG("【红】即时存档恢复：安卓图形存档未接（阶段 4），不恢复");
    return -1;
}
