package org.s2arm.android;

/** Exercises the same routing methods that TouchPadView calls, without Android mocks. */
public final class TouchRoutingTest {
    static void check(boolean value, String message) {
        if (!value) throw new AssertionError(message);
    }

    /** 直通开启时 View 逐批重放历史点：滑屏指只认当前点（历史点都盖处理时刻，会把测速窗口算歪），别的手指照旧收。 */
    private static void batchedHistory() {
        TouchPad pad = new TouchPad();
        pad.layout(0, 0, 2400, 1080);
        long[] now = {1_000_000_000L};
        pad.setClock(() -> now[0] += 5_000);   // 同一批里两次调用只差几微秒
        pad.setSwipeCamera(true, 1, 100);
        int[] seen = new int[2];
        GameTouch game = new GameTouch((points, count, flags, time) -> {
            if (count > 0) { seen[0] = points[1]; seen[1] = points[2]; }
            return 0;
        });
        game.enable(true);
        game.viewport(1, 1, 0, 0, 2400, 1080);
        TouchRouting.down(pad, game, true, 1, 1300, 300);
        long start = now[0];
        float[] jitterMs = {1.5f, -1.5f, 0, 1.5f, 1.5f, -1.5f, -1.5f, 0.7f, -0.9f, 0};
        for (int batch = 1; batch <= 60; batch++) {   // 60 Hz 批、120 Hz 触屏、400 dp/s
            now[0] = start + batch * 16_666_667L + (long) (jitterMs[batch % jitterMs.length] * 1_000_000L);
            float x = 1300 + 400 * batch / 60f;
            TouchRouting.history(pad, game, 1, x - 400 / 120f, 300);
            TouchRouting.move(pad, game, 1, x, 300);
            float push = pad.rightX() / 32767f;
            if (batch >= 5) check(Math.abs(push - 0.6f) <= 0.06f, "steady swipe, batch " + batch + ": " + push);
        }
        TouchRouting.up(pad, game, 1);

        TouchPad.Control a = null, b = null;
        for (TouchPad.Control c : pad.controls()) {
            if (c.kind == TouchPad.BUTTON && c.bit == 0) a = c;
            if (c.kind == TouchPad.BUTTON && c.bit == 1) b = c;
        }
        TouchRouting.down(pad, game, true, 2, a.x, a.y);
        TouchRouting.history(pad, game, 2, b.x, b.y);
        check(pad.buttons() == 1 << 1, "key finger receives history");
        TouchRouting.down(pad, game, true, 3, 900, 540);
        TouchRouting.history(pad, game, 3, 950, 560);
        game.publish(1);
        check(game.owns(3) && seen[0] == Math.round(950 / 2400f * 65535) && seen[1] == Math.round(560 / 1080f * 65535),
                "game finger receives history");
    }

    public static void main(String[] args) {
        for (boolean enabled : new boolean[] {false, true}) {
            for (boolean viewport : new boolean[] {false, true}) {
                TouchPad pad = new TouchPad();
                pad.layout(0, 0, 2400, 1080);
                int[] contacts = {0};
                GameTouch game = new GameTouch((points, count, flags, time) -> { contacts[0] += count; return 0; });
                game.enable(enabled);
                if (viewport) game.viewport(1, 1, 0, 0, 2400, 1080);
                for (TouchPad.Control c : pad.controls()) {
                    // Check the expanded edge, not just the visible disc.
                    float scale = c.kind == TouchPad.DPAD ? 1.19f : c.kind == TouchPad.STICK ? 1.24f : 1.1f;
                    float x = c.x + scale * c.radius;
                    TouchRouting.down(pad, game, true, 42, x, c.y);
                    check(!game.owns(42), "edge leaked to game: " + c.label);
                    if (c.kind == TouchPad.BUTTON) check((pad.buttons() & (1 << c.bit)) != 0, "button edge: " + c.label);
                    if (c.kind == TouchPad.DPAD) check((pad.buttons() & (1 << 14)) != 0, "dpad edge");
                    if (c.kind == TouchPad.STICK) check((c.bit == 0 ? pad.leftX() : pad.rightX()) == 32767, "stick edge");
                    game.publish(1);
                    TouchRouting.move(pad, game, 42, 1200, 540);
                    check(!game.owns(42), "control ownership changed on move");
                    TouchRouting.up(pad, game, 42);
                    check(!pad.active() && pad.buttons() == 0, "control not released");
                }
                check(contacts[0] == 0, "control edge entered published touch history");
                TouchRouting.down(pad, game, true, 7, 1200, 540);
                check(game.owns(7) == (enabled && viewport), "free region/viewport routing");
                TouchRouting.up(pad, game, 7);
                TouchPad.Control a = null;
                for (TouchPad.Control c : pad.controls()) if (c.kind == TouchPad.BUTTON && c.bit == 0) a = c;
                TouchRouting.down(pad, game, false, 9, a.x, a.y);
                check(!pad.active(), "hidden control captured DOWN");
                check(game.owns(9) == (enabled && viewport), "hidden controls game ownership");
                TouchRouting.up(pad, game, 9);
                if (enabled && viewport) {
                    TouchRouting.down(pad, game, true, 7, 1200, 540);
                    TouchRouting.down(pad, game, true, 42, a.x + a.radius * 1.1f, a.y);
                    TouchRouting.move(pad, game, 7, a.x, a.y);
                    TouchRouting.up(pad, game, 42);
                    check(game.owns(7) && !game.owns(42) && pad.buttons() == 0, "multi-pointer release/ownership");
                    TouchRouting.up(pad, game, 7);
                }
            }
        }
        // 滑屏转视角：右半屏空白处归手柄（第二指也是），左半屏照旧归游戏画面。
        for (boolean swipe : new boolean[] {true, false}) {
            TouchPad pad = new TouchPad();
            pad.layout(0, 0, 2400, 1080);
            pad.setSwipeCamera(swipe, 1, 100);
            GameTouch game = new GameTouch((points, count, flags, time) -> 0);
            game.enable(true);
            game.viewport(1, 1, 0, 0, 2400, 1080);
            TouchRouting.down(pad, game, true, 1, 1500, 540);
            TouchRouting.down(pad, game, true, 2, 1600, 300);
            TouchRouting.down(pad, game, true, 3, 1100, 540);
            check(game.owns(1) == !swipe && game.owns(2) == !swipe, "swipe zone routing " + swipe);
            check(game.owns(3), "left half stays with the game " + swipe);
        }
        // 左摇杆按下出现：左半屏空白处归手柄（第二指也是），右半屏照旧归游戏画面，底座拖过中线也一样。
        for (boolean follow : new boolean[] {true, false}) {
            TouchPad pad = new TouchPad();
            pad.layout(0, 0, 2400, 1080);
            pad.setLeftStickFollow(follow);
            GameTouch game = new GameTouch((points, count, flags, time) -> 0);
            game.enable(true);
            game.viewport(1, 1, 0, 0, 2400, 1080);
            TouchRouting.down(pad, game, true, 1, 900, 540);
            TouchRouting.down(pad, game, true, 2, 900, 300);
            TouchRouting.down(pad, game, true, 3, 1500, 540);
            check(game.owns(1) == !follow && game.owns(2) == !follow, "stick zone routing " + follow);
            check(game.owns(3), "right half stays with the game " + follow);
            TouchRouting.move(pad, game, 1, 1370, 540);
            TouchRouting.down(pad, game, true, 4, 1300, 540);
            check(game.owns(4), "a base dragged over the middle takes no touches " + follow);
        }
        batchedHistory();
        System.out.println("TouchRouting: ok");
    }
}
