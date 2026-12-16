package org.s2arm.android;

/** 调试入口 s2arm.debug_snap_restore 的路径核对（纯函数，不碰 Android）。 */
public final class DebugSnapRestoreTest {
    private static int checks;

    private static void check(boolean condition, String label) {
        checks++;
        if (!condition) throw new AssertionError(label);
    }

    public static void main(String[] args) {
        check("/data/x".equals(DebugSnapRestore.dir(true, "/data/x")), "debug build + absolute path");
        check(DebugSnapRestore.dir(false, "/data/x") == null, "release build");
        check(DebugSnapRestore.dir(true, "rel/x") == null, "relative path");
        check(DebugSnapRestore.dir(true, "/a/../b") == null, "dot-dot in the middle");
        check(DebugSnapRestore.dir(true, "/a/..") == null, "dot-dot at the end");
        check(DebugSnapRestore.dir(true, null) == null, "null extra");
        check(DebugSnapRestore.dir(true, "") == null, "empty extra");
        System.out.println("DebugSnapRestoreTest: " + checks + " checks ok");
    }
}
