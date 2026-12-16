#!/usr/bin/env python3
"""即时存档开关（runtime/src/snapsw.c）：安卓按 debug.s2a.snap 决定能存（只认 1，缺省关），鸿蒙恒关。宿主单测读 S2A_TEST_SNAP_PROP。Linux 直接跑。"""
import argparse, json, os, pathlib, subprocess
p = argparse.ArgumentParser(); p.add_argument('--out', type=pathlib.Path, required=True); p.add_argument('--cc', default='cc'); a = p.parse_args()
root = pathlib.Path(__file__).resolve().parents[3]; out = a.out.resolve(); out.mkdir(parents=True, exist_ok=True)
test = pathlib.Path(__file__).with_name('snap_engine_test.c'); snapsw = root / 'runtime/src/snapsw.c'
flags = [a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror', '-DS2A_UNIT_TEST']

def build(name, src=snapsw, extra=()):
    exe = out / name
    subprocess.run(flags + list(extra) + [str(test), str(src), '-o', str(exe)], check=True)
    return exe

def run(exe, case, env):
    e = {k: v for k, v in os.environ.items() if not k.startswith('S2A_')}; e.update(env)
    return subprocess.run([str(exe), case], capture_output=True, text=True, timeout=30, env=e)

results = []
def record(label, r, passed):
    results.append(dict(case=label, passed=passed, returncode=r.returncode, stdout=r.stdout, stderr=r.stderr))
    print(label, 'PASS' if passed else 'FAIL')
    if not passed: print(r.stderr, end='')

droid = build('snap-engine', extra=['-D__ANDROID__'])
r = run(droid, 'off-unset', {}); record('off-unset', r, r.returncode == 0)
for v in ['0', 'true', 'on', '01', '']:
    r = run(droid, 'off-values', {'S2A_TEST_SNAP_PROP': v}); record(f'off-values/{v!r}', r, r.returncode == 0)
r = run(droid, 'on', {'S2A_TEST_SNAP_PROP': '1'}); record('on', r, r.returncode == 0)
r = run(droid, 'restore-only', {'S2A_SNAP_RESTORE': '/x'}); record('restore-only', r, r.returncode == 0)
# 鸿蒙：同样带单测宏，不带 __ANDROID__，设了 1 也不开。
ohos = build('snap-engine-ohos', extra=['-D__OHOS__'])
r = run(ohos, 'ohos-off', {'S2A_TEST_SNAP_PROP': '1'}); record('ohos-off', r, r.returncode == 0)

# 负对照：判值换成「非空即开」，off-values 必须在这份上失败。
old = 'v[0] == \'1\' && !v[1]'
src = snapsw.read_text()
if src.count(old) != 2: raise SystemExit(f'FAIL: snapsw.c 里 {old!r} 出现 {src.count(old)} 次（应为单测读环境变量、读系统属性各 1 次），负对照无法构造')
mutant = out / 'snapsw-any-nonempty.c'
mutant.write_text(src.replace(old, 'v[0]'))
print('【负对照开始】', flush=True)   # 变异按设计红的输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
try:
    bad = build('snap-engine-mutant', src=mutant, extra=['-D__ANDROID__'])
    rs = [run(bad, 'off-values', {'S2A_TEST_SNAP_PROP': v}) for v in ['0', 'true', 'on', '01']]
finally:
    print('【负对照结束】', flush=True)
(out / 'results.json').write_text(json.dumps(results, ensure_ascii=False, indent=2) + '\n')
# 变异体只有「正常失败」才算被拒：退出码 1 且 stderr 有 CHECK 打的 FAIL。
if not any(x.returncode == 1 and 'FAIL' in x.stderr for x in rs): raise SystemExit(f'FAIL: 「非空即开」变异体没有被 off-values 拒掉（{[x.returncode for x in rs]}）')
print('负对照·预期：negative control: PASS (any-nonempty mutant rejected by off-values)')
if not all(x['passed'] for x in results): raise SystemExit(1)
