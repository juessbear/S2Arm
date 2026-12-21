#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""即时存档游戏内入口（阶段 5）的源码接线（读源码核，不跑真机）：
- 恢复期间收局不硬杀进程：bridge.cpp stop_game 在 1.5 秒期限循环之前先等 s2a_snap_restore_busy() 回 0（每 10 ms 查一次），期限循环里恢复忙着也不触发 1.5 秒期限；
  整个 stop_game 一条绝对上限（进入时刻 + 9 秒，在 Java 10 秒兜底之前）。
负对照：每条各改坏一次，必须红在对应那一条。
"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from app_ui_wiring_test import body, code  # noqa: E402

ANDROID = Path(__file__).resolve().parents[1]
FILES = {'bridge': ANDROID / 'native/bridge.cpp'}


def problems(src):
    bad = []

    def need(ok, what):
        if not ok:
            bad.append(what)

    stop = code(body(src['bridge'], 'static void *stop_game('))
    at = stop.find('s2a_snap_restore_busy()')
    deadline = stop.find('auto deadline')
    end = stop.find('_exit(124)')
    need(0 <= at < deadline < end, 'stop waits restore: s2a_snap_restore_busy() is checked before the 1.5 s deadline loop')
    pre = stop[at:deadline] if 0 <= at < deadline else ''
    loop = stop[deadline:end] if 0 <= deadline < end else ''
    need('hard_cap' in pre and 'usleep(10000)' in pre, 'stop waits restore: the pre-loop wait polls every 10 ms and stops at the absolute cap')
    need('s2a_snap_restore_busy()' in loop and 'hard_cap' in loop and '>= deadline' in loop,
         'stop waits restore: the deadline loop also checks busy and holds the 1.5 s deadline until the cap')
    need('deadline = std::min(' in stop[deadline:] and 'hard_cap)' in stop[deadline:stop.find('\n', deadline)],
         'stop waits restore: the 1.5 s deadline is clamped to the absolute cap')
    need(0 <= loop.find('run_returned') < loop.find('last_phase == S2A_RUNTIME_GUEST_RUNNING') < loop.find('>= deadline'),
         'stop waits restore: run_returned / GUEST_RUNNING are checked before the deadline break')
    need('hard_cap = std::chrono::steady_clock::now() + std::chrono::milliseconds(9000)' in stop
         and 0 <= stop.find('hard_cap =') < stop.find('cooperative_exit'),
         'stop waits restore: one absolute 9 s cap from stop_game entry (before cooperative_exit)')
    return bad


class SnapEntryWiringTest(unittest.TestCase):
    def sources(self):
        return {k: p.read_text(encoding='utf-8') for k, p in FILES.items()}

    def test_stop_waits_restore(self):
        self.assertEqual([b for b in problems(self.sources()) if b.startswith('stop waits restore')], [])

    def test_negative_controls(self):
        print('【负对照开始】', flush=True)   # 变异按设计红的输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
        self.addCleanup(lambda: print('【负对照结束】', flush=True))
        src0 = self.sources()
        start = src0['bridge'].index('    // 即时存档恢复在写存档')
        end = src0['bridge'].index('    auto deadline = ')
        for key, old, new, want in [
            ('bridge', src0['bridge'][start:end], '', 'stop waits restore: s2a_snap_restore_busy() is checked'),
            ('bridge', 'milliseconds(9000)', 'milliseconds(90000)', 'stop waits restore: one absolute 9 s cap'),
            ('bridge', 'auto deadline = std::min(std::chrono::steady_clock::now() + std::chrono::milliseconds(1500), hard_cap);',
             'auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);', 'stop waits restore: the 1.5 s deadline is clamped'),
            ('bridge', '        if (host->run_returned.load()) return nullptr;   // 启动 worker 已转交 shared shutdown。\n        struct s2a_android_runtime_status status{};',
             '        if (!hold && std::chrono::steady_clock::now() >= deadline) break;\n        if (host->run_returned.load()) return nullptr;\n        struct s2a_android_runtime_status status{};', 'stop waits restore: run_returned / GUEST_RUNNING are checked before'),
            ('bridge', 'bool raw_busy = s2a_snap_restore_busy();', 'bool raw_busy = false;', 'stop waits restore: the deadline loop also checks busy'),
        ]:
            with self.subTest(mutant=key + ': ' + want):
                src = self.sources()
                self.assertGreaterEqual(src[key].count(old), 1, old)
                src[key] = src[key].replace(old, new)
                bad = problems(src)
                hit = [b for b in bad if b.startswith(want)]
                self.assertTrue(hit, 'not red at %r; got %s' % (want, bad))
                print('  %s → %s' % (want, hit[0]), flush=True)


if __name__ == '__main__':
    unittest.main()
