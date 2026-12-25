// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

/** Plain Java checks for swipe speed -> right-stick deflection (no Android runtime). */
public final class SwipeCameraTest {
    private static final long MS = 1_000_000L, T0 = 5_000 * MS;
    private static int failures;
    private static final float[] out = new float[2];

    private static void expect(SwipeCamera c, long now, float x, float y, float tolerance, String what) {
        c.read(now, out);
        if (!(Math.abs(out[0] - x) <= tolerance && Math.abs(out[1] - y) <= tolerance)) {
            System.err.println("FAILED: " + what + ": want " + x + ", " + y + " got " + out[0] + ", " + out[1]);
            failures++;
        }
    }

    private static void expect(SwipeCamera c, long now, float x, float y, String what) {
        expect(c, now, x, y, 0.005f, what);
    }

    private static void check(boolean ok, String what) {
        if (!ok) { System.err.println("FAILED: " + what); failures++; }
    }

    private static SwipeCamera camera(float density, int sensitivity) {
        SwipeCamera c = new SwipeCamera();
        c.configure(density, sensitivity);
        return c;
    }

    /** Down at T0, one move 10 ms later by (dx, dy) view pixels. */
    private static SwipeCamera swiped(float density, int sensitivity, float dx, float dy) {
        SwipeCamera c = camera(density, sensitivity);
        c.down(100, 100, T0);
        c.move(100 + dx, 100 + dy, T0 + 10 * MS);
        return c;
    }

    private static void tapDoesNotTurn() {
        SwipeCamera c = swiped(1, 100, 3, 0);
        expect(c, T0 + 10 * MS, 0, 0, "tapDoesNotTurn");
        check(c.deadline() == 0, "tapDoesNotTurn deadline");
    }

    private static void speedToDeflection() {
        expect(swiped(1, 100, 17.2f, 0), T0 + 10 * MS, 0.60f, 0, "speedToDeflection");
    }

    private static void upIsPositive() {
        expect(swiped(1, 100, 0, -17.2f), T0 + 10 * MS, 0, 0.60f, "upIsPositive");
    }

    private static void clampsToUnit() {
        swiped(1, 100, 200, 200).read(T0 + 10 * MS, out);
        check(Math.abs(Math.hypot(out[0], out[1]) - 1) <= 0.005, "clampsToUnit length");
        check(out[0] > 0 && Math.abs(out[0] + out[1]) <= 0.005, "clampsToUnit direction");
    }

    private static void holdsThenStops(SwipeCamera c, String what) {
        long last = T0 + 10 * MS;
        expect(c, last + 32 * MS, 0.60f, 0, what + " at 32 ms");
        check(c.deadline() == last + 33 * MS, what + " deadline");
        expect(c, last + 33 * MS, 0, 0, what + " at 33 ms");
        check(c.deadline() == 0, what + " deadline cleared");
    }

    private static void stopsWithinWindow() {
        holdsThenStops(swiped(1, 100, 17.2f, 0), "stopsWithinWindow");
    }

    private static void liftKeepsFlick() {
        SwipeCamera c = swiped(1, 100, 17.2f, 0);
        c.up();
        c.move(500, 500, T0 + 11 * MS);
        holdsThenStops(c, "liftKeepsFlick");
    }

    private static void resetIsImmediate() {
        SwipeCamera c = swiped(1, 100, 17.2f, 0);
        c.reset();
        expect(c, T0 + 10 * MS, 0, 0, "resetIsImmediate");
        check(c.deadline() == 0, "resetIsImmediate deadline");
    }

    private static void densityAndSensitivity() {
        expect(swiped(3, 100, 3 * 17.2f, 0), T0 + 10 * MS, 0.60f, 0, "density");
        expect(swiped(1, 200, 4 + 6.6f, 0), T0 + 10 * MS, 0.60f, 0, "sensitivity");
    }

    private static void restingJitter() {
        SwipeCamera c = swiped(1, 100, 17.2f, 0);
        long now = T0 + 110 * MS;
        for (int i = 0; i < 20; i++, now += 16 * MS) {
            c.move(117.2f + (i % 2 == 0 ? 0.2f : -0.2f), 100, now);
            expect(c, now, 0, 0, "restingJitter " + i);
        }
    }

    private static void steadyAt60Hz() {
        SwipeCamera c = camera(1, 100);
        c.down(0, 0, T0);
        long now = T0;
        for (int i = 1; i <= 30; i++) {
            now += 16_670_000L + (i % 2 == 0 ? 2 : -2) * MS;
            c.move(i * 6.667f, 0, now);
            if (i < 5) continue;
            expect(c, now, 0.60f, 0, 0.06f, "steadyAt60Hz " + i);
            expect(c, now + 8 * MS, 0.60f, 0, 0.06f, "steadyAt60Hz " + i + " +8 ms");
        }
    }

    private static void moveAfterRest() {
        SwipeCamera c = camera(1, 100);
        c.down(100, 100, T0);
        c.move(117.2f, 100, T0 + 500 * MS);
        expect(c, T0 + 500 * MS, 0.60f, 0, "moveAfterRest");
    }

    private static void sameTimestamp() {
        SwipeCamera c = camera(1, 100);
        c.down(0, 0, T0);
        c.move(10.6f, 0, T0 + 10 * MS);
        c.move(17.2f, 0, T0 + 10 * MS);
        expect(c, T0 + 10 * MS, 0.60f, 0, "sameTimestamp");
        // 零长样本恰好落在窗口边上：整段计入，不能算出 0/0
        c.move(23.8f, 0, T0 + 43 * MS);
        expect(c, T0 + 43 * MS, 0.60f, 0, "sameTimestamp at window edge");
    }

    private static void downStartsFresh() {
        SwipeCamera c = swiped(1, 100, 17.2f, 0);
        c.down(0, 0, T0 + 12 * MS);
        expect(c, T0 + 12 * MS, 0, 0, "downStartsFresh");
        c.move(0, -17.2f, T0 + 22 * MS);
        expect(c, T0 + 22 * MS, 0, 0.60f, "downStartsFresh next swipe");
        SwipeCamera idle = camera(1, 100);
        idle.move(100, 0, T0);
        expect(idle, T0, 0, 0, "move without down");
    }

    private static void deadlineZeroIsNotNone() {
        SwipeCamera c = camera(1, 100);
        c.down(0, 0, -43 * MS);
        c.move(17.2f, 0, -33 * MS);
        check(c.deadline() != 0, "deadlineZeroIsNotNone");
    }

    public static void main(String[] args) {
        tapDoesNotTurn();
        speedToDeflection();
        upIsPositive();
        clampsToUnit();
        stopsWithinWindow();
        liftKeepsFlick();
        resetIsImmediate();
        densityAndSensitivity();
        restingJitter();
        steadyAt60Hz();
        moveAfterRest();
        sameTimestamp();
        downStartsFresh();
        deadlineZeroIsNotNone();
        if (failures != 0) System.exit(1);
        System.out.println("PASS SwipeCameraTest");
    }
}
