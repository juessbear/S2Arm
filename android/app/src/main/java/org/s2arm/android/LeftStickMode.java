// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.LinkOption;

/**
 * 左摇杆方式（按款：固定 / 按下出现）的存取，不碰 Android 接口（宿主单测直接跑）。
 * 私有目录里有空文件 left_stick/&lt;程序号&gt; = 按下出现，没有 = 固定；没有内容，不会读到半份。
 */
final class LeftStickMode {
    static final String DIR = "left_stick";

    /** 这款的标记放在哪；程序号无效 → null（校验与 CameraControl 同一处）。 */
    static File file(File privateRoot, String titleId) {
        File camera = CameraControl.file(privateRoot, titleId);
        return camera == null ? null : new File(new File(privateRoot, DIR), camera.getName());
    }

    /** true = 按下出现。 */
    static boolean read(File privateRoot, String titleId) {
        File f = file(privateRoot, titleId);
        return f != null && Files.isRegularFile(f.toPath(), LinkOption.NOFOLLOW_LINKS);
    }

    static void write(File privateRoot, String titleId, boolean follow) throws IOException {
        File f = file(privateRoot, titleId);
        if (f == null) throw new IOException("bad title id: " + titleId);
        if (!follow) {
            Files.deleteIfExists(f.toPath());
        } else if (!read(privateRoot, titleId)) {
            Files.createDirectories(f.getParentFile().toPath());
            Files.createFile(f.toPath());   // 同名目录 / 链接在这里报错，不当成存好了
        }
    }
}
