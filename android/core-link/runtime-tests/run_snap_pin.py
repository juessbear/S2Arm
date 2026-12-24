#!/usr/bin/env python3
"""即时存档地址固定：memory.c 里只占地址的两个原语（reserve_at / reserve_ladder）、命令记录区切块，安卓窗口构造期按开关 / 快照清单定落点（vawin_android.inc），以及模块映射落进模块区（module.c）。Linux 直接跑。"""
import argparse, json, os, pathlib, re, subprocess
p = argparse.ArgumentParser(); p.add_argument('--out', type=pathlib.Path, required=True); p.add_argument('--cc', default='cc'); a = p.parse_args()
root = pathlib.Path(__file__).resolve().parents[3]; out = a.out.resolve(); out.mkdir(parents=True, exist_ok=True)
test = pathlib.Path(__file__).with_name('snap_pin_test.c'); memory = root / 'android/native/memory.c'
flags = [a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror', '-pthread']
for d in ['.', 'runtime/include', 'runtime/src', 'android/native', 'android/native/runtime']: flags += ['-I', str(root / d)]

def build(name, mem=memory, extra=()):
    exe = out / name
    subprocess.run(flags + list(extra) + [str(test), str(mem), '-o', str(exe)], check=True)
    return exe

def run(exe, case):
    return subprocess.run([str(exe), case], capture_output=True, text=True, timeout=30)

results = []
def record(label, r, passed):
    results.append(dict(case=label, passed=passed, returncode=r.returncode, stdout=r.stdout, stderr=r.stderr))
    print(label, 'PASS' if passed else 'FAIL')
    if not passed: print(r.stderr, end='')

exe = build('snap-pin')
for case in ['at-free', 'at-busy', 'at-bad', 'ladder-first', 'ladder-skip', 'ladder-none',
             'cut-seq', 'cut-full', 'cut-off', 'vp-seq', 'has-bounds', 'unmap-reserved', 'set-raises']:
    r = run(exe, case); record(case, r, r.returncode == 0)

# 同一个二进制起两次 ladder-first，基址必须一样（跨进程确定）。
bases = []
for _ in range(2):
    r = run(exe, 'ladder-first'); m = re.search(r'base=(0x[0-9a-f]+)', r.stdout)
    bases.append(m.group(1) if m else None)
record('ladder-twice', r, r.returncode == 0 and bases[0] is not None and bases[0] == bases[1])

# 老内核（<4.17）把 NOREPLACE 当提示：编一份标志取 0 的，at-busy / at-free 仍必须过（靠返回地址比对并放掉）。
hint = build('snap-pin-hint', extra=['-DS2A_TEST_NO_NOREPLACE'])
for case in ['at-busy', 'at-free']:
    r = run(hint, case); record(f'at-hint-kernel/{case}', r, r.returncode == 0)

# arena-moved：命令记录区切块只在 cmd_arena_cut.inc（苹果 vawin.c include 它，安卓 vawin_android.inc 下一步也 include）。
vawin = (root / 'runtime/src/vawin.c').read_text()
moved_defs = ['void *s2a_cmd_arena_map', 'void *s2a_vp_arena_map', 'int s2a_vp_arena_has', 'uint64_t s2a_snap_arena_len',
              'void s2a_snap_arena_get', 'void s2a_snap_arena_set', 'int s2a_cmd_arena_has', 'void s2a_cmd_arena_unmap']
left = [d for d in moved_defs if re.search(r'^' + re.escape(d) + r'\s*\(', vawin, re.M)]
if left: raise SystemExit(f'arena-moved：vawin.c 里还留着已搬走的函数定义 {left}')
if vawin.count('#include "cmd_arena_cut.inc"') != 1: raise SystemExit('arena-moved：vawin.c 应恰好 include 一次 cmd_arena_cut.inc')
if re.search(r'^\s*#\s*define\s+CMD_ARENA\b', vawin, re.M): raise SystemExit('arena-moved：vawin.c 里还有 #define CMD_ARENA')
results.append(dict(case='arena-moved', passed=True, returncode=0, stdout='', stderr=''))
print('arena-moved PASS')

# 安卓窗口构造期（vawin_android.inc）：每个用例起新进程，环境变量决定开关 / 恢复 / 清单 / 占位页。
win_test = pathlib.Path(__file__).with_name('snap_pin_win_test.c'); man_stub = pathlib.Path(__file__).with_name('snap_pin_man_stub.c')
def build_win(name, extra=()):
    exe = out / name
    subprocess.run(flags + ['-DS2A_UNIT_TEST'] + list(extra) + [str(win_test), str(man_stub), str(memory), str(root / 'runtime/src/snapsw.c'), '-o', str(exe)], check=True)
    return exe
def run_env(exe, case, env):
    e = {k: v for k, v in os.environ.items() if not k.startswith('S2A_')}; e.update(env)
    return subprocess.run([str(exe), case], capture_output=True, text=True, timeout=30, env=e)
WIN = 75 << 30; GIB = 1 << 30   # 窗口最大值（runtime/include/s2a_window.h S2A_WIN_SIZE）
restore = {'S2A_SNAP_RESTORE': 'x', 'S2A_TEST_MAN_WIN': '0x2000000000+0x1000000000', 'S2A_TEST_MAN_CA': f'{0x2000000000 + WIN}\t{2 * GIB}'}
win = build_win('snap-pin-win')
def win_case(label, case, env, need=None):
    r = run_env(win, case, env); needs = [need] if isinstance(need, str) else need or []
    ok = r.returncode == 0 and all(n in r.stderr for n in needs) and (need is not None or '即时存档' not in r.stderr)
    record(label, r, ok)
    return r
win_case('off', 'off', {})
for v in ['true', 'on', '01', '0']: win_case(f'prop-not-1/{v}', 'off', {'S2A_TEST_SNAP_PROP': v})
win_case('pin', 'pin', {'S2A_TEST_SNAP_PROP': '1'}, ['确定基址第 1 档', '依据 系统属性 debug.s2a.snap=1'])
win_case('mode-pin', 'pin', {'S2A_SNAP_MODE': '1'}, ['确定基址第 1 档', '依据 玩家设置 S2A_SNAP_MODE=1'])
win_case('mode-prop0', 'off', {'S2A_SNAP_MODE': '1', 'S2A_TEST_SNAP_PROP': '0'})
# 构造期的开关来源行 / 确定基址行在安卓会话日志开了以后补打（026f024f8 U2 主机日志里一行都没有）
win_case('report', 'report', {'S2A_SNAP_MODE': '1'}, ['补打：', '依据 玩家设置 S2A_SNAP_MODE=1'])
win_case('report-off', 'report-off', {})
win_case('pin-busy', 'pin-busy', {'S2A_TEST_SNAP_PROP': '1', 'S2A_TEST_BUSY': '0x1000000000'}, '第 2 档')
win_case('trim-keeps-arena', 'trim-keeps-arena', {'S2A_TEST_SNAP_PROP': '1'}, '确定基址第 1 档')
win_case('restore', 'restore', restore, ['窗口按快照原址占', '模块区按快照占在'])
win_case('restore-busy', 'restore-busy', {**restore, 'S2A_TEST_BUSY': '0x2400000000'}, '窗口占不到快照时的地址')
win_case('restore-ca-busy', 'restore-ca-busy', {**restore, 'S2A_TEST_BUSY': f'{0x2000000000 + WIN + (1 << 20):#x}'}, '命令记录区占不到快照时的地址')
win_case('restore-noman', 'restore-noman', {'S2A_SNAP_RESTORE': 'x'}, '快照清单里读不出窗口')
# 模块区（快照块里虚拟池区之后 4 GiB）：恢复局按清单「命令记录区」at + len 占；被占时打红、不盖占位页
win_case('restore-mod-busy', 'restore-mod-busy', {**restore, 'S2A_TEST_BUSY': f'{0x2000000000 + WIN + 2 * GIB + (1 << 20):#x}'}, '【红】即时存档恢复：模块区')
win_case('mod-arena-full', 'mod-arena-full', {'S2A_TEST_SNAP_PROP': '1'}, '切满')
win_case('mod-arena-huge', 'mod-arena-huge', {'S2A_TEST_SNAP_PROP': '1'}, '切满')   # len 超过模块区：不回绕，同切满
# mod-arena-none：占位页放在 150 / 300 / 400 GiB，档位 64 GiB × i（i = 1..5）起的 144 GiB 块都压到占位页，39 位里也没有放得下的空当；
#   75 GiB 窗口仍能放进 [64, 150) GiB（plat_vm_reserve 第 1 档）
win_case('mod-arena-none', 'mod-arena-none', {'S2A_TEST_SNAP_PROP': '1', 'S2A_TEST_BUSY': '0x2580000000,0x4b00000000,0x6400000000'}, '【红】即时存档地址')
# pin-twice：起两次 pin，窗口基址、区基址、模块区基址都必须一样（跨进程确定）。
lays = []
for _ in range(2):
    r = run_env(win, 'pin', {'S2A_TEST_SNAP_PROP': '1'}); m = re.search(r'win=(0x[0-9a-f]+) ca=(0x[0-9a-f]+) mod=(0x[0-9a-f]+)', r.stdout)
    lays.append(m.groups() if m and r.returncode == 0 else None)
record('pin-twice', r, lays[0] is not None and lays[0] == lays[1])
# ohos-syntax：鸿蒙也编 vawin_android.inc（runtime/src/vawin.c），没有系统属性接口；不加 S2A_UNIT_TEST 必须编过。
ohos = out / 'ohos_vawin.c'
ohos.write_text(f'#include "{root / "android/native/runtime/platform/vawin_android.inc"}"\n')
r = subprocess.run(flags + ['-D__OHOS__', '-fsyntax-only', str(ohos)], capture_output=True, text=True)
record('ohos-syntax', r, r.returncode == 0)

# 模块映射落进模块区（android/native/module.c；模块区替身在 module_test.c）：每项单独起进程跑。
module_c = root / 'android/native/module.c'; module_test = root / 'android/tests/module_test.c'
def build_mod(name, src=module_c):
    exe = out / name
    subprocess.run(flags + [str(module_test), str(src), '-o', str(exe)], check=True)
    return exe
mod_exe = build_mod('module-test')
for case in ['arena-map', 'arena-unmap', 'arena-none']:
    r = run(mod_exe, case); record(f'module/{case}', r, r.returncode == 0)

# 负对照：生产 mmap 标志里 NOREPLACE 换成 MAP_FIXED（会覆盖已有映射），at-busy 必须失败。
old = 'MAP_NORESERVE | MAP_FIXED_NOREPLACE'
source = memory.read_text()
if source.count(old) != 1: raise SystemExit(f'FAIL: memory.c 里 {old!r} 出现 {source.count(old)} 次，负对照无法构造')
mutant = out / 'memory-fixed-overwrite.c'
mutant.write_text(source.replace(old, 'MAP_NORESERVE | MAP_FIXED'))
print('【负对照开始】', flush=True)   # 变异按设计红的输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
try:
    bad = build('snap-pin-mutant', mem=mutant)
    r = run(bad, 'at-busy')
finally:
    print('【负对照结束】', flush=True)
# 负对照 2：vawin_android.inc 里的原址占 s2a_android_reserve_at( 换成 MAP_FIXED 覆盖（测试文件里的 mutant_fixed_at），restore-busy 必须失败（占位页被盖掉）。
inc = (root / 'android/native/runtime/platform/vawin_android.inc').read_text()
if inc.count('s2a_android_reserve_at(') != 3: raise SystemExit(f"FAIL: vawin_android.inc 里 s2a_android_reserve_at( 出现 {inc.count('s2a_android_reserve_at(')} 次（应为窗口、命令记录区、模块区各 1 次），负对照无法构造")
minc = out / 'vawin_android_fixed_overwrite.inc'
minc.write_text(inc.replace('s2a_android_reserve_at(', 'mutant_fixed_at('))
print('【负对照开始】', flush=True)
try:
    bad_win = build_win('snap-pin-win-mutant', extra=['-DS2A_TEST_MUTANT', f'-DS2A_TEST_VAWIN_INC="{minc}"'])
    r2 = run_env(bad_win, 'restore-busy', {**restore, 'S2A_TEST_BUSY': '0x2400000000'})
finally:
    print('【负对照结束】', flush=True)
# 负对照 3：module.c 去掉向模块区要落点的调用（退回 mmap(NULL)），arena-map 必须失败。
take = 's2a_mod_arena_take ? s2a_mod_arena_take(pre + lb + span) : NULL'
msrc = module_c.read_text()
if msrc.count(take) != 1: raise SystemExit(f'FAIL: module.c 里 {take!r} 出现 {msrc.count(take)} 次，负对照无法构造')
mmut = out / 'module-no-arena.c'
mmut.write_text(msrc.replace(take, 'NULL'))
print('【负对照开始】', flush=True)
try:
    bad_mod = build_mod('module-test-mutant', mmut)
    r3 = run(bad_mod, 'arena-map')
finally:
    print('【负对照结束】', flush=True)
(out / 'results.json').write_text(json.dumps(results, ensure_ascii=False, indent=2) + '\n')
# 变异体只有「正常失败」才算被拒：退出码 1 且 stderr 有 CHECK 打的 FAIL；崩溃 / 超时 / 其他退出码都是红。
if r.returncode != 1 or 'FAIL' not in r.stderr: raise SystemExit(f'FAIL: MAP_FIXED 变异体没有按预期失败（退出码 {r.returncode}，stderr: {r.stderr!r}）')
print(f'负对照·预期：negative control: PASS (MAP_FIXED mutant rejected, exit {r.returncode})')
if r2.returncode != 1 or 'FAIL' not in r2.stderr: raise SystemExit(f'FAIL: 窗口原址占 MAP_FIXED 变异体没有按预期失败（退出码 {r2.returncode}，stderr: {r2.stderr!r}）')
print(f'负对照·预期：negative control: PASS (vawin MAP_FIXED mutant rejected, exit {r2.returncode})')
if r3.returncode != 1 or 'arena-map' not in r3.stderr: raise SystemExit(f'FAIL: module.c 去掉模块区落点的变异体 arena-map 没有按预期失败（退出码 {r3.returncode}，stderr: {r3.stderr!r}）')
print(f'负对照·预期：negative control: PASS (module.c no-arena mutant rejected by arena-map, exit {r3.returncode})')
if not all(x['passed'] for x in results): raise SystemExit(1)
