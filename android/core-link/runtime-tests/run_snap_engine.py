#!/usr/bin/env python3
"""即时存档开关（runtime/src/snapsw.c）：安卓按 debug.s2a.snap 决定能存（只认 1，缺省关），鸿蒙恒关。宿主单测读 S2A_TEST_SNAP_PROP。另查 thread.c 快照段在安卓 / 鸿蒙编出定义、snapsw.c 不再给句柄空实现（nm）。Linux 直接跑。"""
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

# 线程段两端都编（thread.c 冻结 / 内核账 / 句柄日志；snapsw.c 不再给句柄空实现）：编成目标文件，nm 查符号。
#   -Wno-misleading-indentation / -Wno-format-truncation：源码按 clang 写，thread.c 一行多句、snapfmt.h sl_printf 自己判截断的 snprintf 在宿主 gcc 上报这两条（同 writers-gate / shmem-source 的 runner），与本段无关
HLOG = ['s2a_snap_need_handle', 's2a_snap_adopt_session_handle', 's2a_snap_replay_begin', 's2a_snap_replay_end',
        's2a_snap_seq_live', 's2a_snap_hlog_forget', 's2a_snap_handle_use', 's2a_snap_handle_unuse']
THREAD_SYMS = ['s2a_snap_freeze', 's2a_snap_thaw', 's2a_snap_unfreeze', 's2a_snap_threads_start', 's2a_snap_cs_moved',
               's2a_snap_kernel_save', 's2a_snap_kernel_load', 's2a_snap_kernel_post', 's2a_snap_kernel_fresh',
               's2a_snap_hlog_load', 's2a_snap_hlog_continue', 's2a_snap_skip_cs', 's2a_snap_replay_prelude', 's2a_snap_defer_finish'] + HLOG
inc = []
for d in ['.', 'runtime/include', 'runtime/src', 'android/native', 'android/native/runtime']: inc += ['-I', str(root / d)]
def nm_defs(label, src, extra):
    obj = out / f'{label}.o'
    r = subprocess.run([a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror', '-pthread', '-Wno-misleading-indentation', '-Wno-format-truncation']
                       + inc + list(extra) + ['-c', str(src), '-o', str(obj)], capture_output=True, text=True)
    if r.returncode: return r, None
    n = subprocess.run(['nm', str(obj)], capture_output=True, text=True, check=True)
    return r, {f[2]: f[1] for f in (l.split() for l in n.stdout.splitlines()) if len(f) == 3}
for label, extra in [('thread-android', ['-D__ANDROID__']), ('thread-ohos', ['-D__OHOS__', '-I', str(root / 'ohos/native/compat_android')])]:
    r, syms = nm_defs(label, root / 'runtime/src/thread.c', extra)
    miss = [s for s in THREAD_SYMS if not syms or syms.get(s) != 'T']
    if miss: r.stderr += f'缺定义（nm 不是 T）：{miss}\n'
    record(label, r, not miss)
# 内存账与键页段两端都编（svc_mem.c / loader.c）：安卓共享内存重接走 plat_vm_alias、键页权限读 /proc；不再引用 mach 的 vm_remap / vm_protect / vm_region_64
SVCMEM_SYMS = ['s2a_snap_svcmem_save', 's2a_snap_svcmem_load', 's2a_snap_svcmem_perms', 's2a_snap_svcmem_shared',
               's2a_snap_shared_ranges', 's2a_snap_heap', 's2a_snap_scratch_map', 's2a_snap_scratch_unmap']
LOADER_SYMS = ['s2a_snap_keypages_reapply', 's2a_snap_ro_resolve', 's2a_snap_nro_save', 's2a_snap_nro_preload']
def undef(obj): return {l.split()[-1] for l in subprocess.run(['nm', '-u', str(obj)], capture_output=True, text=True, check=True).stdout.splitlines() if l.split()}
for src, syms_want, banned in [('svc_mem.c', SVCMEM_SYMS, ['vm_remap', 'vm_protect']), ('loader.c', LOADER_SYMS, ['vm_region_64'])]:
    for tag, extra in [('android', ['-D__ANDROID__']), ('ohos', ['-D__OHOS__', '-I', str(root / 'ohos/native/compat_android')])]:
        label = f'{src.split(".")[0].replace("_", "")}-{tag}'
        r, syms = nm_defs(label, root / 'runtime/src' / src, extra)
        miss = [s for s in syms_want if not syms or syms.get(s) != 'T']
        if miss: r.stderr += f'缺定义（nm 不是 T）：{miss}\n'
        bad = [] if syms is None else sorted(undef(out / f'{label}.o') & set(banned))
        if bad: r.stderr += f'仍引用苹果专有符号：{bad}\n'
        record(label, r, not miss and not bad)
r, syms = nm_defs('snapsw-no-stub', snapsw, ['-D__ANDROID__', '-DS2A_UNIT_TEST'])
dup = [s for s in HLOG if syms is None or s in syms]
if dup: r.stderr += f'snapsw.c 仍有（或编不过）：{dup}\n'
record('snapsw-no-stub', r, not dup)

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
