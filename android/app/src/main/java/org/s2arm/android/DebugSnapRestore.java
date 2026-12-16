// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

/**
 * 即时存档恢复的调试入口：intent extra s2arm.debug_snap_restore=<存档目录绝对路径>。
 * MainActivity 在装载原生库之前把它写进进程环境变量 S2A_SNAP_RESTORE（run_common 读这个变量）。
 * 前缀 s2arm.debug_ 会被 DebugGate 剥掉，门没开时读不到；不含 Android 依赖，便于在 JVM 上单测。
 */
final class DebugSnapRestore {
    static final String EXTRA = "s2arm.debug_snap_restore";

    private DebugSnapRestore() {}

    /** 调试构建且 extra 是不含 ".." 路径段的绝对路径时回 extra，其余回 null。 */
    static String dir(boolean debugBuild, String extra) {
        if (!debugBuild || extra == null || !extra.startsWith("/")) return null;
        if (extra.contains("/../") || extra.endsWith("/..")) return null;
        return extra;
    }
}
