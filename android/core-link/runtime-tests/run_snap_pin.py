#!/usr/bin/env python3
"""即时存档地址固定：memory.c 里只占地址的两个原语（reserve_at / reserve_ladder）。只链 memory.c，Linux 直接跑。"""
import argparse, json, pathlib, re, subprocess
p = argparse.ArgumentParser(); p.add_argument('--out', type=pathlib.Path, required=True); p.add_argument('--cc', default='cc'); a = p.parse_args()
root = pathlib.Path(__file__).resolve().parents[3]; out = a.out.resolve(); out.mkdir(parents=True, exist_ok=True)
test = pathlib.Path(__file__).with_name('snap_pin_test.c'); memory = root / 'android/native/memory.c'
flags = [a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror', '-pthread']
for d in ['runtime/include', 'runtime/src', 'android/native', 'android/native/runtime']: flags += ['-I', str(root / d)]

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
moved = vawin.count('#include "cmd_arena_cut.inc"') == 1 and 'void *s2a_cmd_arena_map(' not in vawin and '#define CMD_ARENA' not in vawin
results.append(dict(case='arena-moved', passed=moved, returncode=0, stdout='', stderr=''))
print('arena-moved', 'PASS' if moved else 'FAIL')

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
(out / 'results.json').write_text(json.dumps(results, ensure_ascii=False, indent=2) + '\n')
# 变异体只有「正常失败」才算被拒：退出码 1 且 stderr 有 CHECK 打的 FAIL；崩溃 / 超时 / 其他退出码都是红。
if r.returncode != 1 or 'FAIL' not in r.stderr: raise SystemExit(f'FAIL: MAP_FIXED 变异体没有按预期失败（退出码 {r.returncode}，stderr: {r.stderr!r}）')
print(f'负对照·预期：negative control: PASS (MAP_FIXED mutant rejected, exit {r.returncode})')
if not all(x['passed'] for x in results): raise SystemExit(1)
