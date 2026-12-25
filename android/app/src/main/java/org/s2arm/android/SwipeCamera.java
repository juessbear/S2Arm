// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

/**
 * 右半屏滑动转视角：滑动速度换算成右摇杆推量，不碰 Android 接口（宿主单测直接跑）。
 * 推量只在移动事件到来时重算、中间保持；最后一次移动满一个窗口后回中。
 */
final class SwipeCamera {
    private static final long WINDOW_NS = 33_000_000L;   // 测速窗口，也是停手 / 抬手后的保持时长
    private static final long MAX_SPAN_NS = 20_000_000L; // 一段位移最多摊这么久：停顿后的第一下不算慢
    private static final float FULL_SPEED_DP = 800f;     // 灵敏度 100% 时推满的速度，dp/s
    private static final float MIN_DEFLECTION = 0.20f;   // 起步推量
    private static final float START_DISTANCE_DP = 4f;   // 起步距离，以内算点按
    private static final float STILL_SPEED_DP = 15f;     // 低于它算静止，dp/s
    // ponytail: 窗口内超过 64 个事件（约 1900 Hz）时丢最早的，真有这种触屏再加大
    private static final int SAMPLES = 64;

    private final long[] start = new long[SAMPLES], end = new long[SAMPLES];
    private final float[] dx = new float[SAMPLES], dy = new float[SAMPLES];
    private int next, count;
    private float density = 1f, sensitivity = 1f;
    private boolean touching, started;
    private float downX, downY, lastX, lastY, stickX, stickY;
    private long lastEventNs, lastMoveNs;

    void configure(float density, int sensitivityPercent) {
        this.density = density;
        sensitivity = sensitivityPercent / 100f;
    }

    void down(float x, float y, long nowNs) {
        reset();
        touching = true;
        downX = x;
        downY = y;
        lastEventNs = nowNs;
    }

    void move(float x, float y, long nowNs) {
        if (!touching) return;
        long from = nowNs - lastEventNs > MAX_SPAN_NS ? nowNs - MAX_SPAN_NS : lastEventNs;
        lastEventNs = nowNs;
        float mx = x - lastX, my = y - lastY;
        if (!started) {
            float d = (float) Math.hypot(x - downX, y - downY), slop = START_DISTANCE_DP * density;
            if (d < slop) return;
            started = true;
            mx = (x - downX) * (d - slop) / d;
            my = (y - downY) * (d - slop) / d;
        }
        lastX = x;
        lastY = y;
        start[next] = from;
        end[next] = nowNs;
        dx[next] = mx;
        dy[next] = my;
        next = (next + 1) % SAMPLES;
        if (count < SAMPLES) count++;
        deflect(nowNs);
    }

    private void deflect(long nowNs) {
        float sx = 0, sy = 0;
        for (int i = 0; i < count; i++) {
            long age = nowNs - end[i], span = end[i] - start[i];
            if (age > WINDOW_NS) continue;
            float inside = span == 0 ? 1f : Math.min(1f, (float) (WINDOW_NS - age) / span);
            sx += dx[i] * inside;
            sy += dy[i] * inside;
        }
        float length = (float) Math.hypot(sx, sy);
        float speed = length / density / (WINDOW_NS / 1e9f);
        float m = speed < STILL_SPEED_DP ? 0 : Math.min(1f,
                MIN_DEFLECTION + (1 - MIN_DEFLECTION) * speed * sensitivity / FULL_SPEED_DP);
        stickX = m == 0 ? 0 : sx / length * m;
        stickY = m == 0 ? 0 : -sy / length * m;   // 屏幕向下为正，摇杆向上为正
        lastMoveNs = nowNs;
    }

    /** 抬手：最后的推量保留到窗口结束。 */
    void up() {
        touching = false;
    }

    void reset() {
        touching = started = false;
        center();
    }

    private void center() {
        stickX = stickY = 0;
        next = count = 0;
    }

    /** out[0] 右为正，out[1] 上为正，长度不超过 1。 */
    void read(long nowNs, float[] out) {
        if (nowNs - lastMoveNs >= WINDOW_NS) center();
        out[0] = stickX;
        out[1] = stickY;
    }

    /** 推量该回中的时刻；没有推量时为 0。 */
    long deadline() {
        if (stickX == 0 && stickY == 0) return 0;
        long at = lastMoveNs + WINDOW_NS;
        return at == 0 ? 1 : at;
    }
}
