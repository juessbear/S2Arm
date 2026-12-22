#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""即时存档「回前台再提示」：把 MainActivity 里 snapFailed / snapLaterShow 原样抽进夹具，用桩记下弹了什么（主机 Java，不模拟安卓生命周期）。
ff0225670 真机 U7：存档途中按 HOME，结果到时游戏在后台，Toast 看不到，回来什么都没说。
- 前台：照旧——没存上弹 Toast，空间不够弹提示框，都马上弹，回前台不再弹。
- 后台：先不弹；onResume 调 snapLaterShow 时用提示框说一次（文案、参数不变），再 onResume 不重复。
- onResume 在 resumed = true 之后调 snapLaterShow；snapWatch 失败两路都走 snapFailed。
负对照：后台也马上弹 / 回前台不清记录 / onResume 不调 snapLaterShow，各改一次必须红。
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from exit_order_test import method  # noqa: E402

MAIN = Path(__file__).resolve().parents[1] / 'app/src/main/java/org/s2arm/android/MainActivity.java'
SIGS = ['private void snapFailed(boolean dialog, int res, Object... args)', 'private void snapLaterShow()']

FIXTURE = r'''
import java.util.*;
class Log { static void i(String t, String m) {} }
class R { static class string { static final int snap_not_saved = 11, snap_no_space = 12; } }
public class SnapLaterFixture {
    boolean resumed; int snapLaterRes; Object[] snapLaterArgs; List<String> shown = new ArrayList<>();
    void snapNotice(int res, Object... args) { shown.add("notice " + res + " " + Arrays.toString(args)); }
    void snapToast(int res, Object... args) { shown.add("toast " + res + " " + Arrays.toString(args)); }
// METHODS
    static int fails;
    static void eq(String what, Object want, Object got) { if (!want.equals(got)) { System.out.println("FAIL " + what + "：期望 " + want + " → 实 " + got); fails++; } }
    public static void main(String[] a) {
        SnapLaterFixture f = new SnapLaterFixture(); f.resumed = true;
        f.snapFailed(false, R.string.snap_not_saved); f.snapLaterShow();
        eq("前台没存上：马上 Toast，回前台不再弹", List.of("toast 11 []"), f.shown);
        f = new SnapLaterFixture(); f.resumed = true;
        f.snapFailed(true, R.string.snap_no_space, "1 MB", "2 MB"); f.snapLaterShow();
        eq("前台空间不够：马上提示框", List.of("notice 12 [1 MB, 2 MB]"), f.shown);
        f = new SnapLaterFixture(); f.resumed = false;
        f.snapFailed(false, R.string.snap_not_saved);
        eq("后台没存上：先不弹", List.of(), f.shown);
        f.resumed = true; f.snapLaterShow(); f.snapLaterShow();
        eq("后台没存上：回前台提示框说一次（snap_not_saved），再回前台不重复", List.of("notice 11 []"), f.shown);
        f = new SnapLaterFixture(); f.resumed = false;
        f.snapFailed(true, R.string.snap_no_space, "1 MB", "2 MB"); f.resumed = true; f.snapLaterShow(); f.snapLaterShow();
        eq("后台空间不够：回前台提示框说一次，参数不变", List.of("notice 12 [1 MB, 2 MB]"), f.shown);
        if (fails == 0) System.out.println("PASS snap later notice");
        System.exit(fails == 0 ? 0 : 1);
    }
}
'''


def wiring(src):
    bad = []
    res = method(src, '@Override protected void onResume()')
    if not 0 <= res.find('resumed = true;') < res.find('snapLaterShow();'):
        bad.append('onResume 在 resumed = true 之后调 snapLaterShow()')
    w = method(src, 'private void snapWatch(long before, long prevBytes, long deadline)')
    if 'snapFailed(true, R.string.snap_no_space,' not in w or 'snapFailed(false, R.string.snap_not_saved);' not in w:
        bad.append('snapWatch 失败两路（空间不够 / 没存上）都走 snapFailed')
    return bad


def run(src, out, javac, java):
    bad = wiring(src)
    out.mkdir(parents=True, exist_ok=True)
    (out / 'SnapLaterFixture.java').write_text(FIXTURE.replace('// METHODS', '\n'.join(method(src, s) for s in SIGS)), encoding='utf-8')
    c = subprocess.run([javac, '-encoding', 'UTF-8', '-d', str(out), str(out / 'SnapLaterFixture.java')], capture_output=True, text=True)
    if c.returncode:
        return bad + ['夹具编不过：' + c.stderr[-400:]]
    r = subprocess.run([java, '-cp', str(out), 'SnapLaterFixture'], capture_output=True, text=True)
    return bad + ([] if r.returncode == 0 and 'PASS' in r.stdout else [r.stdout.strip() or r.stderr[-400:]])


def main():
    javac, java = shutil.which('javac') or 'javac', shutil.which('java') or 'java'
    src = MAIN.read_text(encoding='utf-8')
    with tempfile.TemporaryDirectory(prefix='s2a-snap-later-') as t:
        bad = run(src, Path(t) / 'pos', javac, java)
        for b in bad:
            print('FAIL', b)
        muts = [('后台也马上弹', 'if (!resumed) { snapLaterRes = res;', 'if (false) { snapLaterRes = res;'),
                ('回前台不清记录', 'int res = snapLaterRes; snapLaterRes = 0;', 'int res = snapLaterRes;'),
                ('onResume 不调 snapLaterShow', '        snapLaterShow();   // 不在前台', '        // 不在前台')]
        neg = []
        print('【负对照开始】', flush=True)   # 变异按设计红的输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
        try:
            for i, (name, old, new) in enumerate(muts):
                if src.count(old) != 1:
                    neg.append(f'负对照锚点找不到：{name}')
                    continue
                ok = bool(run(src.replace(old, new), Path(t) / f'mut{i}', javac, java))
                print(f'  negative control {name}:', 'PASS (rejected)' if ok else 'FAIL (not rejected)', flush=True)
                if not ok:
                    neg.append(name)
        finally:
            print('【负对照结束】', flush=True)
    if bad or neg:
        raise SystemExit(f'FAIL snap_later_notice_test：{bad + neg}')
    print('PASS snap_later_notice_test（5 个场景 + 2 条接线，3 个负对照被拒）')


if __name__ == '__main__':
    main()
