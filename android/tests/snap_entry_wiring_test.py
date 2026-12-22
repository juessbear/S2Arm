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
- 回到这一刻（Task 7）：游戏进程每次装载原生库之前设 S2A_SNAP_MODE；全新启动且带随机串时读私有请求文件、对上才设 S2A_SNAP_RESTORE（确认过退回再设
  S2A_SNAP_SAVE_ROLLBACK）；没在恢复时先读一次 snap_result.tsv；菜单「回到…」先在后台问存档变没变再弹确认框；确认后写请求、删旧结果、起主进程，
  最后才收局；主进程等旧 :game 退出（500 ms × 40）再带 NEW_TASK | CLEAR_TASK 转给 GameActivity；onNewIntent 拒收；结果 7 个分类都有去处。
- 终审修复：「回到…」确认框的开关句看开关文件；开关行写明下次启动生效（6 种语言）；超时提示不叫玩家从桌面打开；删快照的工作线程在跑时
  存 / 回 / 删不可点、入口说 snap_busy；空间不够 / 记录超限 / 回不去三句长提示用只有「好」的提示框；转发页上按返回记一行再关。
负对照：每条各改坏一次，必须红在对应那一条。
"""
import re
import subprocess
import sys
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from app_ui_wiring_test import body, code, strings  # noqa: E402

ANDROID = Path(__file__).resolve().parents[1]
A = '{http://schemas.android.com/apk/res/android}'
FILES = {'bridge': ANDROID / 'native/bridge.cpp', 'java': ANDROID / 'app/src/main/java/org/s2arm/android/NativeBridge.java',
         'snapshot': ANDROID.parent / 'runtime/src/snapshot.c', 'thread': ANDROID.parent / 'runtime/src/thread.c',
         'selfcheck': ANDROID / 'native/runtime/platform/selfcheck_android.inc', 'main': ANDROID / 'app/src/main/java/org/s2arm/android/MainActivity.java',
         'en': ANDROID / 'app/src/main/res/values/strings.xml', 'zh': ANDROID / 'app/src/main/res/values-zh/strings.xml',
         'lib': ANDROID / 'app/src/main/java/org/s2arm/android/LibraryActivity.java', 'games': ANDROID / 'app/src/main/java/org/s2arm/android/GameLibrary.java',
         'es': ANDROID / 'app/src/main/res/values-es/strings.xml', 'fr': ANDROID / 'app/src/main/res/values-fr/strings.xml',
         'ja': ANDROID / 'app/src/main/res/values-ja/strings.xml', 'hant': ANDROID / 'app/src/main/res/values-b+zh+Hant/strings.xml',
         'manifest': ANDROID / 'app/src/main/AndroidManifest.xml', 'styles': ANDROID / 'app/src/main/res/values/styles.xml',
         'relaunch': ANDROID / 'app/src/main/java/org/s2arm/android/SnapRelaunchActivity.java'}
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
    # 026f024f8 U6：JNI stopGame 一进来就锁存停局（关游戏线程准入），恢复出来的线程准入拿到 STOPPING 没就位，恢复 2 秒后判失败。
    #   恢复忙时 stopGame 不锁存、不走合作退出，交给 stop_game 等恢复做完再锁存
    jni = code(body(src['bridge'], 'Java_org_s2arm_android_NativeBridge_stopGame('))
    hold, req, coop = jni.find('host->stop_deferred.store(s2a_snap_restore_busy())'), jni.find('api->stop->request_stop('), jni.find('bool cooperative =')
    need(0 <= hold < coop < req and '!host->stop_deferred.load() &&' in jni[coop:jni.find(';', coop)]
         and re.search(r'if \(!cooperative && !host->stop_deferred\.load\(\)\)', jni) is not None,
         'stop defers while restoring: JNI stopGame latches the stop (and tries the cooperative exit) only when no restore is running')
    late = pre.find('if (host->stop_deferred.load())')
    need(0 <= late and 0 <= pre.find('request_stop(', late) and 0 <= pre.find('s2a_android_runtime_request_stop(1)', late)
         and pre.find('usleep(10000)') < late,
         'stop defers while restoring: stop_game latches the deferred stop right after the restore wait, before the deadline loop')
    # 准入时拿到 STOPPING 的线程等停局标志时登记安全等待：收局点名（writer epoch）不等它，不再卡到 1500 ms 兜底
    adm = code(body(src['thread'], 'static void guest_admit_android(void)'))
    st = adm.find('S2A_GUEST_ADMIT_STOPPING')
    need(0 <= st < adm.find('vm_wait_safe = 1') < adm.find('while (!atomic_load(&g_session_stop))'),
         'admit stopping is census-safe: the STOPPING wait publishes vm_wait_safe before it loops')
    need(0 <= st < adm.find('atomic_fetch_add(&g_snap_admit_stopped, 1)') < adm.find('while (!atomic_load(&g_session_stop))'),
         'admit stopping is census-safe: the STOPPING path counts itself for the restore')
    ts = code(body(src['thread'], 'int s2a_snap_threads_start(void)'))
    need('atomic_load(&g_snap_settled) < started && !atomic_load(&g_snap_admit_stopped)' in ts
         and 0 <= ts.find('if (atomic_load(&g_snap_admit_stopped))') < ts.find('2 秒内没就位'),
         'admit stopping is census-safe: the restore stops waiting at once and reports the stop (not red) before the 2 s check')
    # 玩家点「回到这一刻」：本进程自己发起的收局，HostApi 回显的 onSessionStop 不弹英文调试 Toast（026f024f8 U4 盖在「正在回到…」上），其他退出照旧
    main = code(src['main'])
    rn = code(body(src['main'], 'private void snapRestoreNow(boolean rollback)'))
    need(0 <= rn.find('snapRelaunching = true;') < rn.find('stopGame("snapshot restore", true);'),
         'restore stop is quiet: snapRestoreNow marks snapRelaunching before it stops the game')
    ss = code(body(src['main'], 'public void onSessionStop(int reason, String detail)'))
    q = ss.find('if (snapRelaunching)')
    need(0 <= q < ss.find('Toast.makeText') and 0 <= q < ss.find('status.setText') and 'return;' in ss[q:ss.find('Toast.makeText')]
         and 'stopGame(' in ss[q:ss.find('return;', q)],
         'restore stop is quiet: onSessionStop skips the status line and Toast (but still stops) while relaunching')
    need('private volatile boolean snapRelaunching;' in main, 'restore stop is quiet: snapRelaunching is a volatile field')
    # 存档途中 activity 被系统销毁（a76db89f8 U7：excludeFromRecents 的 :game task 在 HOME 时被裁）：先等存完再收局，前台服务留着
    sv = code(body(src['main'], 'private void snapSave()'))
    need(0 <= sv.find('if (rc != 0)') < sv.find('snapSaveBefore = before;') < sv.find('snapWatch('),
         'save survives destroy: snapSave records the running save only after the request is accepted')
    sw = code(body(src['main'], 'private void snapWatch(long before, long prevBytes, long deadline)'))
    need(sw.count('snapSaveBefore = SNAP_NONE;') >= 2,
         'save survives destroy: snapWatch clears the running save when the result arrives and at the deadline')
    od = code(body(src['main'], 'protected void onDestroy()'))
    g = od.find('boolean saving = gameMode && !gameStopping && host != 0 && snapSaveBefore != SNAP_NONE;')
    need(0 <= g < od.find('if (saving) stopAfterSave();') < od.find('else if (gameMode) stopGame("activity destroyed", false);')
         and 'if (!saving) host = 0;' in od,
         'save survives destroy: onDestroy keeps the session and host while a save runs, and stops at once otherwise')
    sa = code(body(src['main'], 'private void stopAfterSave()'))
    need('NativeBridge.snapResult()' in sa and 'deadline' in sa and 'postDelayed(this, 250)' in sa
         and 0 <= sa.find('stopGame("activity destroyed", false);') < sa.find('host = 0;'),
         'save survives destroy: stopAfterSave polls the save result until it changes or the deadline, then stops the game')
    # 存到一半被结束（U7-B）：发请求前写标记、拿到结果或自己正常收局时删；下次开游戏（不是恢复局）读一次，没存上才说
    need(0 <= sv.find('SnapEntry.markSaving(dir, System.currentTimeMillis())') < sv.find('NativeBridge.snapRequestSave(')
         < sv.find('if (rc != 0) SnapEntry.clearSaving(dir);') < sv.find('if (rc == -2)'),
         'killed save notice: snapSave marks the save before the request and clears it when the request is refused')
    sw_hit = sw.find('if (now != before) {')
    need(sw_hit >= 0 and 'SnapEntry.clearSaving(' in sw[sw_hit:sw.find('return;', sw_hit)],
         'killed save notice: snapWatch clears the mark when the result arrives')
    ch = sa.find('if (now != before) snapClearSaving();')
    need(0 <= ch < sa.find('stopGame("activity destroyed", false);'),
         'killed save notice: stopAfterSave clears the mark only when the save result arrived')
    sg = code(body(src['main'], 'private void stopGame(String why, boolean normal, boolean cleanEnd)'))
    need('if (cleanEnd) snapClearSaving();' in sg, 'killed save notice: a clean stop of our own clears the mark')
    rr = main.find('if (gameMode && !snapRestoring) readSnapResult();')
    need(0 <= rr < main.find('if (gameMode && !snapRestoring) readSnapKilled();'),
         'killed save notice: onCreate reads the mark after the restore result, not in a restore process')
    rk = code(body(src['main'], 'private void readSnapKilled()'))
    need(0 <= rk.find('SnapEntry.takeKilledSave(') < rk.find('snapNotice(R.string.snap_save_killed)'),
         'killed save notice: readSnapKilled consumes the mark and shows the notice only when the save was cut off')
    need(all('name="snap_save_killed"' in src[k] for k in ('en', 'zh', 'hant', 'es', 'fr', 'ja')),
         'killed save notice: snap_save_killed in all six languages')
    need('new File(state, SnapEntry.SAVING_FILE)' in src['games'], 'killed save notice: deleting a game also deletes the mark')
    # 构造期的开关来源行 / 确定基址行：会话日志开了以后补打（s2a_selfcheck 在会话日志开了之后跑，打「Android 自检」那行之后补）
    sc = code(body(src['selfcheck'], 'int s2a_selfcheck(void)'))
    need(0 <= sc.find('LOG("Android 自检：持有窗口') < sc.find('s2a_snap_addr_report()'),
         'early snap lines replayed: s2a_selfcheck calls s2a_snap_addr_report after its own log line')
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
    need(m is not None and 'row.enabled && !snapDeleting ? this::snapDeleteAsk : null' in m.group(1), 'menu rows: DELETE opens snapDeleteAsk (null when not clickable)')
    need('R.string.snap_toggle_on' in fn and 'R.string.snap_toggle_off' in fn and 'SnapEntry.enabled(' in fn and 'this::snapToggle' in fn,
         'menu rows: the switch row reads SnapEntry.enabled and calls snapToggle')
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


# Q5-A：游戏内开关行写明「下次启动生效」（zh 原文；其余语言要带括号里的同义后缀）
TOGGLE_ZH = {'snap_toggle_on': '即时存档：开（下次启动生效）', 'snap_toggle_off': '即时存档：关（下次启动生效）'}
# 游戏库应用没有单款的桌面图标：超时提示不叫玩家「从桌面 / 主屏幕」打开
HOME_WORDS = {'en': 'home screen', 'zh': '桌面', 'es': 'pantalla de inicio', 'fr': 'écran d’accueil', 'ja': 'ホーム画面', 'hant': '主畫面'}


def string_problems(src):
    bad = []
    for lang in ('en', 'zh', 'es', 'fr', 'ja', 'hant'):
        table = strings(src[lang])
        for name, zh in TOGGLE_ZH.items():
            text = table.get(name) or ''
            if (lang == 'zh' and text != zh) or re.search(r'[（(][^（()）]+[）)]$', text) is None:
                bad.append('strings: %s %s does not say it takes effect next start' % (lang, name))
        if HOME_WORDS[lang] in (table.get('snap_relaunch_timeout') or ''):
            bad.append('strings: %s snap_relaunch_timeout still says to open the game from the home screen' % lang)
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


def blank_literals(text):
    """字符串 / 字符字面量的内容换成等长的 x（位置不变），数花括号时不受字面量里的括号影响。"""
    return re.sub(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', lambda m: m.group()[0] + 'x' * (len(m.group()) - 2) + m.group()[-1], text)


def enclosing(text, pos):
    """pos 所在的各层花括号块的头（从上一个 ; { } 到这个 { 之间的文字），外层在前。"""
    flat, stack = blank_literals(text), []
    for i, c in enumerate(flat[:pos]):
        if c == '{':
            stack.append(i)
        elif c == '}' and stack:
            stack.pop()
    return [text[max(flat.rfind(';', 0, i), flat.rfind('{', 0, i), flat.rfind('}', 0, i)) + 1:i].strip() for i in stack]


def line_at(text, pos):
    return text[text.rfind('\n', 0, pos) + 1:text.find('\n', pos)]


# Task 7 的新字符串 → (占位符个数, zh 原文：brief 文案表 / iOS zh-Hans 原文，%@ → %1$s)
RESTORE_STRINGS = {
    'snap_restore_confirm_title': (0, '回到存下的那一刻？'),
    'snap_restore_confirm_body': (0, '现在这一局那一刻之后的进度会丢掉，游戏会重新启动。'),
    'snap_save_changed_title': (0, '回到存下的那一刻？'),
    'snap_save_changed_body': (0, '存下那一刻之后游戏又存过档。回去会把游戏存档也退回那一刻；现在的存档会先备份。'),
    'snap_save_changed_go': (0, '回去'),
    'snap_restore_at': (1, '回到上次存下的这一刻（%1$s）'),
    'snap_restore_off_note': (0, '即时存档开关关着：回去之后这一局不能再存新的一刻，打开开关并重启游戏后才行。'),
    'snap_restore_failed': (1, '这次回不去：%1$s'),
    'snap_relaunching': (0, '正在回到存下的那一刻…'),
    'snap_relaunch_timeout': (0, '游戏没在 20 秒内退出，没能回到那一刻。请重新打开游戏，再到菜单里点「回到上次存下的这一刻」。'),
    'snap_restored': (0, '已回到存下的那一刻'),
    'snap_result_old': (0, '这一刻是旧版存的，这一版接不上。快照还在，没有删；游戏照常开始了。'),
    'snap_result_elsewhere': (0, '这次没能把游戏放回存的时候的内存位置。完全退出后重新打开游戏再试一次；快照还在。'),
    'snap_result_broken': (0, '这一刻读不了（可能存的时候没存完）。游戏照常开始了。'),
    'snap_result_midway': (0, '回到这一刻没成功，请重新打开游戏；如果存档有问题，存档备份在 snap_save_backup。'),
}


def restore_problems(src):
    bad = []

    def need(ok, what):
        if not ok:
            bad.append(what)

    main = code(src['main'])
    create = code(body(src['main'], 'public void onCreate(Bundle state)'))
    load = create.find('loadRuntime(getIntent())')
    # 开关：每次装载都设（含 state != null 的系统重建），在 loadRuntime 之前、gameMode 里
    at = create.find('Os.setenv("S2A_SNAP_MODE", SnapEntry.modeEnv(SnapEntry.enabled(getFilesDir())), true)')
    heads = enclosing(create, at) if at >= 0 else []
    need(0 <= at < load and any('gameMode' in h for h in heads) and not any('state == null' in h for h in heads),
         'mode env every load: S2A_SNAP_MODE is set from the switch file in gameMode before loadRuntime, outside state == null')
    # 恢复请求：全新启动、带随机串才处理；读私有请求文件、读完就删、parseRequest 对上才设 S2A_SNAP_RESTORE
    at = create.find('Os.setenv("S2A_SNAP_RESTORE", snapDir().getPath(), true)')
    heads = enclosing(create, at) if at >= 0 else []
    block = next((h for h in heads if 'state == null' in h and 'SnapEntry.EXTRA' in h and 'gameMode' in h), None)
    seg = create[create.find(block):at] if block else ''
    need(0 <= at < load and block is not None and 'SnapEntry.REQUEST_FILE' in seg and '.delete()' in seg
         and 0 <= seg.find('.delete()') < seg.find('SnapEntry.parseRequest(') and 'getIntent().getStringExtra(SnapEntry.EXTRA)' in seg,
         'restore env fresh only: the player S2A_SNAP_RESTORE is set under gameMode && state == null && SnapEntry.EXTRA, after reading, deleting and parseRequest of the request file')
    rest = create[at:load] if 0 <= at < load else ''
    need('Os.setenv("S2A_SNAP_SAVE_ROLLBACK", "1", true)' in rest and re.search(r'if \(\w+\.rollback\)', rest) is not None and 'snapRestoring = true' in rest
         and 'Snapshot restore request accepted (rollback=' in rest and 'Snapshot restore request rejected: ' in seg,
         'restore env fresh only: rollback sets S2A_SNAP_SAVE_ROLLBACK=1, snapRestoring = true, accepted / rejected are logged')
    dbg = create.find('DebugSnapRestore.dir(')
    heads = enclosing(create, dbg) if dbg >= 0 else []
    need(any('!snapRestoring' in h and 'state == null' in h for h in heads), 'restore env fresh only: the debug restore path only runs when !snapRestoring')
    # 恢复结果：每次起游戏进程（不在恢复）都先读一次；恢复局起来后轮询
    at = create.find('readSnapResult()')
    heads = enclosing(create, at) if at >= 0 else []
    need(0 <= at < load and '!snapRestoring' in line_at(create, at) and 'state == null' not in line_at(create, at)
         and not any('state == null' in h for h in heads), 'result every start: readSnapResult() runs before loadRuntime when !snapRestoring, outside state == null')
    need(re.search(r'if \(snapRestoring\) watchSnapResult\(0\);', create) is not None and load < create.find('watchSnapResult(0)'),
         'result every start: a restoring start polls with watchSnapResult(0) after loadRuntime')
    # 请求在收局之前写好、主进程在收局之前起
    now = code(body(src['main'], 'private void snapRestoreNow(boolean rollback)'))
    stop = now.find('stopGame("snapshot restore", true)')
    write, move, result, start = now.find('SnapEntry.requestText(nonce, titleId, rollback)'), now.find('Files.move('), now.find('SnapEntry.RESULT_FILE'), now.find('startActivity(')
    need(stop >= 0 and 0 <= write < move < stop and 0 <= result < stop and 0 <= start < stop and 'SnapEntry.REQUEST_FILE' in now
         and 'UUID.randomUUID()' in now and '.putExtra(SnapEntry.EXTRA, nonce)' in now and 'setClass(this, SnapRelaunchActivity.class)' in now and 'MainActivity.class' not in now,
         'request before stop: snapRestoreNow writes the request (tmp + move), deletes the old result and starts SnapRelaunchActivity before stopGame')
    guard = now[now.rfind('try {', 0, start):stop] if 0 <= start < stop else ''
    need(re.search(r'try \{ startActivity\(i\); \}\s*catch \(RuntimeException', guard) is not None and 'R.string.snap_restore_failed' in guard
         and 'request.delete()' in guard and 'return;' in guard, 'request before stop: a failed startActivity deletes the request, says snap_restore_failed and does not stop the game')
    catch = now[now.find('catch (java.io.IOException'):start] if 0 <= now.find('catch (java.io.IOException') < start else ''
    need('R.string.snap_restore_failed' in catch and 'return;' in catch, 'request before stop: a failed write says snap_restore_failed and does not stop the game')
    need(all(k in now for k in ('removeExtra(GameResume.EXTRA)', 'removeExtra(GameActivity.SWITCH_EXTRA)', 'FLAG_ACTIVITY_NEW_TASK'))
         and 'Snapshot restore relaunch requested (rollback=" + rollback + ")' in now and 'Snapshot restore requested' not in now,
         'request before stop: the forwarded intent drops GameResume / SWITCH, is NEW_TASK, and is logged as relaunch requested')
    # 主进程等旧 :game 退出
    page = create.find('if (this instanceof SnapRelaunchActivity) {')
    pb = code(body(create, 'if (this instanceof SnapRelaunchActivity) {')) if page >= 0 else ''
    need(0 <= page < create.find('if (!gameMode) {') and 'getIntent().hasExtra(SnapEntry.EXTRA)' in pb and 'snapRelaunch(titleId, 0)' in pb
         and 'finish()' in pb and pb.rstrip('}').rstrip().endswith('return;'),
         'wait old process: only SnapRelaunchActivity hands a SnapEntry.EXTRA launch to snapRelaunch (otherwise finishes) and returns before any other start-up')
    branch = create[create.find('if (!gameMode) {'):load]
    snap, fwd = branch.find('getIntent().hasExtra(SnapEntry.EXTRA)'), branch.find('forwardToGame(titleId, false)')
    need(0 <= snap < fwd and 'getIntent().removeExtra(SnapEntry.EXTRA)' in branch[snap:fwd] and 'snapRelaunch(' not in branch,
         'relaunch page: the exported MainActivity ignores SnapEntry.EXTRA (drops it, logs, starts normally)')
    wait = code(body(src['main'], 'private void snapRelaunch(String titleId, int tries)'))
    need('GameActivity.runningPid(this) == 0' in wait and 'tries >= 40' in wait and 'R.string.snap_relaunch_timeout' in wait
         and re.search(r'postDelayed\(\(\) -> snapRelaunch\(titleId, tries \+ 1\), 500\)', wait) is not None and 'forwardToGame(titleId, true)' in wait
         and 'R.string.snap_relaunching' in wait and 'finish()' in wait[wait.find('tries >= 40'):],
         'wait old process: snapRelaunch polls runningPid every 500 ms, at most 40 times, then forwards fresh or says snap_relaunch_timeout and finishes')
    tail = wait[wait.find('tries >= 40'):wait.find('tries == 0')] if 0 <= wait.find('tries >= 40') < wait.find('tries == 0') else ''
    need('AlertDialog.Builder(this)' in tail and '.setMessage(R.string.snap_relaunch_timeout)' in tail and '(d, w) -> finish()' in tail
         and 'setOnCancelListener(d -> finish())' in tail and 'setCanceledOnTouchOutside(false)' in tail and 'Toast' not in tail,
         'relaunch page: the 20 s timeout is a dialog (OK / back finish, outside touch does not), not a Toast')
    first = wait[wait.find('tries == 0'):] if wait.find('tries == 0') >= 0 else ''
    need('0xCC000000' in first and 'Gravity.CENTER' in first and 'WRAP_CONTENT' in first and 'Color.BLACK' not in first,
         'relaunch page: the waiting text is a small centred translucent panel, not a full-screen opaque page')
    acts = {n.attrib.get(A + 'name'): n for n in ET.fromstring(src['manifest']).findall('./application/activity')}
    act = acts.get('.SnapRelaunchActivity')
    styles = {n.attrib['name']: {i.attrib['name']: (i.text or '').strip() for i in n.findall('item')} for n in ET.fromstring(src['styles']).findall('style')}
    theme = styles.get('SnapRelaunchTheme', {})
    need(act is not None and act.attrib.get(A + 'exported') == 'false' and A + 'process' not in act.attrib and act.attrib.get(A + 'excludeFromRecents') == 'true'
         and act.attrib.get(A + 'theme') == '@style/SnapRelaunchTheme' and act.attrib.get(A + 'taskAffinity') not in (None, '', '${applicationId}.game')
         and A + 'screenOrientation' not in act.attrib and theme.get('android:windowIsTranslucent') == 'true'
         and theme.get('android:windowBackground') == '@android:color/transparent',
         'relaunch page: manifest declares SnapRelaunchActivity in the main process, not exported, translucent theme, own task, excluded from recents')
    need(re.search(r'public final class SnapRelaunchActivity extends MainActivity\b', code(src['relaunch'])) is not None,
         'relaunch page: SnapRelaunchActivity extends MainActivity')
    fw = code(body(src['main'], 'private void forwardToGame(String titleId, boolean fresh)'))
    need(re.search(r'if \(fresh\)[^;]*FLAG_ACTIVITY_NEW_TASK \| android\.content\.Intent\.FLAG_ACTIVITY_CLEAR_TASK', fw) is not None
         and 'GameActivity.launch(this, getIntent(), titleId)' in fw and 'startActivity(' in fw and 'finish()' in fw,
         'fresh task: forwardToGame adds NEW_TASK | CLEAR_TASK when fresh')
    # onNewIntent 拒收；随机串是控制 extra
    ni = code(body(src['main'], 'protected void onNewIntent('))
    m = re.search(r'if \(([^\n]*)hasExtra\(SnapEntry\.EXTRA\)\)\s*throw new IllegalStateException\("Snapshot restore requires a fresh process"\);', ni)
    controls = main[main.find('CONTROL_EXTRAS = '):main.find('));', main.find('CONTROL_EXTRAS = '))]
    need(m is not None and 'BuildConfig.DEBUG' not in m.group(1) and 'SnapEntry.EXTRA' in controls,
         'new intent rejects: onNewIntent throws for SnapEntry.EXTRA in every build, and it is a control extra')
    # 菜单「回到…」与确认
    fn = code(body(src['main'], 'private void showTouchMenu()'))
    m = re.search(r'case RESTORE:(.*?)break;', fn, re.S)
    need(m is not None and 'R.string.snap_restore_at' in m.group(1) and 'snapWhen(SnapEntry.when(snapPath))' in m.group(1)
         and 'row.enabled && !snapDeleting ? this::snapRestoreAsk : null' in m.group(1), 'restore row: RESTORE lists snap_restore_at (snapshot time) and opens snapRestoreAsk')
    sw = code(body(src['main'], 'private String snapWhen(long at)'))
    need(re.search(r'if \(!android\.text\.format\.DateUtils\.isToday\(at\)\)\s*flags \|= android\.text\.format\.DateUtils\.FORMAT_SHOW_DATE \| android\.text\.format\.DateUtils\.FORMAT_NUMERIC_DATE;', sw) is not None
         and 'int flags = android.text.format.DateUtils.FORMAT_SHOW_TIME;' in sw and 'DateUtils.formatDateTime(this, at, flags)' in sw,
         'restore row: snapWhen shows the time today, short date + time on other days (iOS snap_when_text)')
    ask = code(body(src['main'], 'private void snapRestoreAsk()'))
    t, c, ui = ask.find('new Thread('), ask.find('NativeBridge.snapSaveChanged('), ask.find('runOnUiThread(')
    need(0 <= t < c < ui and 'changed != 0' in ask, 'restore row: snapRestoreAsk asks snapSaveChanged off the UI thread, then shows the dialog on it (changed != 0)')
    # 开关关着那一句看开关文件（新进程读的就是它），不看这个进程构造期定下的开关位（restoreWhileOff(snapMenuState)）
    need('snapRestoreDialog(changed != 0, !SnapEntry.enabled(getFilesDir()))' in ask and 'restoreWhileOff' not in ask and 'snapMenuState' not in ask,
         'restore row: the off note follows the switch file (!SnapEntry.enabled(getFilesDir())), not this process\'s switch bit')
    dlg = code(body(src['main'], 'private void snapRestoreDialog(boolean changed, boolean off)'))
    need(all('R.string.' + k in dlg for k in ('snap_restore_confirm_title', 'snap_restore_confirm_body', 'snap_save_changed_title', 'snap_save_changed_body',
                                              'snap_save_changed_go', 'snap_restore_off_note')) and 'android.R.string.cancel' in dlg
         and 'snapRestoreNow(changed)' in dlg and dlg.find('setPositiveButton') < dlg.find('snapRestoreNow(changed)'),
         'restore row: the dialog picks unchanged / changed wording, adds the off note, and restores only from the confirm button')
    # 结果分类
    rd = code(body(src['main'], 'private boolean readSnapResult()'))
    need(all('case %s:' % o in rd for o in ('OK', 'NEEDS_CONFIRM', 'OLD', 'ELSEWHERE', 'BROKEN', 'MIDWAY', 'UNKNOWN')) and 'SnapEntry.parseResult(' in rd
         and 'Snapshot restore result: ' in rd, 'result outcomes: readSnapResult handles all 7 outcomes and logs the result')
    for o, k in (('OK', 'R.string.snap_restored'), ('OLD', 'R.string.snap_result_old'), ('ELSEWHERE', 'R.string.snap_result_elsewhere'),
                 ('BROKEN', 'R.string.snap_result_broken'), ('MIDWAY', 'R.string.snap_result_midway'), ('UNKNOWN', 'Log.w(')):
        m = re.search(r'case %s:(.*?)break;' % o, rd, re.S)
        need(m is not None and k in m.group(1), 'result outcomes: %s says %s' % (o, k))
    m = re.search(r'case NEEDS_CONFIRM:(.*?)break;', rd, re.S)
    need(m is not None and 'snapRestoreDialog(true, !SnapEntry.enabled(getFilesDir()))' in m.group(1),
         'result outcomes: NEEDS_CONFIRM asks again with the save-changed dialog, with the off note when the switch is off (confirm → snapRestoreNow(true))')
    m = re.search(r'case OK:(.*?)break;', rd, re.S)
    need(m is not None and re.search(r'if \(snapRestoring\) snapToast\(R\.string\.snap_restored\)', m.group(1)) is not None,
         'result outcomes: OK is only said in the restoring process (a leftover OK on a normal start is just logged)')
    need(re.search(r'outcome == SnapEntry\.Outcome\.MIDWAY && snapRestoring\)[^;]*return true;', rd) is not None and rd.find('Outcome.MIDWAY && snapRestoring') < rd.find('.delete()'),
         'result outcomes: MIDWAY seen by the restoring process is kept for the next start (not deleted)')
    need('isEmpty()' in rd and rd.find('isEmpty()') < rd.find('SnapEntry.parseResult('), 'result outcomes: an empty file (engine still writing) is not consumed')
    w = code(body(src['main'], 'private void watchSnapResult(int tries)'))
    need('readSnapResult()' in w and re.search(r'postDelayed\(\(\) -> \{.*\}, 1000\)', w, re.S) is not None and 'tries >= 119' in w and 'Log.w(' in w,
         'result outcomes: watchSnapResult reads every 1 s for at most 120 s, then logs')
    return bad


def restore_string_problems(src):
    bad = []
    for lang in ('en', 'zh', 'es', 'fr', 'ja', 'hant'):
        table = strings(src[lang])
        for name, (count, zh) in RESTORE_STRINGS.items():
            text = table.get(name)
            if not text:
                bad.append('restore strings: %s has no %s' % (lang, name))
            elif len(re.findall(r'%\d\$s', text)) != count or '%@' in text:
                bad.append('restore strings: %s %s has the wrong placeholders' % (lang, name))
            elif lang == 'zh' and text != zh:
                bad.append('restore strings: zh %s differs from the brief / iOS text' % name)
    return bad


def guard_problems(src):
    bad = []

    def need(ok, what):
        if not ok:
            bad.append(what)

    main = code(src['main'])
    # 删快照在工作线程上跑：跑着时菜单里存 / 回 / 删不可点，存 / 回的入口直接说 snap_busy
    d = code(body(src['main'], 'private void snapDelete()'))
    need(re.search(r'private volatile boolean snapDeleting;', main) is not None
         and 0 <= d.find('snapDeleting = true;') < d.find('new Thread(') < d.find('NativeBridge.snapDelete(') < d.find('snapDeleting = false;') < d.find('runOnUiThread('),
         'delete race: snapDeleting (volatile) is set before the delete worker starts and cleared when the native delete returns')
    for sig in ('private void snapSave()', 'private void snapRestoreAsk()'):
        fn = code(body(src['main'], sig))
        g = fn.find('if (snapDeleting) { snapToast(R.string.snap_busy); return; }')
        need(0 <= g < fn.find('snapDir()'), 'delete race: %s returns early with snap_busy while deleting' % sig)
    fn = code(body(src['main'], 'private void showTouchMenu()'))
    for item, ref in (('SAVE', 'snapDeleting ? null : this::snapSave'), ('RESTORE', 'row.enabled && !snapDeleting ? this::snapRestoreAsk : null'),
                      ('DELETE', 'row.enabled && !snapDeleting ? this::snapDeleteAsk : null')):
        m = re.search(r'case %s:(.*?)break;' % item, fn, re.S)
        need(m is not None and ref in m.group(1), 'delete race: the %s row is not clickable while deleting' % item)
    # 长句失败提示用只有「好」的提示框（安卓 12+ Toast 只显示两行）；短句照旧 Toast
    #   存档结果的空间不够走 snapFailed(true, …)：前台马上提示框，不在前台回来再用提示框说（snap_later_notice_test.py 跑行为）
    for name, n in (('snap_no_space', 1), ('snap_not_saved_logcap', 1), ('snap_restore_failed', 2)):
        cnt = main.count('snapNotice(R.string.%s' % name) + (main.count('snapFailed(true, R.string.%s' % name) if name == 'snap_no_space' else 0)
        need('snapToast(R.string.%s' % name not in main and 'snapFailed(false, R.string.%s' % name not in main and cnt == n,
             'failure dialogs: %s is an OK-only dialog (snapNotice), not a Toast' % name)
    nb = code(body(src['main'], 'private void snapNotice('))
    need('AlertDialog.Builder(this)' in nb and 'getString(res, args)' in nb and 'setPositiveButton(android.R.string.ok, null)' in nb
         and 'setNegativeButton' not in nb and 'setCancelable(false)' not in nb, 'failure dialogs: snapNotice shows a cancelable dialog with only OK')
    need('snapToast(R.string.snap_busy)' in main and 'snapToast(R.string.snap_not_saved)' in main, 'failure dialogs: short notices stay Toasts')
    # 转发页上按返回：记一行再关
    back = code(body(src['main'], 'private void snapRelaunchBack()'))
    need(0 <= back.find('Log.i("S2Arm", "Snapshot restore relaunch: waiting page closed by player")') < back.find('finish()'),
         'relaunch back: snapRelaunchBack logs the player closing the waiting page, then finishes')
    ob = code(body(src['main'], 'public void onBackPressed()'))
    need(0 <= ob.find('if (this instanceof SnapRelaunchActivity) snapRelaunchBack();') < ob.find('onGameBack()'),
         'relaunch back: onBackPressed (API < 34) sends the waiting page to snapRelaunchBack')
    pb = code(body(src['main'], 'if (this instanceof SnapRelaunchActivity) {'))
    need(re.search(r'if \(Build\.VERSION\.SDK_INT >= 34\)\s*getOnBackInvokedDispatcher\(\)\.registerOnBackInvokedCallback\([^;]*this::snapRelaunchBack\);', pb) is not None,
         'relaunch back: the waiting page registers snapRelaunchBack as its back callback on API 34+')
    acts = {n.attrib.get(A + 'name'): n for n in ET.fromstring(src['manifest']).findall('./application/activity')}
    act = acts.get('.SnapRelaunchActivity')
    need(act is not None and act.attrib.get(A + 'enableOnBackInvokedCallback') == 'true',
         'relaunch back: the manifest opts SnapRelaunchActivity into OnBackInvokedCallback (same as the game page)')
    return bad


class SnapEntryWiringTest(unittest.TestCase):
    def sources(self):
        return {k: p.read_text(encoding='utf-8') for k, p in FILES.items()}

    def test_stop_waits_restore(self):
        self.assertEqual([b for b in problems(self.sources()) if b.startswith('stop waits restore')], [])

    def test_stop_defers_while_restoring(self):
        self.assertEqual([b for b in problems(self.sources()) if b.startswith(('stop defers while restoring', 'admit stopping is census-safe'))], [])

    def test_early_snap_lines_replayed(self):
        self.assertEqual([b for b in problems(self.sources()) if b.startswith('early snap lines replayed')], [])

    def test_save_survives_destroy(self):
        self.assertEqual([b for b in problems(self.sources()) if b.startswith('save survives destroy')], [])

    def test_killed_save_notice(self):
        self.assertEqual([b for b in problems(self.sources()) if b.startswith('killed save notice')], [])

    def test_restore_stop_quiet(self):
        self.assertEqual([b for b in problems(self.sources()) if b.startswith('restore stop is quiet')], [])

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

    def restore(self, prefix):
        return [b for b in restore_problems(self.sources()) if b.startswith(prefix)]

    def test_mode_env_every_load(self):
        self.assertEqual(self.restore('mode env every load'), [])

    def test_restore_env_fresh_only(self):
        self.assertEqual(self.restore('restore env fresh only'), [])

    def test_request_before_stop(self):
        self.assertEqual(self.restore('request before stop'), [])

    def test_wait_old_process(self):
        self.assertEqual(self.restore('wait old process'), [])

    def test_fresh_task(self):
        self.assertEqual(self.restore('fresh task'), [])

    def test_relaunch_page(self):
        self.assertEqual(self.restore('relaunch page'), [])

    def test_new_intent_rejects(self):
        self.assertEqual(self.restore('new intent rejects'), [])

    def test_restore_row(self):
        self.assertEqual(self.restore('restore row'), [])

    def test_result_outcomes(self):
        self.assertEqual(self.restore('result outcomes'), [])

    def test_result_every_start(self):
        self.assertEqual(self.restore('result every start'), [])

    def test_restore_strings(self):
        self.assertEqual(restore_string_problems(self.sources()), [])

    def test_delete_race(self):
        self.assertEqual([b for b in guard_problems(self.sources()) if b.startswith('delete race')], [])

    def test_failure_dialogs(self):
        self.assertEqual([b for b in guard_problems(self.sources()) if b.startswith('failure dialogs')], [])

    def test_relaunch_back(self):
        self.assertEqual([b for b in guard_problems(self.sources()) if b.startswith('relaunch back')], [])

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
            ('bridge', 'if (!cooperative && !host->stop_deferred.load())', 'if (!cooperative)', 'stop defers while restoring: JNI stopGame'),
            ('bridge', '    if (host->stop_deferred.load()) {', '    if (false) {', 'stop defers while restoring: stop_game latches'),
            ('thread', 'glock(); self->vm_wait_safe = 1; pthread_mutex_unlock(&G);', '', 'admit stopping is census-safe: the STOPPING wait'),
            ('thread', '        if (atomic_load(&g_snap_admit_stopped)) {', '        if (0) {', 'admit stopping is census-safe: the restore stops'),
            ('selfcheck', 's2a_snap_addr_report()', 's2a_snap_addr_report_x()', 'early snap lines replayed'),
            ('main', '        snapRelaunching = true;\n', '', 'restore stop is quiet: snapRestoreNow marks'),
            ('main', '        if (snapRelaunching) {', '        if (false) {', 'restore stop is quiet: onSessionStop skips'),
            ('main', '        snapSaveBefore = before;', '', 'save survives destroy: snapSave records'),
            ('main', 'boolean saving = gameMode && !gameStopping && host != 0 && snapSaveBefore != SNAP_NONE;', 'boolean saving = false;', 'save survives destroy: onDestroy keeps'),
            ('main', '        if (!saving) host = 0;', '        host = 0;', 'save survives destroy: onDestroy keeps'),
            ('main', 'h.postDelayed(this, 250); return;', 'return;', 'save survives destroy: stopAfterSave polls'),
            ('main', '        if (rc != 0) SnapEntry.clearSaving(dir);\n', '', 'killed save notice: snapSave marks'),
            ('main', 'if (now != before) snapClearSaving();', 'snapClearSaving();', 'killed save notice: stopAfterSave clears'),
            ('main', 'if (cleanEnd) snapClearSaving();', '', 'killed save notice: a clean stop'),
            ('main', 'if (gameMode && !snapRestoring) readSnapKilled();', 'if (gameMode) readSnapKilled();', 'killed save notice: onCreate reads'),
            ('ja', 'name="snap_save_killed"', 'name="snap_save_killed_x"', 'killed save notice: snap_save_killed in all six'),
            ('games', 'new File(state, SnapEntry.SAVING_FILE)', 'new File(state, SnapEntry.DIR)', 'killed save notice: deleting a game'),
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
            ('main', 'actions.add(row.enabled && !snapDeleting ? this::snapDeleteAsk : null);', 'actions.add(this::snapDeleteAsk);', menu_problems, 'menu rows: DELETE opens snapDeleteAsk'),
            ('zh', '即时存档：开（下次启动生效）', '即时存档：开', string_problems, 'strings: zh snap_toggle_on does not say'),
            ('fr', 'Sauvegarde instantanée : désactivée (', 'Sauvegarde instantanée : désactivée [', string_problems, 'strings: fr snap_toggle_off does not say'),
            ('en', 'Open the game again, then', 'Open the game again from the home screen, then', string_problems, 'strings: en snap_relaunch_timeout still says'),
            ('main', '        snapDeleting = true;', '', guard_problems, 'delete race: snapDeleting (volatile) is set'),
            ('main', '        snapDeleting = false;', '', guard_problems, 'delete race: snapDeleting (volatile) is set'),
            ('main', 'if (snapDeleting) { snapToast(R.string.snap_busy); return; }   // 正在删快照\n        File dir = snapDir();\n        if (dir == null || host == 0) return;\n        long before',
             'File dir = snapDir();\n        if (dir == null || host == 0) return;\n        long before', guard_problems, 'delete race: private void snapSave() returns early'),
            ('main', 'row.enabled && !snapDeleting ? this::snapRestoreAsk : null', 'row.enabled ? this::snapRestoreAsk : null', guard_problems, 'delete race: the RESTORE row'),
            ('main', 'snapFailed(true, R.string.snap_no_space,', 'snapFailed(false, R.string.snap_no_space,', guard_problems, 'failure dialogs: snap_no_space'),
            ('main', '{ snapNotice(R.string.snap_not_saved_logcap); return; }', '{ snapToast(R.string.snap_not_saved_logcap); return; }', guard_problems, 'failure dialogs: snap_not_saved_logcap'),
            ('main', '        if (this instanceof SnapRelaunchActivity) snapRelaunchBack();\n        else if', '        if', guard_problems, 'relaunch back: onBackPressed'),
            ('manifest', 'android:excludeFromRecents="true" android:enableOnBackInvokedCallback="true"\n            android:configChanges="orientation|screenSize|screenLayout|smallestScreenSize|keyboardHidden|density|uiMode" />\n        <service',
             'android:excludeFromRecents="true"\n            android:configChanges="orientation|screenSize|screenLayout|smallestScreenSize|keyboardHidden|density|uiMode" />\n        <service', guard_problems, 'relaunch back: the manifest opts'),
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
        # 回到这一刻（Task 7）：各改坏一次
        src0 = self.sources()
        mode = '            try { android.system.Os.setenv("S2A_SNAP_MODE", SnapEntry.modeEnv(SnapEntry.enabled(getFilesDir())), true); }\n'
        fresh = '        if (gameMode && state == null && getIntent().hasExtra(SnapEntry.EXTRA)) {\n'
        start = '        try { startActivity(i); }\n'
        stop = '        stopGame("snapshot restore", true);\n'
        for edits, want in [
            ([(mode, ''), (fresh, fresh + mode)], 'mode env every load'),   # S2A_SNAP_MODE 挪进 state == null
            ([(start, '        try { }\n'), (stop, stop + '        startActivity(i);\n')], 'request before stop'),   # startActivity 挪到 stopGame 之后
            ([('if (tries >= 40) {', 'if (false) {')], 'wait old process'),   # 去掉 40 次上限
            ([(' | android.content.Intent.FLAG_ACTIVITY_CLEAR_TASK', '')], 'fresh task'),   # 去掉 CLEAR_TASK
            ([('        if (gameMode && !snapRestoring) readSnapResult();', '')], 'result every start'),   # 删掉 readSnapResult() 调用
            ([('setClass(this, SnapRelaunchActivity.class)', 'setClass(this, MainActivity.class)')], 'request before stop'),   # 游戏进程起不透明的 MainActivity
            ([('android:name=".SnapRelaunchActivity" android:exported="false"', 'android:name=".SnapRelaunchActivity" android:exported="true"')], 'relaunch page'),   # 转发页导出
            ([('<item name="android:windowIsTranslucent">true</item>', '<item name="android:windowIsTranslucent">false</item>')], 'relaunch page'),   # 转发页不透明
            ([('                    getIntent().removeExtra(SnapEntry.EXTRA);\n', '                    snapRelaunch(titleId, 0);\n                    return;\n')], 'relaunch page'),   # 导出的 MainActivity 认随机串
            ([('snapRestoreDialog(changed != 0, !SnapEntry.enabled(getFilesDir()));\n            });', 'snapRestoreDialog(changed != 0, SnapEntry.restoreWhileOff(NativeBridge.snapMenuState(path)));\n            });')], 'restore row'),   # 开关句改回看本进程开关位
            ([('                .setMessage(R.string.snap_relaunch_timeout)', '                .setMessage(R.string.snap_relaunching)'),
              ('            timeout.show();\n', '            timeout.show();\n            snapToast(R.string.snap_relaunch_timeout);\n')], 'relaunch page'),   # 超时改回 Toast
        ]:
            with self.subTest(mutant='main: ' + want):
                src = dict(src0)
                for old, new in edits:
                    key = 'manifest' if 'android:exported' in old else 'styles' if 'windowIsTranslucent' in old else 'main'
                    self.assertEqual(src[key].count(old), 1, old)
                    src[key] = src[key].replace(old, new)
                bad = restore_problems(src)
                hit = [x for x in bad if x.startswith(want)]
                self.assertTrue(hit, 'not red at %r; got %s' % (want, bad))
                print('  %s → %s' % (want, hit[0]), flush=True)

if __name__ == '__main__':
    unittest.main()
