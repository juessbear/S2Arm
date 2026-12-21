#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""即时存档游戏内入口（阶段 5）的源码接线（读源码核，不跑真机）：
- 恢复期间收局不硬杀进程：bridge.cpp stop_game 在 1.5 秒期限循环之前先等 s2a_snap_restore_busy() 回 0（每 10 ms 查一次），期限循环里恢复忙着也不触发 1.5 秒期限；
  整个 stop_game 一条绝对上限（进入时刻 + 9 秒，在 Java 10 秒兜底之前）。
- 菜单状态与 JNI：NativeBridge.java 的 5 个即时存档声明在 bridge.cpp 各有同名函数，游戏段调对应引擎函数、诊断段回 -1 / 0，JNI ABI 哈希算得出来；
  s2a_snap_menu_state 先看 busy 再读快照（busy 时只读，不调会改名 / 删 .old 的 s2a_snap_exists）。
- 游戏内菜单（Task 6）：showTouchMenu 在 gameMode 且 host != 0 时按 SnapEntry.menu 列「存下 / 删除」与开关行（不可点的行 action 为 null）；
  snapSave 先读 snapResult 再发请求，-2 / -3 各有说法；开关写 SnapEntry.setEnabled 并提示下次启动生效；新字符串在 values 与 values-zh 都有、占位符个数对。
- 游戏库（Task 8）：设置面板有「即时快照」勾选项（同一个开关文件，onResume 重读，写失败恢复勾选并提示）；删游戏保留存档时快照目录（含 .new / .old）一起删，snap_save_backup 不删；6 种语言都有新文案。
负对照：每条各改坏一次，必须红在对应那一条。
"""
import re
import subprocess
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from app_ui_wiring_test import body, code, strings  # noqa: E402

ANDROID = Path(__file__).resolve().parents[1]
FILES = {'bridge': ANDROID / 'native/bridge.cpp', 'java': ANDROID / 'app/src/main/java/org/s2arm/android/NativeBridge.java',
         'snapshot': ANDROID.parent / 'runtime/src/snapshot.c', 'main': ANDROID / 'app/src/main/java/org/s2arm/android/MainActivity.java',
         'en': ANDROID / 'app/src/main/res/values/strings.xml', 'zh': ANDROID / 'app/src/main/res/values-zh/strings.xml',
         'lib': ANDROID / 'app/src/main/java/org/s2arm/android/LibraryActivity.java', 'games': ANDROID / 'app/src/main/java/org/s2arm/android/GameLibrary.java',
         'es': ANDROID / 'app/src/main/res/values-es/strings.xml', 'fr': ANDROID / 'app/src/main/res/values-fr/strings.xml',
         'ja': ANDROID / 'app/src/main/res/values-ja/strings.xml', 'hant': ANDROID / 'app/src/main/res/values-b+zh+Hant/strings.xml'}
# Java 声明 → (引擎函数, 诊断段回值)；snapResult 只读 g_snap_result，没有引擎函数
JNI = {'snapMenuState': ('s2a_snap_menu_state', '-1'), 'snapRequestSave': ('s2a_snap_request_save', '-1'), 'snapResult': ('g_snap_result', '0'),
       'snapSaveChanged': ('s2a_snap_save_changed', '-1'), 'snapDelete': ('s2a_snap_delete', '-1')}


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


def jni_problems(src):
    bad = []

    def need(ok, what):
        if not ok:
            bad.append(what)

    java, cpp = code(src['java']), code(src['bridge'])
    for name, (engine, dflt) in JNI.items():
        need(re.search(rf'\bnative\s+[\w.]+\s+{name}\(', java), f'jni pairs: NativeBridge.java declares native {name}')
        fn = f'Java_org_s2arm_android_NativeBridge_{name}('
        if fn not in cpp:
            need(False, f'jni pairs: bridge.cpp defines {fn}')
            continue
        b = body(cpp, fn)
        cut = b.find('#else')
        need(b.find('#ifdef S2A_ANDROID_GAME_RUNTIME') >= 0 and 0 <= b.find(engine) < cut, f'jni pairs: {name} calls {engine} in the S2A_ANDROID_GAME_RUNTIME part')
        need(cut >= 0 and f'return {dflt};' in b[cut:], f'jni pairs: {name} returns {dflt} in the #else part')
    return bad


def menu_state_problems(src):
    fn = code(body(src['snapshot'], 'int s2a_snap_menu_state('))
    busy, exists = fn.find('s2a_snap_busy()'), fn.find('s2a_snap_exists(')
    return [] if 0 <= busy < exists else ['menu state busy first: s2a_snap_busy() is read before s2a_snap_exists(']

# Task 6 的新字符串 → 占位符个数（值同计划表；iOS 原文的 %@ 换成 %1$s）
SNAP_STRINGS = {'snap_save': 0, 'snap_off_address': 0, 'snap_off_logcap': 0, 'snap_saving': 0, 'snap_saved_at': 1, 'snap_not_saved': 0,
                'snap_not_saved_logcap': 0, 'snap_busy': 0, 'snap_no_space': 2, 'snap_space_low': 1, 'snap_delete_at': 1, 'snap_delete': 0,
                'snap_delete_title': 0, 'snap_delete_body': 1, 'snap_deleted': 0, 'snap_delete_failed': 0, 'snap_toggle_on': 0,
                'snap_toggle_off': 0, 'snap_toggle_next_start': 0, 'snap_toggle_failed': 0}


def menu_problems(src):
    bad = []

    def need(ok, what):
        if not ok:
            bad.append(what)

    fn = code(body(src['main'], 'private void showTouchMenu()'))
    state, menu, guard = fn.find('NativeBridge.snapMenuState('), fn.find('SnapEntry.menu('), fn.find('gameMode && host != 0')
    need(0 <= guard < state < menu, 'menu rows: snapMenuState / SnapEntry.menu are called under gameMode && host != 0')
    need(0 <= menu < fn.find('R.string.touch_menu_edit_positions'), 'menu rows: the snapshot rows come before 编辑按键位置')
    for item, strs in [('SAVE', ['snap_save', 'snap_space_low']), ('SAVE_OFF_ADDRESS', ['snap_save', 'snap_off_address']),
                       ('SAVE_OFF_LOGCAP', ['snap_save', 'snap_off_logcap']), ('DELETE', ['snap_delete_at'])]:
        m = re.search(r'case %s:(.*?)break;' % item, fn, re.S)
        need(m is not None and all('R.string.' + x in m.group(1) for x in strs), 'menu rows: %s branch lists %s' % (item, strs))
    for item in ('SAVE_OFF_ADDRESS', 'SAVE_OFF_LOGCAP'):
        m = re.search(r'case %s:(.*?)break;' % item, fn, re.S)
        need(m is not None and m.group(1).count('actions.add(null)') == 2, 'menu rows: %s rows are not clickable (action null)' % item)
    m = re.search(r'case SAVE:(.*?)break;', fn, re.S)
    need(m is not None and 'this::snapSave' in m.group(1) and 'getUsableSpace()' in fn and 'snapFree < snapBytes' in m.group(1),
         'menu rows: SAVE calls snapSave and only adds the low-space hint (still clickable)')
    m = re.search(r'case DELETE:(.*?)break;', fn, re.S)
    need(m is not None and 'row.enabled ? this::snapDeleteAsk : null' in m.group(1), 'menu rows: DELETE opens snapDeleteAsk (null when not clickable)')
    need('R.string.snap_toggle_on' in fn and 'R.string.snap_toggle_off' in fn and 'SnapEntry.enabled(' in fn and 'this::snapToggle' in fn,
         'menu rows: the switch row reads SnapEntry.enabled and calls snapToggle')
    need('snapRestoreAsk' not in fn, 'menu rows: no 回到 row yet (that is a later step)')
    return bad


def save_problems(src):
    bad = []

    def need(ok, what):
        if not ok:
            bad.append(what)

    main = code(src['main'])
    fn = code(body(src['main'], 'private void snapSave()'))
    need(0 <= fn.find('NativeBridge.snapResult()') < fn.find('NativeBridge.snapRequestSave('), 'save flow: snapResult() is read before snapRequestSave(')
    need(re.search(r'rc == -2\)[^;]*R\.string\.snap_busy', fn) is not None, 'save flow: -2 says snap_busy')
    need(re.search(r'rc == -3\)[^;]*R\.string\.snap_not_saved_logcap', fn) is not None, 'save flow: -3 says snap_not_saved_logcap')
    need('R.string.snap_not_saved)' in fn, 'save flow: other failures say snap_not_saved')
    need('showSnapBanner(true)' in fn and 'snapWatch(' in fn, 'save flow: rc 0 shows the banner and polls')
    w = code(body(src['main'], 'private void snapWatch('))
    need('postDelayed(' in w and ', 250)' in w and '120000' in fn and 'Log.w(' in w and '!= before' in w, 'save flow: polls every 250 ms for a changed result, gives up after 120 s with a log line')
    need('(now & 1) != 0' in w and 'R.string.snap_saved_at' in w and 'R.string.snap_no_space' in w and 'free < prevBytes' in w and 'getUsableSpace()' in w,
         'save flow: lowest bit picks saved / failed; failure with free space < previous snapshot says snap_no_space')
    need(re.search(r'snapBanner\.setText\(getString\(R\.string\.snap_saved_at,', w) is not None and 'snapProbe.postDelayed(snapHide, 2000)' in w
         and 'SnapEntry.when(' in w and 'showSnapBanner(false)' in code(src['main']).split('snapHide =')[1].split(';')[0],
         'save flow: success rewrites the banner to snap_saved_at (snapshot time) and hides it 2000 ms later')
    need('Toast' not in w.split('(now & 1) != 0')[1].split('return;')[0] and 'snapToast(R.string.snap_saved_at' not in w, 'save flow: success is not a Toast')
    banner = code(body(src['main'], 'private void showSnapBanner('))
    need('R.string.snap_saving' in banner and 'root.addView(snapBanner' in banner and 'Gravity.TOP' in banner, 'save flow: top banner shows snap_saving on root')
    need('snapProbe.removeCallbacksAndMessages(null)' in code(body(src['main'], 'protected void onDestroy()')), 'save flow: onDestroy stops the poll')
    need('Snapshot save requested rc=' in fn and 'Snapshot save result ok=' in w, 'logs: save requested (rc) and save result (ok) go to logcat')
    need('new Thread(' in code(body(src['main'], 'private void snapDelete()')) and 'runOnUiThread(' in code(body(src['main'], 'private void snapDelete()'))
         and 'Snapshot delete rc=' in code(body(src['main'], 'private void snapDelete()')), 'delete: runs off the UI thread, result Toast posted back, rc logged')
    d = code(body(src['main'], 'private void snapDeleteAsk()')) + code(body(src['main'], 'private void snapDelete()'))
    need(all(k in d for k in ('R.string.snap_delete_title', 'R.string.snap_delete_body', 'R.string.snap_delete,', 'android.R.string.cancel', 'NativeBridge.snapDelete(',
                              'R.string.snap_deleted', 'R.string.snap_busy', 'R.string.snap_delete_failed')), 'delete: asks first, then 0 / -2 / other say deleted / busy / failed')
    need('snapDelete()' in d.split('NativeBridge.snapDelete(')[0] and d.index('setPositiveButton') < d.index('NativeBridge.snapDelete('), 'delete: the native delete runs only from the confirm button')
    need('snapDir()' in main, 'save flow: snapDir is computed once and cached')
    return bad


def toggle_problems(src):
    fn = code(body(src['main'], 'private void snapToggle()'))
    bad = []
    if 'Snapshot switch set ' not in fn or 'Snapshot switch write failed: ' not in fn:
        bad.append('toggle: logs the new value and a write failure')
    if not ('SnapEntry.setEnabled(getFilesDir(), !on)' in fn and 'R.string.snap_toggle_next_start' in fn and 'R.string.snap_toggle_failed' in fn
            and fn.find('SnapEntry.setEnabled(') < fn.find('R.string.snap_toggle_next_start') < fn.find('R.string.snap_toggle_failed')):
        bad.append('toggle: flips the shared switch file, says next start on success and failed when the write throws')
    return bad


def string_problems(src):
    bad = []
    for lang in ('en', 'zh'):
        table = strings(src[lang])
        for name, count in SNAP_STRINGS.items():
            text = table.get(name)
            if text is None:
                bad.append('strings: %s has no %s' % (lang, name))
            elif len(re.findall(r'%\d\$s', text)) != count or '%@' in text:
                bad.append('strings: %s %s has the wrong placeholders' % (lang, name))
    return bad


def library_problems(src):
    bad = []
    def need(ok, what):
        if not ok: bad.append(what)
    create = code(body(src['lib'], 'public void onCreate(Bundle state)'))
    resume = code(body(src['lib'], 'protected void onResume()'))
    need('SnapEntry.enabled(getFilesDir())' in create and 'R.string.snap_setting)' in create and 'R.string.snap_setting_note' in create
         and 'appSection.addView(snapSetting)' in create and create.find('appSection.addView(fpsOverlay)') < create.find('appSection.addView(snapSetting)'),
         'library toggle: onCreate adds a CheckBox (snap_setting + snap_setting_note) after the fps row, checked from SnapEntry.enabled')
    need('SnapEntry.setEnabled(getFilesDir(), checked)' in create and 'R.string.snap_toggle_failed' in create and 'setChecked(!checked)' in create,
         'library toggle: a change writes SnapEntry.setEnabled; a write failure restores the box and says snap_toggle_failed')
    need('snapSetting.setChecked(SnapEntry.enabled(getFilesDir()))' in resume, 'library toggle: onResume re-reads the switch file')
    games = code(src['games'])
    ad = code(body(src['games'], 'private File[] alsoDelete('))
    fp = code(body(src['games'], 'void footprint('))
    need('SnapEntry.DIR' in ad.split('return new File[] {new File(state')[1] and '.new"' in ad and '.old"' in ad, 'uninstall snapshot: the keep-saves branch of alsoDelete also returns snapshot, snapshot.new, snapshot.old')
    need('extra[0]' not in fp and 'extra[1]' not in fp and 'keptBytes(GameSession.saveRoot(context.getFilesDir(), titleId), deleted)' in fp and 'File[] deleted' in fp,
         'uninstall snapshot: footprint passes the whole deleted set to keptBytes (not extra[0], extra[1])')
    need('snap_save_backup' not in games, 'uninstall snapshot: snap_save_backup is not deleted')
    return bad

def library_string_problems(src):
    bad = []
    for lang in ('en', 'zh', 'es', 'fr', 'ja', 'hant'):
        t = strings(src[lang])
        for n in ('snap_setting', 'snap_setting_note'):
            if not t.get(n): bad.append('library strings: %s has no %s' % (lang, n))
    return bad


class SnapEntryWiringTest(unittest.TestCase):
    def sources(self):
        return {k: p.read_text(encoding='utf-8') for k, p in FILES.items()}

    def test_stop_waits_restore(self):
        self.assertEqual([b for b in problems(self.sources()) if b.startswith('stop waits restore')], [])

    def test_jni_pairs(self):
        self.assertEqual(jni_problems(self.sources()), [])
        r = subprocess.run([sys.executable, str(ANDROID / 'native/jni_abi.py'), str(FILES['java']), str(ANDROID / 'app/src/main/java/org/s2arm/android/TouchInputBridge.java')],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertNotIn('Unsupported', r.stderr + r.stdout)
        lines = r.stdout.splitlines()
        self.assertEqual(len(lines[-1]), 64, lines[-1:])
        for name in JNI:
            self.assertTrue(any(f'.{name}(' in l for l in lines), name)

    def test_menu_state_busy_first(self):
        self.assertEqual(menu_state_problems(self.sources()), [])

    def test_menu_rows(self):
        self.assertEqual(menu_problems(self.sources()), [])

    def test_save_flow(self):
        self.assertEqual(save_problems(self.sources()), [])

    def test_toggle(self):
        self.assertEqual(toggle_problems(self.sources()), [])

    def test_library_toggle(self):
        self.assertEqual([b for b in library_problems(self.sources()) if b.startswith('library toggle')], [])

    def test_uninstall_snapshot(self):
        self.assertEqual([b for b in library_problems(self.sources()) if b.startswith('uninstall snapshot')], [])

    def test_library_strings(self):
        self.assertEqual(library_string_problems(self.sources()), [])

    def test_strings(self):
        self.assertEqual(string_problems(self.sources()), [])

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
        # JNI 接线：各改坏一次
        src0 = self.sources()
        f = src0['snapshot']; sfn = f[f.index('int s2a_snap_menu_state('):]; sfn = sfn[:sfn.index('\n}\n') + 3]
        for key, old, new, check, want in [
            ('bridge', 'Java_org_s2arm_android_NativeBridge_snapDelete(', 'Java_org_s2arm_android_NativeBridge_snapDeleteX(', jni_problems, 'jni pairs: bridge.cpp defines'),
            ('java', 'static native int snapDelete(', 'static native int snapDeleteY(', jni_problems, 'jni pairs: NativeBridge.java declares native snapDelete'),
            ('bridge', 'return s2a_snap_save_changed(jstring', 'return s2a_snap_delete(jstring', jni_problems, 'jni pairs: snapSaveChanged calls'),
            ('snapshot', sfn, sfn.replace('int busy = s2a_snap_busy() ? 1 : 0, ex = 0;', 'int busy = 0, ex = 0;').replace('return (', 'busy = s2a_snap_busy() ? 1 : 0;\n    return (', 1), menu_state_problems, 'menu state busy first'),
        ]:
            with self.subTest(mutant=key + ': ' + want):
                src = self.sources()
                self.assertGreaterEqual(src[key].count(old), 1, old)
                src[key] = src[key].replace(old, new)
                bad = check(src)
                hit = [b for b in bad if b.startswith(want)]
                self.assertTrue(hit, 'not red at %r; got %s' % (want, bad))
                print('  %s → %s' % (want, hit[0]), flush=True)
        # 游戏内菜单：各改坏一次
        for key, old, new, check, want in [
            ('main', 'rc == -3', 'rc == -99', save_problems, 'save flow: -3 says snap_not_saved_logcap'),
            ('main', 'if (gameMode && host != 0 && snapDir() != null)', 'if (gameMode && snapDir() != null)', menu_problems, 'menu rows: snapMenuState / SnapEntry.menu are called under'),
            ('main', 'long before = NativeBridge.snapResult();', 'long before = 0;', save_problems, 'save flow: snapResult() is read before'),
            ('main', 'snapProbe.postDelayed(snapHide, 2000);', 'snapProbe.postDelayed(snapHide, 0);', save_problems, 'save flow: success rewrites the banner'),
            ('main', 'new Thread(() -> {   // 删约', 'new Runnable(() -> {   // 删约', save_problems, 'delete: runs off the UI thread'),
            ('main', 'SnapEntry.setEnabled(getFilesDir(), !on);', 'on = !on;', toggle_problems, 'toggle: flips the shared switch file'),
            ('main', 'actions.add(row.enabled ? this::snapDeleteAsk : null);', 'actions.add(this::snapDeleteAsk);', menu_problems, 'menu rows: DELETE opens snapDeleteAsk'),
            ('zh', '<string name="snap_delete_body">', '<string name="snap_delete_bodyX">', string_problems, 'strings: zh has no snap_delete_body'),
            ('lib', '        snapSetting.setChecked(SnapEntry.enabled(getFilesDir()));   // 游戏内菜单', '        // 游戏内菜单', library_problems, 'library toggle: onResume re-reads'),
            ('lib', 'button.setChecked(!checked);', 'button.getId();', library_problems, 'library toggle: a change writes'),
            ('lib', 'appSection.addView(snapSetting);', 'snapSetting.getId();', library_problems, 'library toggle: onCreate adds a CheckBox'),
            ('games', 'new File(state, SnapEntry.DIR + ".old")', 'new File(state, "snapshot.o")', library_problems, 'uninstall snapshot: the keep-saves branch'),
            ('games', 'GameInstall.keptBytes(GameSession.saveRoot(context.getFilesDir(), titleId), deleted)',
             'GameInstall.keptBytes(GameSession.saveRoot(context.getFilesDir(), titleId), cache, extra[0], extra[1])', library_problems, 'uninstall snapshot: footprint passes'),
            ('es', '<string name="snap_setting_note">', '<string name="snap_setting_noteX">', library_string_problems, 'library strings: es has no snap_setting_note'),
        ]:
            with self.subTest(mutant=key + ': ' + want):
                src = self.sources()
                self.assertGreaterEqual(src[key].count(old), 1, old)
                src[key] = src[key].replace(old, new)
                bad = check(src)
                hit = [b for b in bad if b.startswith(want)]
                self.assertTrue(hit, 'not red at %r; got %s' % (want, bad))
                print('  %s → %s' % (want, hit[0]), flush=True)


if __name__ == '__main__':
    unittest.main()
