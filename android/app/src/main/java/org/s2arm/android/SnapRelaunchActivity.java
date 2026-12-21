// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

/**
 * 「回到这一刻」的转发页：主进程、不导出、半透明（清单里的 SnapRelaunchTheme）。游戏进程写好私有请求后起它再收局；
 * 它等旧 :game 进程退出，再带 NEW_TASK | CLEAR_TASK 起 GameActivity（MainActivity.snapRelaunch / forwardToGame）。
 * 半透明是为了让游戏窗口留在下面只走到 onPause：不透明的页面会让 GameActivity onStop、SurfaceView 撤销 Surface，
 * 和原生收局的 GPU 排空抢同一份资源。导出的 MainActivity 收到 SnapEntry.EXTRA 一律不认。
 */
public final class SnapRelaunchActivity extends MainActivity {
}
