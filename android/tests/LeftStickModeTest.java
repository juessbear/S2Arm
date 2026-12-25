// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;

/** Plain Java checks for the per-title left stick choice (fixed / appears on touch). */
public final class LeftStickModeTest {
    private static int failures, checks;

    private static void check(boolean ok, String what) {
        checks++;
        if (!ok) { System.err.println("FAILED: " + what); failures++; }
    }

    public static void main(String[] args) throws Exception {
        File root = Files.createTempDirectory("left-stick").toFile();
        String id = "01000000000100ab", other = "0100000000020000";
        File file = new File(new File(root, "left_stick"), "01000000000100AB");
        check(file.equals(LeftStickMode.file(root, id)), "one file per title, upper case");
        check(!LeftStickMode.read(root, id), "no file: fixed");
        LeftStickMode.write(root, id, false);
        check(!LeftStickMode.read(root, id), "writing fixed before anything was saved is fine");
        LeftStickMode.write(root, id, true);
        check(file.isFile() && LeftStickMode.read(root, id), "appears on touch reads back");
        check(!LeftStickMode.read(root, other), "another title is untouched");
        LeftStickMode.write(root, id, true);
        check(LeftStickMode.read(root, id), "writing it twice is fine");
        LeftStickMode.write(root, id, false);
        check(!file.exists() && !LeftStickMode.read(root, id), "fixed removes the file");
        LeftStickMode.write(root, id, false);
        check(!file.exists(), "removing twice is fine");

        Files.createDirectories(file.toPath());
        check(!LeftStickMode.read(root, id), "a directory of that name: fixed");
        Files.delete(file.toPath());
        File target = new File(root, "target");
        Files.write(target.toPath(), new byte[] {1});
        Files.createSymbolicLink(file.toPath(), target.toPath());
        check(!LeftStickMode.read(root, id), "a symbolic link of that name: fixed");
        boolean refused = false;
        try { LeftStickMode.write(root, id, true); } catch (IOException expected) { refused = true; }
        check(refused && target.length() == 1, "a choice that would not read back is reported, the link target untouched");

        for (String bad : new String[] {"../x", null}) {
            check(LeftStickMode.file(root, bad) == null, "no file for title " + bad);
            check(!LeftStickMode.read(root, bad), "fixed for title " + bad);
            for (boolean follow : new boolean[] {true, false}) {
                boolean threw = false;
                try { LeftStickMode.write(root, bad, follow); } catch (IOException expected) { threw = true; }
                check(threw, "write " + follow + " refuses title " + bad);
            }
        }

        System.out.println(failures == 0 ? "LeftStickMode: " + checks + " checks, ok" : "LeftStickMode: " + failures + " of " + checks + " failed");
        System.exit(failures == 0 ? 0 : 1);
    }
}
