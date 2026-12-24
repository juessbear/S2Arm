#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors

"""缺页只认领自己的范围 + 同页连续重执行上限（12-20 真机 D5 T5：地址 0xe38 的读缺页被回写读时等认领、原地重执行）的变异负对照。

正对照：t_dirty_readwait、t_dirty_pages、tracking failure_test（Linux）全绿。
负对照：在 build/dirty-rx-mutations/ 副本里对 nvn_dirty.c / track.c 做点变异（不碰源码树），每项必红且命中预期的用例。

用法：CC=gcc python3 graphics/nvn/tests/dirty_rx_mutation_test.py
"""
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / 'build/dirty-rx-mutations'
CC = shlex.split(os.environ.get('CC', 'cc'))
DIRTY = 'graphics/nvn/gfx/nvn/nvn_dirty.c'
TRACK = 'graphics/track/track.c'
TRK = 'android/native/runtime/tracking'
TRK_SRC = [f'{TRK}/platform.c', f'{TRK}/runtime.c', f'{TRK}/registry.c', 'android/native/plat_android.c',
           'android/native/memory.c', 'android/native/guest_signal.c', 'android/native/tsd.c',
           'runtime/src/layout.c', 'android/native/redlog.c']
TRK_FLAGS = ['-D_GNU_SOURCE', '-std=gnu11', '-O2', '-g', '-w', '-pthread', '-Iruntime/include']


def build_and_run(name, src, code):
    """src 换成 code（放到副本目录，-I 原目录让相对 include 照旧解析），编对应的测试并运行。"""
    d = OUT / name
    shutil.rmtree(d, ignore_errors=True)
    d.mkdir(parents=True)
    copy = d / Path(src).name
    copy.write_text(code, encoding='utf-8')
    exe = d / 't'
    inc = '-I' + str(ROOT / Path(src).parent)
    if src == DIRTY and name.startswith('rw'):   # 编法同 runtime/tests/mk/dirty_readwait.mk
        cmds = [[*CC, '-O2', '-g', '-w', '-D_GNU_SOURCE', '-DS2A_TEST_DIRTY_RW', '-Iruntime/include', inc, 'graphics/nvn/tests/t_dirty_readwait.c', str(copy),
                 'runtime/src/direct_host.c', '-lpthread', '-o', str(exe)]]
    elif src == DIRTY:
        cmds = [[*CC, '-O2', '-g', '-w', '-Iruntime/include', inc, 'graphics/nvn/tests/t_dirty_pages.c', str(copy), '-lpthread', '-o', str(exe)]]
    else:
        obj = d / 'track.o'
        cmds = [[*CC, *TRK_FLAGS, '-DS2A_TRACK_TEST', inc, '-c', str(copy), '-o', str(obj)],
                [*CC, *TRK_FLAGS, f'{TRK}/tests/failure_test.c', *TRK_SRC, str(obj), '-ldl', '-o', str(exe)]]
    for c in cmds:
        subprocess.run(c, check=True, cwd=ROOT)
    return subprocess.run([str(exe)], capture_output=True, text=True, cwd=ROOT, timeout=120)


# 名字前缀决定跑哪个测试：rw = t_dirty_readwait，pg = t_dirty_pages，tr = tracking failure_test。
# (名字, 说明, 文件, [(原文, 变异), …], 必须命中的红)
MUTANTS = [
    ('rw_readable', '过期读缺页不核当下可读（第 0 页、不可读页也重执行）', DIRTY,
     [('const int readable = rw_readable(a);', 'const int readable = 1;')], '✗ 从没武装过的不可访问页'),
    ('rw_ours', '过期读缺页不核跟踪范围（范围外可读地址也重执行）', DIRTY,
     [('int ours = 0;\n        for', 'int ours = 1;\n        for')], '✗ 已销毁池的地址不能吞掉无关读故障'),
    ('rw_key', 'H1 账面键只认写代号（连续几轮合法解除被数成一串）', DIRTY,
     [('rx_note(id, g ^ off)', 'rx_note(id, g)')], '✗ 连续 5 轮刚解除的写缺页'),
    ('pg_logfd', '红行写 fd 2（不走宿主日志 fd）', DIRTY,
     [('ssize_t w = write(g_s2a_logfd, b, (size_t)k);', 'ssize_t w = write(2, b, (size_t)k);')], '✗ 第 9 组 红行'),
    ('pg_cap', '去掉 H1 连续重执行上限（永远回 1）', DIRTY,
     [('if (n == 1) return 1;\n            if (n > 2)', 'if (n >= 1) return 1;\n            if (n > 2)')], '✗ 第 9 组'),
    ('pg_heal', 'H1 第 2 次不按账设回可写', DIRTY,
     [('const int ok = unprotect_chunk(r, p);   // 按账', 'const int ok = 1;   // 按账')], '✗ 第 9 组'),
    ('pg_rekey', 'H1 自愈后不换账面键（第 3 次又从 1 数起）', DIRTY,
     [('rx_rekey(id, atomic_load(&r->gen[p]) ^ off);', '(void)0;')], '✗ 第 9 组'),
    ('tr_scope', 'READFLUSH 竞争分支恢复「lastp 带可读位就认」（0xff 也认）', TRACK,
     [('(lp == PROT_READ || lp == (PROT_READ | PROT_WRITE))', '(lp != PROT_NONE && (lp & PROT_READ))')], 'FAIL H2b 没跟踪过的页'),
    ('tr_fe', 'lastp 0xfe 第一次就交回（不给重执行）', TRACK,
     [('return atomic_fetch_add(&l->reject[LI(pn)], 1) == 0;', 'return 0;')], 'FAIL H2b 外部改过'),
    ('tr_cap', '去掉 H2b 连续重执行上限（永远回 1）', TRACK,
     [('if (n > 2) { atomic_store(&l->state[LI(pn)], want); rx_red', 'if (0) { atomic_store(&l->state[LI(pn)], want); rx_red')], 'FAIL H2b 账上可读'),
    ('tr_heal', 'H2b 第 2 次不按记账保护设回', TRACK,
     [('const int ok = mp(pn, lp) == 0;', 'const int ok = 1;')], 'FAIL H2b 账上可读'),
    ('tr_order', '回到 6c92790c6 的顺序：不看 BUSY、先判第 3 次再占页', TRACK,
     [('        if (atomic_load(&l->state[LI(pn)]) == PG_BUSY) return 1;\n', ''),
      ('        const uint8_t want = lp == PROT_READ ? PG_RO : PG_RW; uint8_t cur = want;',
       '        if (n > 2) return 0;\n        const uint8_t want = lp == PROT_READ ? PG_RO : PG_RW; uint8_t cur = want;')], 'FAIL H2b 负对照：别的线程占着页'),
    ('tr_recheck', '占页后不复核记账保护（按旧快照设回、盖掉陷阱）', TRACK,
     [('if (atomic_load(&l->lastp[LI(pn)]) != lp || atomic_load(&l->mpseq[LI(pn)]) != seq) { atomic_store(&l->state[LI(pn)], want); return 1; }', '')], 'FAIL H2b 自愈前一刻设的陷阱'),
    ('tr_key', '账面键退回记账保护 lastp（合法 NONE↔READ 往返里不变）', TRACK,
     [('const unsigned n = rx_note(pn, seq);', 'const unsigned n = rx_note(pn, lp);')], 'FAIL H2b 负对照：两次之间一轮'),
    ('tr_logfd', '红行写 fd 2（不走宿主日志 fd）', TRACK,
     [('ssize_t w = write(g_s2a_logfd, b, (size_t)k);', 'ssize_t w = write(2, b, (size_t)k);')], 'FAIL H2b 红行（日志 fd）'),
]


def main():
    orig = {s: (ROOT / s).read_text(encoding='utf-8') for s in (DIRTY, TRACK)}
    # failure_test 用 memfd_create / MAP_FIXED_NOREPLACE，只在 Linux 上编；track 那两项变异随之只在 Linux 跑
    linux = sys.platform.startswith('linux')
    mutants = [m for m in MUTANTS if linux or not m[0].startswith('tr')]
    for name, src, ok in (('rw_pos', DIRTY, '✓ t_dirty_readwait'), ('pg_pos', DIRTY, '✓ t_dirty_pages'),
                          *((('tr_pos', TRACK, 'PASS Linux tracking failures'),) if linux else ())):
        r = build_and_run(name, src, orig[src])
        if r.returncode != 0 or ok not in r.stdout + r.stderr:
            sys.stderr.write(r.stdout + r.stderr)
            raise SystemExit(f'正控失败：{name} 未绿')
        print(f'正控 {name} 绿')
    print(f'【负对照开始】dirty_rx：{len(mutants)} 项点变异，每项必须精准拦截')
    for idx, (name, desc, src, edits, expect) in enumerate(mutants, 1):
        mut = orig[src]
        for old, new in edits:
            assert old in mut, f'变异 #{idx} 锚点未命中：{old!r}'
            mut = mut.replace(old, new)
        r = build_and_run(name, src, mut)
        out = r.stdout + r.stderr
        if r.returncode == 0 or expect not in out:
            sys.stderr.write(f'【红】变异 #{idx}（{desc}）未按预期变红（rc={r.returncode}）\n{out}\n')
            raise SystemExit(1)
        print(f'负对照 #{idx} 必红通过：{desc}（命中「{expect}」）')
    print(f'【负对照结束】dirty_rx {len(mutants)} 项点变异全部精准拦截')
    shutil.rmtree(OUT, ignore_errors=True)
    print(f'✓ dirty_rx_mutation_test：正控 + {len(mutants)} 项点变异全过')


if __name__ == '__main__':
    main()
