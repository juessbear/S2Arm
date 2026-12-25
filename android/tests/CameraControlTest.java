// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/** Plain Java checks for the per-title camera control choice (right stick / swipe, sensitivity). */
public final class CameraControlTest {
    private static int failures, checks;

    private static void check(boolean ok, String what) {
        checks++;
        if (!ok) { System.err.println("FAILED: " + what); failures++; }
    }

    private static boolean is(CameraControl c, boolean swipe, int sensitivity) {
        return c.swipe == swipe && c.sensitivity == sensitivity;
    }

    public static void main(String[] args) throws Exception {
        check(is(CameraControl.DEFAULT, false, 100), "default: right stick, 100%");
        check(java.util.Arrays.equals(CameraControl.STEPS, new int[] {50, 75, 100, 150, 200}), "five steps");

        check(new CameraControl(true, 150).format().equals("swipe 150\n"), "format swipe");
        check(new CameraControl(false, 75).format().equals("stick 75\n"), "format stick");
        check(is(CameraControl.parse("swipe 150\n"), true, 150), "parse reads swipe back");
        check(is(CameraControl.parse("stick 75\n"), false, 75), "parse reads stick back");
        for (String bad : new String[] {null, "", "swipe", "swipe 120", "swipe 120\n", "swipe 1e2", "touch 100",
                "swipe 100 x", "swipe 150", "swipe 150\n\n"})
            check(CameraControl.parse(bad) == CameraControl.DEFAULT, "default for " + bad);

        File root = Files.createTempDirectory("camera-control").toFile();
        String id = "0100000000010000";
        File file = CameraControl.file(root, id);
        check(file.equals(new File(new File(root, "camera_control"), id)), "one file per title");
        check(CameraControl.read(root, id) == CameraControl.DEFAULT, "no file: default");
        CameraControl.write(root, id, new CameraControl(true, 150));
        check(is(CameraControl.read(root, id), true, 150), "written value reads back");
        check(CameraControl.read(root, "0100000000020000") == CameraControl.DEFAULT, "another title is untouched");
        CameraControl.write(root, id, new CameraControl(false, 75));
        check(is(CameraControl.read(root, id), false, 75), "stick with a changed sensitivity is kept");
        String[] left = file.getParentFile().list();
        check(left.length == 1 && left[0].equals(id), "no temporary file left behind");
        Files.write(file.toPath(), "swi".getBytes(StandardCharsets.US_ASCII));
        check(CameraControl.read(root, id) == CameraControl.DEFAULT, "half-written file: default");
        CameraControl.write(root, id, CameraControl.DEFAULT);
        check(!file.exists(), "writing the default removes the file");
        CameraControl.write(root, id, CameraControl.DEFAULT);
        check(!file.exists(), "removing twice is fine");

        for (String bad : new String[] {"../x", null}) {
            check(CameraControl.file(root, bad) == null, "no file for title " + bad);
            check(CameraControl.read(root, bad) == CameraControl.DEFAULT, "default for title " + bad);
            boolean threw = false;
            try { CameraControl.write(root, bad, new CameraControl(true, 100)); } catch (IOException expected) { threw = true; }
            check(threw, "write refuses title " + bad);
        }

        System.out.println(failures == 0 ? "CameraControl: " + checks + " checks, ok" : "CameraControl: " + failures + " of " + checks + " failed");
        System.exit(failures == 0 ? 0 : 1);
    }
}
