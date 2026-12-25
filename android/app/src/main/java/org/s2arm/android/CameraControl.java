// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.StandardCopyOption;
import java.util.Locale;

/**
 * 视角操作方式（按款：右摇杆 / 滑动屏幕，加滑动灵敏度）：取值与存取，不碰 Android 接口（宿主单测直接跑）。
 * 值在私有目录 camera_control/&lt;程序号&gt;，一行 "swipe 150" 或 "stick 75"；没有这个文件 = 右摇杆、100%。
 */
final class CameraControl {
    static final int[] STEPS = {50, 75, 100, 150, 200};
    static final CameraControl DEFAULT = new CameraControl(false, 100);
    static final String DIR = "camera_control";

    final boolean swipe;
    final int sensitivity;   // 百分比；切回右摇杆时也留着

    CameraControl(boolean swipe, int sensitivity) {
        this.swipe = swipe;
        this.sensitivity = sensitivity;
    }

    String format() {
        return (swipe ? "swipe " : "stick ") + sensitivity + "\n";
    }

    /** 只认 format() 写出来的原样（灵敏度在五档上）；别的（空、半份、坏了）都当没设过。 */
    static CameraControl parse(String text) {
        for (int step : STEPS)
            for (CameraControl c : new CameraControl[] {new CameraControl(false, step), new CameraControl(true, step)})
                if (c.format().equals(text)) return c;
        return DEFAULT;
    }

    /** 这款的值放在哪；程序号不是 16 位十六进制 → null（不存、按缺省）。 */
    static File file(File privateRoot, String titleId) {
        if (privateRoot == null || titleId == null || !titleId.matches("[0-9A-Fa-f]{16}")) return null;
        return new File(new File(privateRoot, DIR), titleId.toUpperCase(Locale.ROOT));
    }

    static CameraControl read(File privateRoot, String titleId) {
        File f = file(privateRoot, titleId);
        if (f == null) return DEFAULT;
        try {
            if (!Files.isRegularFile(f.toPath(), LinkOption.NOFOLLOW_LINKS)) return DEFAULT;
            return parse(new String(Files.readAllBytes(f.toPath()), StandardCharsets.US_ASCII));
        } catch (IOException e) {
            return DEFAULT;
        }
    }

    /** 存这款的值；缺省值删文件（回到没设过）。先写临时文件再换名，不会读到半份。 */
    static void write(File privateRoot, String titleId, CameraControl value) throws IOException {
        File f = file(privateRoot, titleId);
        if (f == null) throw new IOException("bad title id: " + titleId);
        if (value.format().equals(DEFAULT.format())) {
            try {
                Files.deleteIfExists(f.toPath());
            } catch (NoSuchFileException ignored) {
                // 已经没有
            }
            return;
        }
        Files.createDirectories(f.getParentFile().toPath());
        File tmp = new File(f.getParentFile(), "." + f.getName() + ".tmp");
        Files.write(tmp.toPath(), value.format().getBytes(StandardCharsets.US_ASCII));
        try {
            Files.move(tmp.toPath(), f.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
        } catch (AtomicMoveNotSupportedException e) {
            Files.move(tmp.toPath(), f.toPath(), StandardCopyOption.REPLACE_EXISTING);
        }
    }
}
