#!/usr/bin/env python3
"""即时存档开关（runtime/src/snapsw.c）：安卓按 debug.s2a.snap（1 强制开、0 强制关）、其余看玩家设置 S2A_SNAP_MODE 决定能存（只认恰好 1，缺省关），鸿蒙恒关。宿主单测读 S2A_TEST_SNAP_PROP。另查 thread.c 快照段在安卓 / 鸿蒙编出定义、snapsw.c 不再给句柄空实现（nm）。Linux 直接跑。"""
import argparse, json, os, pathlib, subprocess
p = argparse.ArgumentParser(); p.add_argument('--out', type=pathlib.Path, required=True); p.add_argument('--cc', default='cc'); p.add_argument('--lz4-dir', type=pathlib.Path); a = p.parse_args()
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
# 玩家设置 S2A_SNAP_MODE（Java 在装载原生库前写）：属性 1 / 0 强制开 / 关，其余看设置，只认恰好 "1"
r = run(droid, 'on', {'S2A_SNAP_MODE': '1'}); record('on/mode', r, r.returncode == 0)
for v in ['0', '', 'true']: r = run(droid, 'off-values', {'S2A_SNAP_MODE': v}); record(f'off-values/mode{v!r}', r, r.returncode == 0)
r = run(droid, 'off-values', {'S2A_TEST_SNAP_PROP': '0', 'S2A_SNAP_MODE': '1'}); record('prop0-beats-mode', r, r.returncode == 0)
r = run(droid, 'on', {'S2A_TEST_SNAP_PROP': '1', 'S2A_SNAP_MODE': '0'}); record('prop1-beats-mode', r, r.returncode == 0)
r = run(droid, 'restore-only', {'S2A_SNAP_RESTORE': '/x'}); record('restore-only', r, r.returncode == 0)
# 鸿蒙：同样带单测宏，不带 __ANDROID__，设了 1 也不开。
ohos = build('snap-engine-ohos', extra=['-D__OHOS__'])
r = run(ohos, 'ohos-off', {'S2A_TEST_SNAP_PROP': '1'}); record('ohos-off', r, r.returncode == 0)
r = run(ohos, 'ohos-off', {'S2A_SNAP_MODE': '1'}); record('ohos-off/mode', r, r.returncode == 0)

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


# ---- 编进安卓构建：链接闭包 / 鸿蒙编过 / 调试定时存档开关关不起线程 / 图形层占位 ----
def find_lz4():
    cands = [pathlib.Path(os.environ['S2A_REWRITER_DEPS'])] if os.environ.get('S2A_REWRITER_DEPS') else []
    cands += [root / 'build/rewriter-deps', pathlib.Path(os.environ.get('S2A_RUN_ROOT', str(pathlib.Path.home() / '.s2arm/run'))) / 's2arm/deps/rewriter-deps']
    for c in cands:
        if (c / 'lz4-4.4.5/lz4libs/lz4.c').is_file(): return c / 'lz4-4.4.5/lz4libs'
    raise SystemExit('缺 LZ4 4.4.5 源码：先跑 python3 runtime/rewriter/prepare_deps.py build/rewriter-deps（或 --lz4-dir）')
lz4 = a.lz4_dir.resolve() if a.lz4_dir else find_lz4()
# 游戏目标的运行时源（Runtime.cmake）：本批在宿主上逐个编成目标文件。不带 -Werror：gcc 不认 snapdel.c 的 weak_import（NDK clang 认，crash.c / loader.c 同写法）
BATCH = [('runtime/src/' + n + '.c') for n in ['snapshot', 'snapdel', 'snaprelaunch', 'thread', 'svc_mem', 'loader', 'snapsw', 'vawin',
                                                       # 下面五个是 snapshot.o / snapdel.o 强引用的 s2a_* 的定义处（cpatch / fps / widen：s2a_*_snap_*；os：s2a_guest_clock_set；session：s2a_host_restart / s2a_host_session_state），都在 Runtime.cmake 的 core 列表里、宿主编得过，所以并进批里，不留白名单
                                                       'cpatch', 'fps', 'os', 'session', 'widen']] + ['android/native/runtime/snap_far_none.c', 'runtime/src/s2a_sha256.c']   # s2a_sha256.c：LinkSources.cmake 的 nvk 清单（游戏目标经 s2a_android_direct_core 带进来）
OTHER = ['android/native/memory.c']   # 照 prebuilt_host.sh：vawin_android.inc 要 memory.c（s2a_android_reserve_at / _ladder）；它在独立目标 s2arm_android_memory，不在 Runtime.cmake 的核心源里
LZ4C = lz4 / 'lz4.c'
def compile_batch(tag, plat_flags):
    """回 (失败的 (源, stderr) 列表, 目标文件列表)"""
    fails, objs = [], []
    for rel in BATCH + OTHER + [LZ4C]:
        src = rel if isinstance(rel, pathlib.Path) else root / rel
        obj = out / f'{tag}-{src.stem}.o'
        # snapsw.c：安卓段要 bionic 的 sys/system_properties.h，宿主没有，走单测宏（读环境变量，符号集合不变）
        ex = ['-DS2A_UNIT_TEST'] if src.name == 'snapsw.c' and '-D__ANDROID__' in plat_flags else []
        r = subprocess.run([a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-pthread', '-Wno-attributes', '-Wno-format-truncation', '-Wno-misleading-indentation']
                           + plat_flags + ex + inc + ['-I', str(lz4)] + ['-c', str(src), '-o', str(obj)], capture_output=True, text=True)
        if r.returncode: fails.append((src.name, r.stderr))
        else: objs.append(obj)
    return fails, objs
def nm_rows(obj): return [l.split() for l in subprocess.run(['nm', str(obj)], capture_output=True, text=True, check=True).stdout.splitlines() if l.split()]
def fake(ok, err=''): return subprocess.CompletedProcess([], 0 if ok else 1, '', err)
clean_env = {k: v for k, v in os.environ.items() if not k.startswith('S2A_')}

# Runtime.cmake 的清单与这批一致（没有 cmake 的机器上按文本核；有 cmake 的机器 test_game_core_closure.py 会真列清单）
cm = (root / 'android/core-link/Runtime.cmake').read_text(encoding='utf-8')
gs = cm.split('function(s2a_android_game_sources', 1)[1].split('endfunction', 1)[0]   # 游戏源清单函数体（鸿蒙经同一个函数）
core_words = gs.split('set(core', 1)[1].split(')', 1)[0].split() if 'set(core' in gs else []
miss = [f'core 列表缺 {n}' for n in ['thread', 'svc_mem', 'loader', 'snapsw', 'vawin', 'snapshot', 'snapdel', 'snaprelaunch', 'cpatch', 'fps', 'os', 'session', 'widen'] if n not in core_words]
if 'runtime/src/s2a_sha256.c' not in (root / 'android/core-link/LinkSources.cmake').read_text(encoding='utf-8'): miss.append('LinkSources.cmake 没有 s2a_sha256.c')
miss += [f'源表缺 {x}' for x in ['android/native/runtime/snap_far_none.c', 'lz4-4.4.5/lz4libs/lz4.c'] if x not in gs]
props = cm.split('function(s2a_android_snap_options', 1)[1].split('endfunction', 1)[0] if 'function(s2a_android_snap_options' in cm else ''
if not ('set_source_files_properties' in props and 'INCLUDE_DIRECTORIES' in props and 'snapshot.c' in props and 'lz4.c' in props): miss.append('s2a_android_snap_options 没给 snapshot.c / lz4.c 配 lz4libs 的 INCLUDE_DIRECTORIES')
if 's2a_android_snap_options(' not in cm.split('function(s2a_android_link_rewriter', 1)[-1]: miss.append('s2a_android_link_rewriter 没调 s2a_android_snap_options')
record('runtime-cmake', fake(not miss, f'Runtime.cmake 缺：{miss}\n'), not miss)

droid_fails, droid_objs = compile_batch('lc-android', ['-D__ANDROID__'])
bad = ''.join(f'{n} 编不过：\n{e}' for n, e in droid_fails)
def closure_check(objs):
    """回 (snapshot.o / snapdel.o 强引用而这批里没有定义的名字, 同名强定义)：全由 nm 算出来"""
    rows = [(o, nm_rows(o)) for o in objs]   # 列表不是字典：同一个目标文件放两份要算两份
    defs = {r[2] for _, rs in rows for r in rs if len(r) == 3 and r[1] in 'TDB'}
    gate = lambda n: n.startswith('s2a_')   # 全部 s2a_ 强引用（含 s2a_snap_* / s2a_far_* / s2a_guest_fd）：只卡前缀小名单时，s2a_host_mem_avail / s2a_npdm_program_id（苹果专属、安卓没有）漏过去了
    unresolved = sorted({r[1] for o, rs in rows if o.stem in ('lc-android-snapshot', 'lc-android-snapdel') for r in rs if len(r) == 2 and r[0] == 'U' and gate(r[1])} - defs)
    owners = {}
    for o, rs in rows:
        for r in rs:
            if len(r) == 3 and r[1] == 'T': owners.setdefault(r[2], []).append(o.stem)
    return unresolved, {n: v for n, v in owners.items() if len(v) > 1}
if not droid_fails:
    unresolved, dups = closure_check(droid_objs)
    if unresolved: bad += f'snapshot.o / snapdel.o 的 s2a_ 强引用、这批里没有定义（要么把定义它的安卓游戏源并进 BATCH，要么在这里写带 文件:行 的白名单）：{unresolved}\n'
    if dups: bad += f'这批目标文件有同名强定义：{dups}\n'
    # runtime.c 起游戏线程前弱引用 s2a_snap_timer_arm：只链本文件的单测没有它，所以弱；游戏目标里必须有强定义，这里单查
    if not any(len(r) == 3 and r[1] == 'T' and r[2] == 's2a_snap_timer_arm' for o in droid_objs for r in nm_rows(o)): bad += '这批里没有 s2a_snap_timer_arm 的强定义（runtime.c 弱引用它）\n'
record('link-closure', fake(not bad, bad), not bad)
ohos_fails, _ = compile_batch('lc-ohos', ['-D__OHOS__', '-I', str(root / 'ohos/native/compat_android')])
record('ohos-compile', fake(not ohos_fails, ''.join(f'{n} 编不过：\n{e}' for n, e in ohos_fails)), not ohos_fails)

# timer-off：snapshot.c 真编真链（其余符号放过），--wrap=pthread_create 计数。开关关：构造期与 main 里的两次 arm 都不起线程；开关开：一个进程最多一个（构造期读到就在构造期起、main 里补设才在 main 里起）
tm = out / 'snap-timer'
r = subprocess.run([a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-D__ANDROID__', '-DS2A_UNIT_TEST', '-pthread', '-w', '-no-pie'] + inc + ['-I', str(lz4),
                    str(test.with_name('snap_timer_test.c')), str(root / 'runtime/src/snapshot.c'), str(snapsw), '-o', str(tm),
                    '-Wl,--wrap=pthread_create,--wrap=pthread_detach,--unresolved-symbols=ignore-all'], capture_output=True, text=True)
arm_def = r.returncode == 0 and any(x[1:] == ['T', 's2a_snap_timer_arm'] for x in nm_rows(tm))   # ignore-all 会放过缺定义，这里单查
if r.returncode == 0 and not arm_def: r.stderr += 'snapshot.c 没有 s2a_snap_timer_arm 的强定义\n'
record('timer-build', r, r.returncode == 0 and arm_def)
if r.returncode == 0 and arm_def:
    d = {'S2A_SNAP_AT': '1', 'S2A_SNAP_DIR': '/tmp/s2a-snap-timer-test-unused'}
    for label, when, want, env in [('timer-off-early', 'early', '0', dict(d)), ('timer-off-late', 'late', '0', {}),
                                   ('timer-on-early', 'early', '1', dict(d, S2A_TEST_SNAP_PROP='1')), ('timer-on-late', 'late', '1', {'S2A_TEST_SNAP_PROP': '1'}),
                                   ('timer-on-no-dir', 'late', '0', {'S2A_TEST_SNAP_PROP': '1', 'S2A_TEST_NO_DIR': '1'}),
                                   ('timer-on-no-at', 'early', '0', {'S2A_TEST_SNAP_PROP': '1'})]:
        r = subprocess.run([str(tm), when, want], capture_output=True, text=True, timeout=30, env=clean_env | env)
        record(label, r, r.returncode == 0)

# restore-busy：s2a_snap_restore 期间 s2a_snap_restore_busy() 为 1、返回后（含早退）为 0（stop_game 靠它不在改写存档时硬杀进程）。真编真链 snapshot.c，nro 预装用测试文件里的替身
rb = out / 'snap-restore-busy'
r = subprocess.run([a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-D__ANDROID__', '-DS2A_UNIT_TEST', '-pthread', '-w', '-no-pie'] + inc + ['-I', str(lz4),
                    str(test.with_name('snap_restore_busy_test.c')), str(root / 'runtime/src/snapshot.c'), str(snapsw), '-o', str(rb), '-Wl,--unresolved-symbols=ignore-all'], capture_output=True, text=True)
busy_def = r.returncode == 0 and any(x[1:] == ['T', 's2a_snap_restore_busy'] for x in nm_rows(rb))   # ignore-all 会放过缺定义，这里单查
if r.returncode == 0 and not busy_def: r.stderr += 'snapshot.c 没有 s2a_snap_restore_busy 的强定义\n'
record('restore-busy-build', r, r.returncode == 0 and busy_def)
if r.returncode == 0 and busy_def:
    bd = out / 'restore-busy-dir'; bd.mkdir(exist_ok=True)
    r = subprocess.run([str(rb), str(bd)], capture_output=True, text=True, timeout=30, env=clean_env)
    record('restore-busy', r, r.returncode == 0 and 'PASS restore-busy' in r.stdout)

# menu-state：s2a_snap_menu_state 的位（0 记日志、1–2 关闭原因、3 给回到这一刻、4 正在存、5 有完整快照）。真编真链 snapshot.c + snapsw.c + snapdel.c；
#   目录在这里按用例造：清单一行「完整2<TAB>1」= 完整，「完整2<TAB>0」= 没存完；相对路径不收；只剩 <目录>.old 时照常修回（不在存时）
import shutil
MENU_SRC = [str(root / 'runtime/src/snapshot.c'), str(snapsw), str(root / 'runtime/src/snapdel.c')]
mcmd = [a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-D__ANDROID__', '-DS2A_UNIT_TEST', '-pthread', '-w', '-no-pie'] + inc + ['-I', str(lz4), str(test.with_name('snap_menu_state_test.c')), '@SRC'] + MENU_SRC[1:] + ['-o', '@OUT', '-Wl,--unresolved-symbols=ignore-all']
mexe = out / 'snap-menu-state'
r = subprocess.run([x.replace('@SRC', MENU_SRC[0]).replace('@OUT', str(mexe)) for x in mcmd], capture_output=True, text=True)
mdef = r.returncode == 0 and any(x[1:] == ['T', 's2a_snap_menu_state'] for x in nm_rows(mexe))   # ignore-all 会放过缺定义，这里单查
if r.returncode == 0 and not mdef: r.stderr += 'snapshot.c 没有 s2a_snap_menu_state 的强定义\n'
record('menu-state-build', r, r.returncode == 0 and mdef)
MENU_ON = {'S2A_TEST_SNAP_PROP': '1'}
MENU_CASES = [('menu-off', 'none', {}, 0), ('menu-on-empty', 'empty', MENU_ON, 1), ('menu-on-exists', 'full', MENU_ON, 1 | 8 | 32), ('menu-off-exists', 'full', {}, 32),
              ('menu-incomplete', 'part', MENU_ON, 1), ('menu-relative', 'rel', MENU_ON, 1), ('menu-recover', 'old', MENU_ON, 1 | 8 | 32)]
def menu_dir(root_dir, kind):
    """按用例造目录，回传给 s2a_snap_menu_state 的路径"""
    shutil.rmtree(root_dir, ignore_errors=True); root_dir.mkdir(parents=True)
    d = root_dir / 'snap'
    mk = {'empty': (d, None), 'full': (d, '1'), 'part': (d, '0'), 'rel': (d, '1'), 'old': (root_dir / 'snap.old', '1')}.get(kind)
    if mk:
        mk[0].mkdir(); (mk[0] / 'manifest.tsv').write_text('完整2\t%s\n' % mk[1]) if mk[1] else None
    return 'snap' if kind == 'rel' else str(d)
if r.returncode == 0 and mdef:
    for label, kind, env, want in MENU_CASES:
        md = out / f'menu-{label}'; arg = menu_dir(md, kind)
        r = subprocess.run([str(mexe), arg, str(want)], capture_output=True, text=True, timeout=30, env=clean_env | env, cwd=md)   # 相对路径用例：cwd 里正好有 snap/（完整），证明不收相对路径
        ok = r.returncode == 0
        if label == 'menu-recover': ok = ok and (md / 'snap/manifest.tsv').is_file() and not (md / 'snap.old').exists()
        record(label, r, ok)

# nogfx：图形存档入口（S2A_SNAP_NO_GFX 恰好 "1" 回 0 并打【红】；不设 / 非 "1" 转给回放核，替身 rp_snap_save / rp_snap_restore 回 7）
ng = out / 'snap-nogfx'
r = subprocess.run([a.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror'] + inc + [str(test.with_name('snap_nogfx_test.c')), str(root / 'android/native/nvn/nvn_snap_android.c'), '-o', str(ng), '-lz'], capture_output=True, text=True)
record('nogfx-build', r, r.returncode == 0)
if r.returncode == 0:
    for fn in ['save', 'restore']:
        for label, want, env in [('unset', '7', {}), ('1', '0', {'S2A_SNAP_NO_GFX': '1'}), ('true', '7', {'S2A_SNAP_NO_GFX': 'true'}), ('empty', '7', {'S2A_SNAP_NO_GFX': ''}), ('11', '7', {'S2A_SNAP_NO_GFX': '11'}), ('gl', '-1', {'T_GL': '1'})]:
            r = subprocess.run([str(ng), fn, want], capture_output=True, text=True, timeout=30, env=clean_env | env)
            record(f'nogfx-{fn}-{label}', r, r.returncode == 0 and (want == '7') != ('【红】' in r.stderr))

# png：截图写 PNG、cover-fit 缩略图、缩略图源路径不对、恢复时图形会话没开（snap_png_test.c 收进 nvn_snap_android.c 测 static 函数）。PNG 按规范在这里解开：
#   签名、块序 IHDR / IDAT / IEND、每块 CRC（zlib.crc32(类型 + 内容)）、IHDR 宽高位深类型、IDAT 解压后每行首字节 0（滤波 0）
import struct, zlib
def png_read(path):
    b = pathlib.Path(path).read_bytes()
    if b[:8] != b'\x89PNG\r\n\x1a\n': raise ValueError('签名不对')
    pos, chunks = 8, []
    while pos < len(b):
        n = int.from_bytes(b[pos:pos + 4], 'big'); typ, data = b[pos + 4:pos + 8], b[pos + 8:pos + 8 + n]
        if zlib.crc32(typ + data) != int.from_bytes(b[pos + 8 + n:pos + 12 + n], 'big'): raise ValueError(f'{typ!r} 块 CRC 不对')
        chunks.append((typ, data)); pos += 12 + n
    if [t for t, _ in chunks] != [b'IHDR', b'IDAT', b'IEND']: raise ValueError(f'块序 {[t for t, _ in chunks]}')
    w, h, depth, ctype, comp, filt, inter = struct.unpack('>IIBBBBB', chunks[0][1])
    if (depth, ctype, comp, filt, inter) != (8, 2, 0, 0, 0): raise ValueError(f'IHDR 位深 {depth} 类型 {ctype}')
    raw = zlib.decompress(chunks[1][1]); stride = w * 3 + 1
    if len(raw) != h * stride: raise ValueError(f'IDAT 解压 {len(raw)} 字节，期望 {h * stride}')
    if any(raw[y * stride] != 0 for y in range(h)): raise ValueError('行首滤波字节不是 0')
    return w, h, [raw[y * stride + 1:(y + 1) * stride] for y in range(h)]
def png_case(exe, case):   # 回 (通过, 说明)
    d = out / f'png-{case}'; d.mkdir(exist_ok=True)
    for f in d.iterdir(): f.unlink()
    src, oth, dst = d / 'a_last.png', d / 'other.png', d / 'thumb.png'
    args = {'png-write': [src], 'png-thumb': [src, dst], 'png-thumb-tall': [src, dst], 'png-thumb-wrong-src': [src, oth, dst], 'restore-no-session': []}[case]
    r = subprocess.run([str(exe), case] + [str(x) for x in args], capture_output=True, text=True, timeout=30, env=clean_env)
    if r.returncode: return False, f'退出 {r.returncode}：{r.stderr}'
    try:
        if case == 'png-write':
            w, h, rows = png_read(src); want = bytes((i * 13 + 5) & 0xFF for i in range(18))
            return (w, h) == (3, 2) and b''.join(rows) == want, f'{w}x{h} {b"".join(rows).hex()}（期望 3x2 {want.hex()}）'
        if case == 'png-thumb':   # 8×4 盖满 4×4：按高放大 1 倍 → 8×4，居中裁 4 列（源第 2–5 列）→ 左 2 列 (200,0,0)、右 2 列 (0,0,100)
            w, h, rows = png_read(dst); px = [[tuple(row[x * 3:x * 3 + 3]) for x in range(w)] for row in rows]
            ok = (w, h) == (4, 4) and all(px[y][x] == ((200, 0, 0) if x < 2 else (0, 0, 100)) for y in range(4) for x in range(4))
            return ok, f'{w}x{h} {px}'
        if case == 'png-thumb-tall':   # 4×8 盖满 4×4：按宽放大 1 倍 → 4×8，居中裁 4 行（源第 2–5 行）→ 全 (0,150,0)。按 min 缩（装下）或宽高各缩（拉伸）都会带上首尾行的红 / 蓝
            w, h, rows = png_read(dst); px = [[tuple(row[x * 3:x * 3 + 3]) for x in range(w)] for row in rows]
            return (w, h) == (4, 4) and all(p == (0, 150, 0) for r_ in px for p in r_), f'{w}x{h} {px}'
        if case == 'png-thumb-wrong-src': return '【红】' in r.stderr and not dst.exists(), r.stderr
        return '【红】' in r.stderr and '图形会话没开' in r.stderr, r.stderr
    except ValueError as e: return False, str(e)
PNG_CASES = ['png-write', 'png-thumb', 'png-thumb-tall', 'png-thumb-wrong-src', 'restore-no-session']
png_cmd = [a.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror'] + inc + ['@SRC', '-o', '@OUT', '-lz']
png_exe = out / 'snap-png'
r = subprocess.run([x.replace('@SRC', str(test.with_name('snap_png_test.c'))).replace('@OUT', str(png_exe)) for x in png_cmd], capture_output=True, text=True)
record('png-build', r, r.returncode == 0)
if r.returncode == 0:
    for case in PNG_CASES:
        ok, why = png_case(png_exe, case); record(case, subprocess.CompletedProcess([], 0 if ok else 1, '', why + '\n'), ok)

# nvn-handout：hle_nvn.c 真编真链（-D__ANDROID__，其余符号放过），查安卓 NVN 取函数地址的登记与恢复时按名字回桩。
#   宿主没有 clang：gcc 不认 snapfmt.h 的 __builtin_dump_struct（只用于布局指纹，本段不走），用宏吃掉；名字表照 gen_nvn_names.cmake 的格式从 names.txt 生成（没有 cmake 的机器也能跑）
nvn_dir = root / 'graphics/nvn/gfx/nvn'
nvn_inc = []
for d in ['android/native/nvn/compat', 'android/native/direct', 'android/native/nvn', 'android/native', 'graphics/nvn/gfx/nvn', 'graphics/nvn/gfx/nvn/include', 'graphics/nvn/gfx/nvn/host', 'graphics/nvn', 'runtime/include']:
    nvn_inc += ['-I', str(root / d)]
nvn_names = out / 'nvn_names_test.c'
nvn_names.write_text('#include "nvn_count.h"\nvoid *nvn_thunk[NVN_NFUNC];\nconst char *nvn_names[NVN_NFUNC] = {\n'
                     + ''.join(f'"{n}",\n' for n in (x.strip() for x in (nvn_dir / 'names.txt').read_text().splitlines()) if n) + '};\n')
nvn_test = test.with_name('snap_nvn_handout_test.c')
nvn_cmd = [a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-D__ANDROID__', '-D__builtin_dump_struct(a,b)=', '-pthread', '-w', '-no-pie', '-O0'] + nvn_inc + [str(nvn_test), '@SRC', str(nvn_names), '-o', '@OUT', '-Wl,--unresolved-symbols=ignore-all']
nvn_exe = out / 'snap-nvn-handout'
r = subprocess.run([x.replace('@SRC', str(nvn_dir / 'hle_nvn.c')).replace('@OUT', str(nvn_exe)) for x in nvn_cmd], capture_output=True, text=True)
record('nvn-handout-build', r, r.returncode == 0)
NVN_CASES = ['nvn-before-xwrap', 'nvn-roundtrip', 'nvn-unknown', 'nvn-mode-off']
if r.returncode == 0:
    for case in NVN_CASES:
        r = subprocess.run([str(nvn_exe), case], capture_output=True, text=True, timeout=30, env=clean_env)
        record(case, r, r.returncode == 0)

# vpool：安卓即时存档的虚拟池存取（hle_nvn.c s2a_hle_vpool_save / load / alias_replay）。编法同 nvn-handout，另链别名区间表 s2a_vp_alias.c；
#   回放核、背板、虚拟池区由 snap_vpool_test.c 给替身。值：(环境变量, stderr 里必须有的字样)
vp_cmd = [a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-D__ANDROID__', '-D__builtin_dump_struct(a,b)=', '-pthread', '-w', '-no-pie', '-O0'] + nvn_inc + \
         [str(test.with_name('snap_vpool_test.c')), '@SRC', str(root / 'android/native/nvn/s2a_vp_alias.c'), str(nvn_names), '-o', '@OUT', '-Wl,--unresolved-symbols=ignore-all']
vp_exe = out / 'snap-vpool'
r = subprocess.run([x.replace('@SRC', str(nvn_dir / 'hle_nvn.c')).replace('@OUT', str(vp_exe)) for x in vp_cmd], capture_output=True, text=True)
record('vpool-build', r, r.returncode == 0)
VP_CASES = {'vpool-roundtrip': ({}, ''), 'vpool-roundtrip-adjacent-pools': ({}, ''), 'vpool-roundtrip-unbacked': ({}, ''),
            'vpool-roundtrip-16k': ({'T_PAGE16': '1'}, ''), 'vpool-finalize-after-load': ({}, '收尾载回的虚拟池'),
            'vpool-save-phys-gone': ({}, '已不在任何池里'), 'vpool-save-outside-arena': ({'T_NO_ARENA': '1'}, '不在虚拟池区'),
            'vpool-load-pool-mismatch': ({}, '【红】'), 'vpool-load-dup': ({}, '【红】'), 'vpool-load-truncated': ({}, '【红】'), 'vpool-load-bad-ver': ({}, '版本'),
            'vpool-load-pool-unmapped': ({}, '池对象地址不可读'), 'vpool-save-pool-mismatch': ({}, '池对象对不上'), 'vpool-save-sh-outside-run': ({'T_PAGE16': '1'}, '副本页不按宿主页对齐或不在任何 run 里'),
            'live-objects': ({}, ''), **{f'hle-bad-{k}': ({}, '') for k in ('texpool', 'samppool', 'filltex', 'chunks', 'carving')}}
if r.returncode == 0:
    for case, (env, need) in VP_CASES.items():
        r = subprocess.run([str(vp_exe), case], capture_output=True, text=True, timeout=30, env=clean_env | env)
        record(case, r, r.returncode == 0 and need in r.stderr)

# codec-*：坏 gfx_codec.bin（nvn2_codec.c nvn2_snap_codec_restore 的下标），按 ASan 编
cd_exe = out / 'snap-codec'
r = subprocess.run([a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-D__ANDROID__', '-D__builtin_dump_struct(a,b)=', '-pthread', '-w', '-no-pie', '-O0', '-g', '-fsanitize=address'] + nvn_inc +
                   [f'-DCODEC_SRC="{nvn_dir / "nvn2_codec.c"}"', str(test.with_name('snap_codec_test.c')), '-o', str(cd_exe), '-Wl,--unresolved-symbols=ignore-all'], capture_output=True, text=True)
record('codec-build', r, r.returncode == 0)
if r.returncode == 0:
    for case in ['ok', 'codec', 'counter', 'ring-head', 'ring-count', 'fill-entry', 'last', 'pool']:
        r = subprocess.run([str(cd_exe), case], capture_output=True, text=True, timeout=30, env=clean_env | {'ASAN_OPTIONS': 'detect_leaks=0'})
        record(f'codec-{case}', r, r.returncode == 0 and f'PASS {case}' in r.stdout)

# snap-thread-admit / snap-thread-apple：恢复的线程（snap_thread_main）在安卓上走与新线程（thread_main）同一套准入，苹果不走。
#   宿主跑不了 thread.c 的安卓线程（fault/tests/run_thread.py 缺 NDK 头），按预处理后的函数体核结构。苹果缺 mach 等头文件：去掉 #include 后按 __APPLE__=1 解 #if
thread_c = root / 'runtime/src/thread.c'
def fn_body(text, sig):
    i = text.find(sig)
    if i < 0: return None
    j = text.index('{', i); d = 0
    for k in range(j, len(text)):
        d += {'{': 1, '}': -1}.get(text[k], 0)
        if d == 0: return text[j:k + 1]
r = subprocess.run([a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-D__ANDROID__', '-E', '-P'] + inc + [str(thread_c)], capture_output=True, text=True)
body = fn_body(r.stdout, 'snap_thread_main(void *arg)') if r.returncode == 0 else None
host = fn_body(r.stdout, 'static void thread_host_android(thr_t *t)') if r.returncode == 0 else None
bad = []
if r.returncode == 0 and body is None: bad.append('预处理结果里找不到 snap_thread_main')
if body is not None:
    pos = lambda s: body.find(s)
    if body.count('thread_host_android(') != 1 or body.count('guest_admit_android(') != 1: bad.append(f'thread_host_android( {body.count("thread_host_android(")} 次、guest_admit_android( {body.count("guest_admit_android(")} 次（应各 1 次）')
    elif not pos('pthread_setspecific(g_keythr') < pos('thread_host_android('): bad.append('thread_host_android 不在 pthread_setspecific(g_keythr, t) 之后')
    elif not pos('sw_xstack_thread_init(') < pos('guest_admit_android(') < pos('sw_xstack_snap_enter('): bad.append('guest_admit_android 不在 sw_xstack_thread_init 之后、sw_xstack_snap_enter 之前')
    if __import__('re').search(r't->pt\s*=\s*pthread_self', body): bad.append('锁外仍写 t->pt = pthread_self()')
    if 'guest_thread_init(' in body: bad.append('调了 guest_thread_init（恢复线程用快照里的 own_tls / own_obj）')
    if host is None: bad.append('找不到 thread_host_android 的定义')
    else: bad += [f'thread_host_android 里重复调 {f}' for f in ['s2a_crash_thread_init(', 'preempt_stack_init(', 'guest_thread_init('] if f in host]
r.stderr += ''.join(x + '\n' for x in bad)
record('snap-thread-admit', r, r.returncode == 0 and not bad)
# snap-thread-unsettled：安卓上恢复线程没就位（准入时已在停局、先收掉了）→ s2a_snap_threads_start 报红回 -1，不起剩下的、不报「全部就位」。
#   带头文件预处理会把 atomic_load / LOG 展开，这条按去掉 #include 后 __ANDROID__=1 解 #if 的源码核（同下面苹果的办法）
UNSETTLED = 'if (atomic_load(&g_snap_settled) < started)'
src = ''.join(l for l in thread_c.read_text(encoding='utf-8').splitlines(True) if not l.lstrip().startswith('#include'))
r = subprocess.run([a.cc, '-E', '-P', '-undef', '-D__ANDROID__=1', '-x', 'c', '-'], input=src, capture_output=True, text=True)
start = fn_body(r.stdout, 'int s2a_snap_threads_start(void)') if r.returncode == 0 else None
bad = ['预处理结果里找不到 s2a_snap_threads_start'] if r.returncode == 0 and start is None else []
if start is not None:
    w = start.find('while (atomic_load(&g_snap_settled) < started'); u = start.find(UNSETTLED, w + 1) if w >= 0 else -1
    blk = fn_body(start[u:], UNSETTLED) if u >= 0 else None
    if blk is None: bad.append(f'等就位的循环之后没有「{UNSETTLED}」分支')
    else: bad += [f'没就位分支里缺 {x}' for x in ['【红】', 'free(ord)', 'return -1'] if x not in blk]
r.stderr += ''.join(x + '\n' for x in bad)
record('snap-thread-unsettled', r, r.returncode == 0 and not bad)
r = subprocess.run([a.cc, '-E', '-P', '-undef', '-D__APPLE__=1', '-x', 'c', '-'], input=src, capture_output=True, text=True)
body = fn_body(r.stdout, 'snap_thread_main(void *arg)') if r.returncode == 0 else None
bad = ['预处理结果里找不到 snap_thread_main'] if r.returncode == 0 and body is None else []
if body is not None: bad += [f'苹果段出现 {f}' for f in ['thread_host_android(', 'guest_admit_android('] if f in body]
start = fn_body(r.stdout, 'int s2a_snap_threads_start(void)') if r.returncode == 0 else None
if start is not None and UNSETTLED in start: bad.append('苹果段的 s2a_snap_threads_start 出现没就位分支（苹果不改）')
r.stderr += ''.join(x + '\n' for x in bad)
record('snap-thread-apple', r, r.returncode == 0 and not bad)

# snap-freeze-android / snap-thaw-android / snap-freeze-apple（阶段 3c）：安卓冻结 0.5 秒后每 10 ms 给没到门的线程发 SIGURG，停在游戏代码里的（pmach）
#   从信号帧取现场（snap_uc_get 成功才记 RUN）；解冻先清 snap_run 再清 g_snap_frz。同上，去掉 #include 后按 __ANDROID__=1 解 #if 核函数体。
#   苹果段与改动前（b7a26ab80）逐 token 比：存 token 序列的 sha256，浅克隆里没有那个提交也能比
import hashlib, re
FREEZE, THAW, GATE = 'int s2a_snap_freeze(int timeout_ms, int *nthr, int *nst)', 'void s2a_snap_thaw(void)', 'void s2a_gate_stop(uint64_t *regs, uint64_t resume)'
def pp(text, plat):
    s = ''.join(l for l in text.splitlines(True) if not l.lstrip().startswith('#include'))
    return subprocess.run([a.cc, '-E', '-P', '-undef', f'-D{plat}=1', '-x', 'c', '-'], input=s, capture_output=True, text=True)
def order(b, *keys):   # 每个锚点都要找得到（缺锚点算红），再比先后
    ps = [b.find(k) for k in keys]
    return [f'找不到 {k}' for k, p in zip(keys, ps) if p < 0] or ([] if ps == sorted(ps) else [f'先后不对：{" < ".join(keys)}（位置 {ps}）'])
def freeze_bad(text):
    r = pp(text, '__ANDROID__'); b = fn_body(r.stdout, FREEZE) if r.returncode == 0 else None; g = fn_body(r.stdout, GATE) if r.returncode == 0 else None
    if b is None or g is None: return [f'预处理失败或找不到 s2a_snap_freeze / s2a_gate_stop：{r.stderr[-300:]}']
    bad = [f's2a_snap_freeze 缺 {x}' for x in ['pthread_kill(t->pt, SIGURG)', '500000000', '10000000', 't->pmach', 'paused_ack', '!t->exited && t->pt'] if x not in b]
    bad += order(b, 'if (snap_uc_get(', 'snap_run = 1')
    bad += [x for x in ['取现场在阶段 3c'] if x in b]
    bad += [f'没到齐的原因缺「{x}」' for x in ['在系统调用里', 'pmach=0', '信号帧缺 FPSIMD', '处在宿主调用里', '信号没送到', '停在读计数器门 / 自旋闸里'] if x not in b]
    # 不在自己客体栈上的（宿主函数入口的线程、宿主调用里回调的游戏函数）不记 RUN：判据在取现场之前；只链 thread.c 的单测弱缺省回 0（不当成功兜底）
    #   判据读 SIGURG 那一刻（改道之前）记下的 pgstk，不读停放时的槽（改道已把 cur 下移，G3 / 12-20 真机 T1）
    bad += order(b, 'if (!t->pgstk) continue;', 'if (snap_uc_get(', 'snap_run = 1')
    if 'thr_on_guest_stack(' in b: bad.append('s2a_snap_freeze 又读停放时的切栈槽（thr_on_guest_stack）：改道后 cur ≠ top，永远判宿主调用里')
    w = fn_body(r.stdout, 'int sw_xstack_slot_on_guest(uint64_t slotp)')
    if w is None or 'return 0;' not in w: bad.append('thread.c 缺 sw_xstack_slot_on_guest 的弱缺省（回 0）')
    bad += ['s2a_gate_stop: ' + x for x in order(g, 'pmach = 0', 'pause_park(')]
    # 门里停放（park_at 4）是安全点：判齐那一轮先按门帧取现场（snap_gate_take）再判状态；续跑地址按门帧口径记成 resume − 4
    bad += order(b, 'snap_gate_take(t)', 'int st = snap_state(t)')
    bad += ['s2a_gate_stop: ' + x for x in order(g, 't->svc_pc = resume - 4; t->park_at = 4;', 'pause_park(')]   # 门里停放不在游戏代码上：上一次抢占留下的 pmach 不能让冻结把旧信号帧当现场
    return bad
def thaw_bad(text):
    r = pp(text, '__ANDROID__'); b = fn_body(r.stdout, THAW) if r.returncode == 0 else None
    return [f'预处理失败或找不到 s2a_snap_thaw：{r.stderr[-300:]}'] if b is None else order(b, 'snap_run = 0', 'atomic_store(&g_snap_frz, 0)')
def apple_sha(text):
    r = pp(text, '__APPLE__'); bs = [fn_body(r.stdout, s) for s in (FREEZE, THAW, GATE)] if r.returncode == 0 else [None]
    if None in bs: return None
    return hashlib.sha256('\x00'.join(re.findall(r'"(?:\\.|[^"\\])*"|\w+|\S', ''.join(bs))).encode()).hexdigest()
# b7a26ab80 起的苹果段 sha 是 b8fc965e…edee。U7 1A 有意连苹果一起改（门里停放记 RUN 两平台同一条）：冻结开始广播 g_pause_cv、判齐前 snap_gate_take；
#   解冻只对 Mach 挂住的（snap_run 1）thread_resume；s2a_gate_stop 收续跑地址、park_at 4、停完清 park_at。新 BASE 按改后的三段重算
APPLE_BASE_SHA = '09a41bb43b7e795d4036eb664f5a2aa89fd5e915080181183e5d76fa67344e9f'   # s2a_snap_freeze + s2a_snap_thaw + s2a_gate_stop 的苹果 token 序列
tc = thread_c.read_text(encoding='utf-8')
for case, bad in [('snap-freeze-android', freeze_bad(tc)), ('snap-thaw-android', thaw_bad(tc))]:
    r = fake(not bad, ''.join(x + '\n' for x in bad)); record(case, r, not bad)
sha = apple_sha(tc); r = fake(sha == APPLE_BASE_SHA, f'苹果 token 序列 sha256 {sha}，BASE {APPLE_BASE_SHA}\n'); record('snap-freeze-apple', r, sha == APPLE_BASE_SHA)

# snap-run-pc-check / snap-run-load / snap-preempt-load / snap-run-apple（阶段 3c）：安卓恢复停在游戏代码里的线程（RUN）。
#   起线程之前逐条查现场 PC 在本局游戏代码里；恢复线程就位前填好 snap_mc，等冻结放开、取核后自发 SIGURG，on_preempt 在任何抢占处理之前把快照现场写进信号帧。
STARTF, MAINF, UNFRZ, PREEMPT, LOADF = 'int s2a_snap_threads_start(void)', 'static void *snap_thread_main(void *arg)', 'void s2a_snap_unfreeze(void)', 'static void on_preempt(int sig, siginfo_t *si, void *ctx)', 'static void snap_run_load_android(thr_t *t)'
def droid(text, *sigs):
    r = pp(text, '__ANDROID__'); bs = [fn_body(r.stdout, s) for s in sigs] if r.returncode == 0 else [None]
    return None if None in bs else bs
def run_pc_bad(text):
    bs = droid(text, STARTF)
    if bs is None: return ['预处理失败或找不到 s2a_snap_threads_start']
    b = bs[0]; bad = order(b, 'pc_in_guest_text(', 'return -1', 'atomic_store(&g_snap_frz, 1)') + (['还有「阶段 3c」的整体拒绝'] if '阶段 3c' in b else [])
    # RUN 现场 sp 不在游戏内存里（内存账空闲 / 不可访问）：起线程之前报红、回 -1
    k = b.find('s2a_mem_query(r->rregs[31] - 1')
    bad += ['sp 检查: ' + x for x in order(b[k:] if k >= 0 else '', 's2a_mem_query(r->rregs[31] - 1', 'mi.state != 0 && mi.state != 0x10', '的现场 sp', 'return -1', 'atomic_store(&g_snap_frz, 1)')]
    return bad
def run_load_bad(text):
    bs = droid(text, MAINF, LOADF, UNFRZ)
    if bs is None: return ['预处理失败或找不到 snap_thread_main / snap_run_load_android / s2a_snap_unfreeze']
    m, l, u = bs
    bad = ['snap_thread_main: ' + x for x in order(m, 't->snap_mc = calloc(', 'r->rregs', 'atomic_fetch_add(&g_snap_settled', 't->snap_run = 1', 'snap_run_load_android(t)')]
    bad += ['snap_run_load_android: ' + x for x in order(l, 'g_session_stop', 's2a_thread_terminal_stop_point(', 'android_vm_barrier(t)', 'core_acquire(t)',
                                                         't_snap_load =', 'SIG_UNBLOCK', 'pthread_kill(pthread_self(), SIGURG)')]
    bad += ['snap_run_load_android: ' + x for x in order(l, 'thread_condition_wait(t, &g_pause_cv', 's2a_thread_terminal_stop_point(')]   # 等冻结放开在 g_pause_cv 上（frz_recalc_locked 全放开时广播）
    # 清 RUN 标记持 G、在等待循环之后放 G 之前：放 G 后到装回之间（android_vm_barrier / core_acquire）新起的冻结不能再把它当 RUN 用旧 snap_mc 存档
    bad += ['snap_run_load_android: ' + x for x in order(l, 'thread_condition_wait(t, &g_pause_cv', 't->snap_run = 0', 'pthread_mutex_unlock(&G)', 'android_vm_barrier(t)')]
    if l.count('t->snap_run = 0') != 1: bad.append(f'snap_run_load_android: t->snap_run = 0 出现 {l.count("t->snap_run = 0")} 次（应 1 次）')
    k = l.rfind('pthread_kill(')
    if k < 0 or 's2a_thread_terminal_stop_point(' not in l[k:] or '【红】' not in l[k:]: bad.append('snap_run_load_android: 最后一次 pthread_kill 之后没有打红 + s2a_thread_terminal_stop_point')
    # 失败路径等停局要在 g_pause_cv 上（thread_condition_wait 置 vm_wait_safe，停世界普查算它停住），不能 usleep 轮询
    def fail_wait(name, seg):
        e = seg.find('s2a_thread_terminal_stop_point(')
        w = seg[:e] if e >= 0 else seg
        return [] if 'thread_condition_wait(t, &g_pause_cv' in w and 'usleep(' not in w else [f'{name}: 失败路径在停点之前不是 thread_condition_wait(t, &g_pause_cv 等停局（或用了 usleep）']
    if k >= 0: bad += fail_wait('snap_run_load_android 装不回', l[k:])
    c = m.find('t->snap_mc = calloc(')
    if c >= 0: bad += fail_wait('snap_thread_main 分配失败', m[c:])
    bad += ['s2a_snap_unfreeze: ' + x for x in order(u, '放开冻结后各自装回快照现场接着跑', 'atomic_store(&g_snap_frz, 0)')]
    return bad
def preempt_load_bad(text):
    bs = droid(text, PREEMPT)
    if bs is None: return ['预处理失败或找不到 on_preempt']
    return order(bs[0], 'thread_current_or_null()', 'if (t_snap_load', 'snap_uc_put(', 'module_of(') + order(bs[0], 'if (t_snap_load', 't_snap_load = NULL', 'module_of(')
def apple_sha4(text):
    r = pp(text, '__APPLE__'); bs = [fn_body(r.stdout, s) for s in (MAINF, STARTF, UNFRZ, PREEMPT)] if r.returncode == 0 else [None]
    return None if None in bs else hashlib.sha256('\x00'.join(re.findall(r'"(?:\\.|[^"\\])*"|\w+|\S', ''.join(bs))).encode()).hexdigest()
APPLE_RUN_BASE_SHA = 'c746bc85f69c3d35a8ad626ad2c3c95680f8a6fa44b04a8f3fc69615e6431668'   # b8f682747 上 snap_thread_main + s2a_snap_threads_start + s2a_snap_unfreeze + on_preempt 的苹果 token 序列
# snap-preempt-gstack（G3）：on_preempt 在改道（s2a_android_fault_redirect_call 把切栈槽 cur 下移 256）之前按本线程的槽判「在不在客体栈上」，记进 pgstk
SELFGS = 'static int self_on_guest_stack(void) {'   # 带花括号：跳过 on_preempt 前的前置声明
def preempt_gstack_bad(text):
    bs = droid(text, PREEMPT, SELFGS)
    if bs is None: return ['预处理失败或找不到 on_preempt / self_on_guest_stack']
    bad = order(bs[0], 'me->pmach = pc_in_guest_text(pc)', 'me->pgstk = self_on_guest_stack()', 's2a_android_fault_redirect_call(')
    bad += [f'self_on_guest_stack 缺 {x}' for x in ['sw_xstack_slot_on_guest(', 'pthread_getspecific(', 'sw_xstack_pause_key()'] if x not in bs[1]]
    return bad
for case, bad in [('snap-run-pc-check', run_pc_bad(tc)), ('snap-run-load', run_load_bad(tc)), ('snap-preempt-load', preempt_load_bad(tc)), ('snap-preempt-gstack', preempt_gstack_bad(tc))]:
    r = fake(not bad, ''.join(x + '\n' for x in bad)); record(case, r, not bad)
# snap-xstack-on-guest：冻结判「在自己客体栈上」的 xstack.c 判据 = 有客体栈（gtop）且没有切过栈的宿主调用（cur == top），只在非苹果编
xs_c = root / 'runtime/src/xstack.c'
def xs_on_guest_bad(text):
    r = pp(text, '__ANDROID__'); w = fn_body(r.stdout, 'int sw_xstack_slot_on_guest(uint64_t slotp)') if r.returncode == 0 else None
    if w is None: return ['预处理失败或 xstack.c 找不到 sw_xstack_slot_on_guest']
    bad = [f'sw_xstack_slot_on_guest 缺 {x}' for x in ['s->gtop', 's->cur == s->top'] if x not in w]
    ra = pp(text, '__APPLE__')
    if ra.returncode or 'sw_xstack_slot_on_guest' in ra.stdout: bad.append('苹果段出现 sw_xstack_slot_on_guest（苹果不改）')
    return bad
xtext = xs_c.read_text(encoding='utf-8')
for case, bad in [('snap-xstack-on-guest', xs_on_guest_bad(xtext))]:
    r = fake(not bad, ''.join(x + '\n' for x in bad)); record(case, r, not bad)
sha = apple_sha4(tc); r = fake(sha == APPLE_RUN_BASE_SHA, f'苹果 token 序列 sha256 {sha}，BASE {APPLE_RUN_BASE_SHA}\n'); record('snap-run-apple', r, sha == APPLE_RUN_BASE_SHA)

# uctx-*：信号帧（ucontext_t）与快照寄存器互换（runtime/src/snap_uctx.h），本机编、真信号往返；不是 Linux aarch64 时测试自己打 SKIP 回 0。
#   -include @SRC：负对照把头文件换成变异体，测试里的 #include "snap_uctx.h" 由同名防重宏挡掉
uctx_h = root / 'runtime/src/snap_uctx.h'
uctx_cmd = [a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror', '-include', '@SRC', '-I', str(root / 'runtime/src'), str(test.with_name('snap_uctx_test.c')), '-o', '@OUT']
uctx_exe = out / 'snap-uctx'
r = subprocess.run([x.replace('@SRC', str(uctx_h)).replace('@OUT', str(uctx_exe)) for x in uctx_cmd], capture_output=True, text=True)
record('uctx-build', r, r.returncode == 0)
if r.returncode == 0:
    for case in ['uctx-roundtrip', 'uctx-x18-kept', 'uctx-no-fpsimd', 'uctx-pstate-nzcv']:
        r = subprocess.run([str(uctx_exe), case], capture_output=True, text=True, timeout=30, env=clean_env)
        record(case, r, r.returncode == 0)

# snap-freeze-*：安卓内存 svc 入口的冻结停放（snap_freeze_test.c 收进真 thread.c，-D__ANDROID__）。真机 0x21 线程停在 s2a_android_memory_svc_enter、
#   park_at 原先清成 0，5 次冻结都到不齐（12-17 小米 24122RKC7C PICO PARK）。顶层门帧停放按入口记；0x23 的嵌套分派（31 格副本）只因即时存档冻结时不停
#   变异体经私有目录换 thread.c（-I 排在 runtime/src 前；thread.c 的相对 include 经 android 链接回仓库）
def freeze_build(name, tsrc=None, extra=()):
    exe = out / name; pre = list(extra)
    if tsrc is not None:
        d = out / f'{name}-src'; (d / 'runtime/src').mkdir(parents=True, exist_ok=True); (d / 'runtime/src/thread.c').write_text(tsrc)
        if not (d / 'android').exists(): (d / 'android').symlink_to(root / 'android')
        pre += ['-I', str(d / 'runtime/src')]
    r = subprocess.run([a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-D__ANDROID__', '-DS2A_UNIT_TEST', '-pthread', '-Wall', '-Wextra', '-Werror', '-Wno-misleading-indentation', '-Wno-format-truncation']
                       + pre + inc + ['-I', str(root), str(test.with_name('snap_freeze_test.c')), str(test.with_name('snap_freeze_xs.c')), '-o', str(exe)], capture_output=True, text=True)
    return r, exe
r, freeze_exe = freeze_build('snap-freeze'); record('snap-freeze-build', r, r.returncode == 0)
if r.returncode == 0:
    # sigurg-*（G3，12-20 真机 T1）：SIGURG 停住、在客体栈上的记 RUN；SIGURG 之前就在宿主回调里 / 没有客体栈的照旧拒（时限 1500 毫秒，拒的用例等满时限）
    # gate-*（ff0225670 真机 U7）：停在读计数器门 / 自旋闸里的按门帧记 RUN；guest-return-life：回客体处的生命周期停放在即时存档冻结开始时放走
    for case, lim in [('mem-entry', []), ('nested', []), ('nested-life', []), ('sigurg-guest', []), ('sigurg-host-cb', ['1500']), ('sigurg-no-gstack', ['1500']),
                      ('gate-life', []), ('gate-snap', []), ('guest-return-life', [])]:
        r = subprocess.run([str(freeze_exe), case] + lim, capture_output=True, text=True, timeout=30, env=clean_env)
        record(f'snap-freeze-{case}', r, r.returncode == 0 and f'PASS {case}' in r.stdout)
# bad-*：坏快照的个数（句柄记录多过句柄表、线程条数 / 句柄日志项数远多过内容），按 ASan 编一份跑：回 -1、不越界
r, bad_exe = freeze_build('snap-bad-kernel', extra=['-fsanitize=address', '-g']); record('snap-bad-kernel-build', r, r.returncode == 0)
if r.returncode == 0:
    for case in ['bad-handles', 'bad-threads', 'bad-hlog']:
        r = subprocess.run([str(bad_exe), case], capture_output=True, text=True, timeout=30, env=clean_env | {'ASAN_OPTIONS': 'detect_leaks=0:allocator_may_return_null=1:max_allocation_size_mb=1024'})
        record(case, r, r.returncode == 0 and f'PASS {case}' in r.stdout)

# dump-mod-range（阶段 4b-1）：dump_mem 在窗口之外再扫模块区（s2a_snap_mod_range 回的 [g_mod_base, 已切字节)）。主机上没有跑真 dump_mem 的夹具（需要冻结的游戏线程 + 真映射），
#   这里核源码接线：dump_mem 里的 s2a_snap_mod_range( 在 #if !defined(__APPLE__) 里、在 snap_plat_region_next( 扫描循环之前；外层区段循环遇「放弃 / 别名建不出」就停；
#   弱引用声明在 #if !defined(__APPLE__) 里（苹果仍只扫窗口）。再用 -D__ANDROID__ -fsyntax-only 单独编一遍 snapshot.c
SNAPSHOT_C = root / 'runtime/src/snapshot.c'
MODDECL = 'int s2a_snap_mod_range(uint64_t *lo, uint64_t *n) __attribute__((weak));'
def pp_top(text, pos):
    """text[:pos] 里还没闭合的最内层预处理条件行（没有回 None）"""
    st = []
    for l in text[:pos].splitlines():
        s = l.strip()
        if s.startswith(('#if', '#ifdef', '#ifndef')): st.append(s)
        elif s.startswith('#endif'): st.pop()
    return st[-1] if st else None
def dump_mod_bad(text):
    b = fn_body(text, 'static int dump_mem(')
    if b is None: return ['找不到 dump_mem']
    i, j = b.find('s2a_snap_mod_range('), b.find('snap_plat_region_next(')
    bad = []
    if i < 0: return ['dump_mem 里没有 s2a_snap_mod_range(']
    if j < 0 or i > j: bad.append('s2a_snap_mod_range( 不在 snap_plat_region_next( 扫描循环之前')
    if pp_top(b, i) != '#if !defined(__APPLE__)': bad.append(f'dump_mem 里的 s2a_snap_mod_range( 不在 #if !defined(__APPLE__) 里（最内层 {pp_top(b, i)!r}）')
    if 'for (int ri = 0; ri < nrg && !afail && !atomic_load(&g_snap_abandoned); ri++)' not in b: bad.append('外层区段循环缺「ri < nrg && !afail && !atomic_load(&g_snap_abandoned)」停止条件')
    d = text.find(MODDECL)
    if d < 0: bad.append('缺弱引用声明 ' + MODDECL)
    elif pp_top(text, d) != '#if !defined(__APPLE__)': bad.append('弱引用声明不在 #if !defined(__APPLE__) 里')
    return bad
bad = dump_mod_bad(SNAPSHOT_C.read_text(encoding='utf-8'))
r = subprocess.run([a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-D__ANDROID__', '-pthread', '-Wno-attributes', '-Wno-format-truncation', '-Wno-misleading-indentation', '-fsyntax-only'] + inc + ['-I', str(lz4), str(SNAPSHOT_C)], capture_output=True, text=True)
r.stderr += ''.join(x + '\n' for x in bad)
record('dump-mod-range', r, r.returncode == 0 and not bad)
dump_mod_ok = r.returncode == 0 and not bad

# 宿主地址槽（loader.c relocate 末尾登记、s2a_snap_hostslots_reapply 重写）：真编 loader.c + nrodefer.c，两个子进程同一模块地址存 / 取。
#   hostslot-arena：模块区内的 RELATIVE / GLOB_DAT 槽恢复后是运行中的值；hostslot-host：真宿主地址槽仍按本进程重写
LOADER_C = root / 'runtime/src/loader.c'
hs_cmd = [a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror', '-DS2A_UNIT_TEST', '-I', str(root / 'runtime/include'), '-I', str(root / 'runtime/src'),
          '-I', str(root / 'tests/support/hoststub'), str(test.with_name('snap_hostslot_test.c')), '@SRC', str(root / 'runtime/src/nrodefer.c'), '-pthread', '-o', '@OUT']
hs_exe = out / 'snap-hostslot'
r = subprocess.run([x.replace('@SRC', str(LOADER_C)).replace('@OUT', str(hs_exe)) for x in hs_cmd], capture_output=True, text=True)
for c in ['arena', 'host']:
    x = subprocess.run([str(hs_exe), c], capture_output=True, text=True, timeout=30, env=clean_env) if r.returncode == 0 else r
    record(f'hostslot-{c}', x, r.returncode == 0 and x.returncode == 0 and f'PASS {c}' in x.stdout)

# 负对照（本段新用例）：批里去掉 snap_far_none.o 必须报缺定义；同一个目标文件放两份必须报重复；定时线程去掉开关判断 / 一次性标志、图形占位改成「非空即跳过」、装回写 x18、装回整个换 pstate 都必须被对应用例拒掉。
print('【负对照开始】', flush=True)
neg = []
try:
    if not droid_fails:
        un, _ = closure_check([o for o in droid_objs if o.stem != 'lc-android-snap_far_none'])
        _, du = closure_check(droid_objs + [o for o in droid_objs if o.stem == 'lc-android-snap_far_none'])
        neg += [('link-closure/去掉 snap_far_none', bool(un)), ('link-closure/重复目标文件', bool(du))]
    def mut(name, src, old, new, build_cmd, runs):
        t = src.read_text(); assert t.count(old) == 1, f'{name}: {old!r} 出现 {t.count(old)} 次'
        m = out / f'mut-{name}{src.suffix}'; m.write_text(t.replace(old, new)); exe = out / f'mut-{name}'
        b = subprocess.run([x.replace('@SRC', str(m)).replace('@OUT', str(exe)) for x in build_cmd], capture_output=True, text=True)
        if b.returncode: neg.append((name, False)); print(b.stderr); return
        neg.append((name, any(subprocess.run([str(exe)] + args, capture_output=True, text=True, timeout=30, env=clean_env | env).returncode == 1 for args, env in runs)))
    snapc = root / 'runtime/src/snapshot.c'
    tcmd = [a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-D__ANDROID__', '-DS2A_UNIT_TEST', '-pthread', '-w', '-no-pie'] + inc + ['-I', str(lz4), str(test.with_name('snap_timer_test.c')), '@SRC', str(snapsw), '-o', '@OUT',
            '-Wl,--wrap=pthread_create,--wrap=pthread_detach,--unresolved-symbols=ignore-all']
    d0 = {'S2A_SNAP_AT': '1', 'S2A_SNAP_DIR': '/tmp/s2a-snap-timer-test-unused'}
    mut('timer-no-switch', snapc, 'if (!at || !*at || !s2a_snap_saving()) return;', 'if (!at || !*at) return;', tcmd, [(['early', '0'], d0), (['late', '0'], {})])
    rcmd = [a.cc, '-std=gnu11', '-D_GNU_SOURCE', '-D__ANDROID__', '-DS2A_UNIT_TEST', '-pthread', '-w', '-no-pie'] + inc + ['-I', str(lz4), str(test.with_name('snap_restore_busy_test.c')), '@SRC', str(snapsw), '-o', '@OUT', '-Wl,--unresolved-symbols=ignore-all']
    (out / 'restore-busy-mut').mkdir(exist_ok=True)
    mut('restore-no-busy', snapc, 'atomic_store(&g_snap_restore_busy, 1);', '', rcmd, [([str(out / 'restore-busy-mut')], {})])
    mut('restore-no-clear', snapc, 'atomic_store(&g_snap_restore_busy, 0);', '', rcmd, [([str(out / 'restore-busy-mut')], {})])
    # menu-state：位 3 不经 restore_offered（直接用 ex）→ menu-off-exists 必须红；busy 为 1 时仍走 s2a_snap_exists 的修复（去掉 busy 分支）由接线测试 test_menu_state_busy_first 卡
    mmut = lambda name, old, new, case: mut(name, snapc, old, new, mcmd, [([menu_dir(out / f'menu-{name}', case[1]), str(case[3])], case[2])])
    mmut('menu-bit3-ex', '(s2a_snap_restore_offered(ex) ? 8 : 0)', '(ex ? 8 : 0)', MENU_CASES[3])
    mut('timer-no-once', snapc, 'if (atomic_exchange(&g_snap_timer_armed, 1)) return;', '', tcmd, [(['late', '1'], {'S2A_TEST_SNAP_PROP': '1'})])
    gcmd = [a.cc, '-std=gnu11'] + inc + [str(test.with_name('snap_nogfx_test.c')), '@SRC', '-o', '@OUT']
    gcmd = [x for x in gcmd] + ['-lz']
    mut('gl-session-saved', root / 'android/native/nvn/nvn_snap_android.c', 'sel->kind != S2A_DIRECT_KIND_GL', '1', gcmd, [(['save', '-1'], {'T_GL': '1'})])
    mut('nogfx-any-nonempty', root / 'android/native/nvn/nvn_snap_android.c', 'return v && !strcmp(v, "1");', 'return v && *v;', gcmd, [(['save', '7'], {'S2A_SNAP_NO_GFX': 'true'})])
    # png：变异 nvn_snap_android.c（snap_png_test.c 收进的是变异体），对应用例必须被 png_case 拒：CRC 不含类型 / 行首滤波写 1 → png-write；
    #   缩略图不居中（从左边裁）→ png-thumb；按 min 缩（装下不盖满）→ png-thumb-tall；不核源路径 → png-thumb-wrong-src；不查图形会话 → restore-no-session
    def png_mut(name, old, new, case):
        sa = root / 'android/native/nvn/nvn_snap_android.c'; t = sa.read_text(); assert t.count(old) == 1, f'{name}: {old!r} 出现 {t.count(old)} 次'
        md = out / f'mut-{name}'; (md / 'android/native/nvn').mkdir(parents=True, exist_ok=True); (md / 'android/core-link/runtime-tests').mkdir(parents=True, exist_ok=True)
        (md / 'android/native/nvn/nvn_snap_android.c').write_text(t.replace(old, new))
        tsrc = md / 'android/core-link/runtime-tests/snap_png_test.c'; tsrc.write_text(test.with_name('snap_png_test.c').read_text())
        exe = md / 'snap-png'
        b = subprocess.run([x.replace('@SRC', str(tsrc)).replace('@OUT', str(exe)) for x in png_cmd], capture_output=True, text=True)
        if b.returncode: neg.append((name, False)); print(b.stderr); return
        neg.append((name, not png_case(exe, case)[0]))
    png_mut('png-crc-no-type', 'crc32(crc32(0L, Z_NULL, 0), (const Bytef *)typ, 4)', 'crc32(0L, Z_NULL, 0)', 'png-write')
    png_mut('png-filter-1', 'row[0] = 0;', 'row[0] = 1;', 'png-write')
    png_mut('thumb-no-center', 'ox = (sw * k - w) / 2', 'ox = 0', 'png-thumb')
    png_mut('thumb-contain', 'k = kx > ky ? kx : ky', 'k = kx < ky ? kx : ky', 'png-thumb-tall')
    png_mut('thumb-any-src', 'if (!g_grab_path[0] || strcmp(src, g_grab_path))', 'if (!g_grab_path[0])', 'png-thumb-wrong-src')
    png_mut('restore-no-session-check', 'if (!nvk_session_ready || !nvk_session_ready())', 'if (!nvk_session_ready)', 'restore-no-session')
    # nvn-handout：安卓不登记 → nvn-roundtrip 必须红；没包也回槽里的裸实现 → nvn-before-xwrap 必须红
    hle = nvn_dir / 'hle_nvn.c'
    mut('nvn-no-register', hle, '"nvn:%s:f", name); s2a_snap_handout_id(', '"nvn:%s:f", name); (void)(', nvn_cmd, [(['nvn-roundtrip'], {})])
    mut('nvn-proc-no-xwrap-gate', hle, 'if (!g_nvn_xwrapped) return 0;', '', nvn_cmd, [(['nvn-before-xwrap'], {})])
    # vpool：载回不 vm_remap / 重放不登记回放缓冲别名 / 载回多登记一次池表 → vpool-roundtrip 必须红；别名段并段不看 gen → vpool-roundtrip-adjacent-pools 必须红
    mut('vpool-load-no-remap', hle, 'vm_remap(mach_task_self(), &to, n, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(), (vm_address_t)phys, FALSE, &cur, &max, VM_INHERIT_NONE)', 'KERN_SUCCESS', vp_cmd, [(['vpool-roundtrip'], {})])
    mut('hle-no-live-tables', hle, 'if (hs_live_restore(f))', 'if (0)', vp_cmd, [(['live-objects'], {})])
    mut('vpool-replay-no-alias', hle, 'if (!rp_buf_alias_set((uintptr_t)v->base + lo, n, phys))', 'if (0)', vp_cmd, [(['vpool-roundtrip'], {})])
    mut('vpool-load-pool-add', hle, 'mprotect(v->base + lo, n, PROT_READ | PROT_WRITE);', 'mprotect(v->base + lo, n, PROT_READ | PROT_WRITE); nvn_be_pool_add(v->base + lo, n);', vp_cmd, [(['vpool-roundtrip'], {})])
    mut('vpool-alias-no-gen', hle, '(uintptr_t)ph == sph + sn && g == sg', '(uintptr_t)ph == sph + sn', vp_cmd, [(['vpool-roundtrip-adjacent-pools'], {})])
    # uctx：装回时也写 x18 → uctx-x18-kept 必须红
    mut('uctx-put-x18', uctx_h, 'if (i != 18) ', '', uctx_cmd, [(['uctx-x18-kept'], {})])
    # uctx：pstate 整个换成快照里的 cpsr → uctx-pstate-nzcv 必须红
    mut('put-pstate-full', uctx_h, 'mc->pstate = (mc->pstate & ~(uint64_t)0xF0000000u) | (regs[33] & 0xF0000000u);', 'mc->pstate = regs[33];', uctx_cmd, [(['uctx-pstate-nzcv'], {})])
    # 冻结：snap_run = 1 挪到 snap_uc_get( 判断之前 → snap-freeze-android 必须拒；解冻：删掉清 snap_run 那段 → snap-thaw-android 必须拒
    def tmut(old, new): assert tc.count(old) == 1, f'{old!r} 出现 {tc.count(old)} 次'; return tc.replace(old, new)
    GET, SET = 'if (snap_uc_get(&t->paused_context', 't->snap_run = 1; LOG("即时存档：线程 id %llu 停在游戏代码 %#llx（忙等不进门），SIGURG'
    neg.append(('freeze-run-before-get', bool(freeze_bad(tmut(SET, SET[len('t->snap_run = 1; '):]).replace(GET, 't->snap_run = 1; ' + GET)))))
    neg.append(('thaw-no-clear', bool(thaw_bad(tmut('glock(); for (thr_t *t = g_all; t; t = t->all) t->snap_run = 0; pthread_mutex_unlock(&G);', '')))))
    # 恢复：on_preempt 里写快照现场那段挪到 module_of( 之后 → snap-preempt-load 必须拒；删掉起线程前的 PC 检查 → snap-run-pc-check 必须拒
    LOAD = ('    if (t_snap_load) {\n        const struct snap_mach_ctx *mc = t_snap_load; t_snap_load = NULL;\n'
            '        if (snap_uc_put(uc, mc->regs, mc->neon, mc->fpsr, mc->fpcr) == 0) atomic_store(&me->preempting, 0);\n        return;\n    }\n')
    GUEST = '    int guest = module_of((void *)(uintptr_t)pc) != NULL;\n'
    neg.append(('preempt-load-after-module_of', bool(preempt_load_bad(tmut(LOAD, '').replace(GUEST, GUEST + LOAD)))))
    PCCHK = ('    for (uint32_t i = 0; i < g_snap_nthr; i++) { snap_thr_rec *r = &g_snap_thr[i]; if (r->state != SNAP_T_RUN || pc_in_guest_text(r->rregs[32])) continue;\n'
             '        LOG("【红】即时存档恢复：线程 id %llu 的现场 PC %#llx 不在本局游戏代码里", (unsigned long long)r->id, (unsigned long long)r->rregs[32]); return -1; }\n')
    neg.append(('run-no-pc-check', bool(run_pc_bad(tmut(PCCHK, '')))))
    # 恢复：删掉起线程前的 sp 检查 → snap-run-pc-check 必须拒
    SPCHK = ('    for (uint32_t i = 0; i < g_snap_nthr; i++) { snap_thr_rec *r = &g_snap_thr[i]; if (r->state != SNAP_T_RUN) continue;\n'
             '        s2a_meminfo mi; s2a_mem_query(r->rregs[31] - 1, &mi); if (mi.state != 0 && mi.state != 0x10) continue;\n')
    neg.append(('run-no-sp-check', bool(run_pc_bad(tmut(SPCHK, '')))))
    # 恢复：清 snap_run 挪回 core_acquire 之后（放 G 之后）→ snap-run-load 必须拒
    CLR = '    t->snap_run = 0;\n    pthread_mutex_unlock(&G);\n    if (stop) s2a_thread_terminal_stop_point();'
    ACQ = '    atomic_store(&t->off_guest, 1); core_acquire(t); atomic_store(&t->off_guest, 0);   // 同 android_preempt_resume\n'
    neg.append(('run-clear-after-acquire', bool(run_load_bad(tmut(CLR, CLR[len('    t->snap_run = 0;\n'):]).replace(ACQ, ACQ + '    t->snap_run = 0;\n')))))
    # 冻结：去掉「不在客体栈上不记 RUN」→ snap-freeze-android 必须拒；xstack.c 判据去掉 gtop / 改成不看 cur → snap-xstack-on-guest 必须拒
    neg.append(('freeze-no-guest-stack', bool(freeze_bad(tmut('                    if (!t->pgstk) continue;\n', '')))))
    # G3：冻结方退回读停放时的槽 → snap-freeze-android 必须拒；on_preempt 的 pgstk 挪到改道之后 → snap-preempt-gstack 必须拒
    neg.append(('freeze-read-slot-after-redirect', bool(freeze_bad(tmut('                    if (!t->pgstk) continue;\n',
        '                    if (!thr_on_guest_stack(t)) continue;\n')))))
    PGS = ' me->pgstk = self_on_guest_stack(); }'; RDR = '    if (s2a_android_fault_redirect_call(ctx, android_preempt_resume, me) != 1) _exit(126);\n'
    neg.append(('preempt-gstk-after-redirect', bool(preempt_gstack_bad(tmut(PGS, ' }').replace(RDR, RDR + '    me->pgstk = self_on_guest_stack();\n')))))
    XSB = 'return s && s->gtop && s->cur == s->top; }'
    assert xtext.count(XSB) == 1, f'{XSB!r} 出现 {xtext.count(XSB)} 次'
    neg.append(('xstack-on-guest-no-gtop', bool(xs_on_guest_bad(xtext.replace(XSB, 'return s && s->cur == s->top; }')))))
    neg.append(('xstack-on-guest-no-cur', bool(xs_on_guest_bad(xtext.replace(XSB, 'return s && s->gtop; }')))))
    # 失败路径改回 usleep 轮询等停局（停世界普查不算它停住）→ snap-run-load 必须拒；装不回、分配失败两处各变一次
    CVW = 'glock(); while (!atomic_load(&g_session_stop)) thread_condition_wait(t, &g_pause_cv, NULL); pthread_mutex_unlock(&G);'
    SLP = 'while (!atomic_load(&g_session_stop)) usleep(1000);'
    assert tc.count(CVW) == 2, f'{CVW!r} 出现 {tc.count(CVW)} 次'
    i1 = tc.index(CVW); i2 = tc.index(CVW, i1 + 1)
    neg.append(('run-fail-wait-usleep-load', bool(run_load_bad(tc[:i1] + SLP + tc[i1 + len(CVW):]))))
    neg.append(('run-fail-wait-usleep-alloc', bool(run_load_bad(tc[:i2] + SLP + tc[i2 + len(CVW):]))))
    # snap-freeze：顶层入口停放改回 park_at 0 → mem-entry 必须红（冻结回 -1）；嵌套分派在即时存档冻结中也停 → nested 必须红（读副本出界撞不可访问页 / 冻结到不齐）；
    #   嵌套分派连生命周期冻结也不停 → nested-life 必须红
    def freeze_mut(name, old, new, case):
        r, exe = freeze_build(f'mut-freeze-{name}', tmut(old, new))
        if r.returncode: neg.append((name, False)); print(r.stderr); return
        x = subprocess.run([str(exe), case, '1000'], capture_output=True, text=True, timeout=30, env=clean_env)
        neg.append((name, x.returncode != 0 and f'PASS {case}' not in x.stdout))
    freeze_mut('freeze-mem-entry-park0', 't->park_at = top ? 1 : 0;', 't->park_at = 0;', 'mem-entry')
    # G3 行为变异：pgstk 挪到改道之后取（读到下移后的槽）→ sigurg-guest 必须红；冻结不看 pgstk → sigurg-host-cb / sigurg-no-gstack 必须红（记了 RUN）
    freeze_mut('freeze-gstk-after-redirect', ' me->pgstk = self_on_guest_stack(); }   // 判客体栈必须在改道之前：改道把切栈槽下移\n'
               '    if (s2a_android_fault_redirect_call(ctx, android_preempt_resume, me) != 1) _exit(126);\n',
               ' }\n    if (s2a_android_fault_redirect_call(ctx, android_preempt_resume, me) != 1) _exit(126);\n    me->pgstk = self_on_guest_stack();\n', 'sigurg-guest')
    freeze_mut('freeze-gstk-ignored-host-cb', '                    if (!t->pgstk) continue;\n', '', 'sigurg-host-cb')
    freeze_mut('freeze-gstk-ignored-no-gstack', '                    if (!t->pgstk) continue;\n', '', 'sigurg-no-gstack')
    freeze_mut('freeze-nested-parks', '    if (!top && !atomic_load(&t->pause) && !atomic_load(&g_life_frz)) return;\n', '', 'nested')
    # U7 1A：冻结不按门帧取现场 → gate-life / gate-snap 必须红；续跑地址不减 4 → gate-life 必须红（pc 差 4）；门里只为暂停 / 生命周期冻结停 → gate-snap 必须红；
    #   回客体停放不放走 / 冻结开始不广播 → guest-return-life 必须红
    freeze_mut('freeze-gate-no-take', 'if (!t->snap_run) snap_gate_take(t); ', 'if (0) snap_gate_take(t); ', 'gate-life')
    freeze_mut('freeze-gate-no-take-snap', 'if (!t->snap_run) snap_gate_take(t); ', 'if (0) snap_gate_take(t); ', 'gate-snap')
    freeze_mut('gate-resume-no-minus4', 't->svc_pc = resume - 4;', 't->svc_pc = resume;', 'gate-life')
    freeze_mut('gate-skip-snap-frz', '    if (!atomic_load(&t->pause) && !atomic_load(&g_frz)) return;\n    uint64_t *sr',
               '    if (!atomic_load(&t->pause) && !(atomic_load(&g_frz) && !atomic_load(&g_snap_frz))) return;\n    uint64_t *sr', 'gate-snap')
    freeze_mut('guest-return-not-life-only', 't->park_at = 3; pause_park_when(t, 1);', 't->park_at = 3; pause_park_when(t, 0);', 'guest-return-life')
    freeze_mut('freeze-no-broadcast', 'atomic_store(&g_frz, 1); pthread_cond_broadcast(&g_pause_cv); pthread_mutex_unlock(&G);\n    uint64_t t0',
               'atomic_store(&g_frz, 1); pthread_mutex_unlock(&G);\n    uint64_t t0', 'guest-return-life')
    freeze_mut('freeze-nested-life-skips', 'if (!top && !atomic_load(&t->pause) && !atomic_load(&g_life_frz)) return;', 'if (!top) return;', 'nested-life')
    if dump_mod_ok:   # 变异体必须被 dump_mod_bad 判红：去掉非苹果包裹 / 调用挪到扫描循环之后 / 外层循环不看放弃 / 声明不登记
        st = SNAPSHOT_C.read_text(encoding='utf-8'); CALL = 's2a_snap_mod_range && s2a_snap_mod_range(&ml, &mn)'
        def dm_mut(name, old, new):
            assert st.count(old) == 1, f'{name}: {old!r} 出现 {st.count(old)} 次'
            neg.append((name, bool(dump_mod_bad(st.replace(old, new)))))
        dm_mut('dump-mod-no-apple-guard', '#if !defined(__APPLE__)\n    { uint64_t ml = 0, mn = 0;', '#if 1\n    { uint64_t ml = 0, mn = 0;')
        dm_mut('dump-mod-after-scan', CALL, 'snap_plat_region_next(0, 0) && ' + CALL)
        dm_mut('dump-mod-ignore-abandoned', 'ri < nrg && !afail && !atomic_load(&g_snap_abandoned)', 'ri < nrg')
    # 宿主地址槽：去掉模块区判定（模块内部的槽又记成宿主地址槽）→ hostslot-arena 必须红
    mut('hostslot-no-arena', LOADER_C, '          if (s2a_mod_arena_has && s2a_mod_arena_has((const void *)(uintptr_t)v, 1)) continue;\n', '', hs_cmd, [(['arena'], {})])
finally:
    print('【负对照结束】', flush=True)
for n, ok in neg: print(f'  negative control {n}:', 'PASS (rejected)' if ok else 'FAIL (not rejected)')
if not all(ok for _, ok in neg): raise SystemExit('FAIL: 新用例的负对照没被拒掉：' + str([n for n, ok in neg if not ok]))

# 负对照：判值换成「非空即开」，off-values 必须在这份上失败；规则里去掉属性 "0" 强制关那一支，prop0-beats-mode 必须失败；去掉设置那一支（回到只看属性），on/mode 必须失败。
mutants = [('snapsw-any-nonempty', 'prop && !strcmp(prop, "1")', 'prop && *prop', [('off-values', {'S2A_TEST_SNAP_PROP': v}) for v in ['0', 'true', 'on', '01']]),
           ('snapsw-no-prop0', '    if (prop && !strcmp(prop, "0")) { *why = "系统属性 debug.s2a.snap=0"; return 0; }\n', '', [('off-values', {'S2A_TEST_SNAP_PROP': '0', 'S2A_SNAP_MODE': '1'})]),
           ('snapsw-no-mode', 'if (mode && !strcmp(mode, "1"))', 'if (0)', [('on', {'S2A_SNAP_MODE': '1'})])]
src = snapsw.read_text(); mrs = []
print('【负对照开始】', flush=True)   # 变异按设计红的输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
try:
    for name, old, new, cases in mutants:
        if src.count(old) != 1: raise SystemExit(f'FAIL: snapsw.c 里 {old!r} 出现 {src.count(old)} 次，负对照无法构造')
        mutant = out / f'{name}.c'; mutant.write_text(src.replace(old, new))
        bad = build(f'snap-engine-{name}', src=mutant, extra=['-D__ANDROID__'])
        mrs.append((name, [run(bad, c, env) for c, env in cases]))
finally:
    print('【负对照结束】', flush=True)
(out / 'results.json').write_text(json.dumps(results, ensure_ascii=False, indent=2) + '\n')
# 变异体只有「正常失败」才算被拒：退出码 1 且 stderr 有 CHECK 打的 FAIL。
for name, rs in mrs:
    if not any(x.returncode == 1 and 'FAIL' in x.stderr for x in rs): raise SystemExit(f'FAIL: {name} 变异体没有被对应用例拒掉（{[x.returncode for x in rs]}）')
    print(f'负对照·预期：negative control: PASS ({name} mutant rejected)')
if not all(x['passed'] for x in results): raise SystemExit(1)
