#!/usr/bin/env python3
"""即时存档贴图地址表载回（rp_entry.c rp_snap_texaddr_load）的点变异：载回判据与存档端相同（s2a_mem_mapped + 序号），
不要求贴图对象在游戏窗口 [wb, wb + ws) 里。安卓模块区（.data / .bss 里的静态贴图对象）在窗口外，把窗口判据加回去恢复后表里永久少这几条。
变异体在 build/ 下的副本里重编 t_nvn_replay，snap-texaddr-module / t_snap_texaddr 必须红在指定的断言上；源码树不动。

用法：python3 snap_texaddr_mutation_test.py
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); from mut_red import red_exit   # noqa: E402

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
import cc_cache  # noqa: E402  同一局各变异测试共享不变源的目标文件（tools/cc_cache.py，S2A_CC_CACHE_DIR）
OUT = ROOT / 'build/snap-texaddr-mutations'
OUT.mkdir(parents=True, exist_ok=True)
CC = os.environ.get('CC', 'cc')
TARGET = 'graphics/nvn/replay/rp_entry.c'

# 变异：把窗口判据加回恢复端（修前的写法）
WIN_OLD = '        const int mapped = s2a_mem_mapped(a, sizeof(tex_t));   // 没映射 / 不可访问的页：先查再读'
WIN_NEW = ('        const int in = ws >= sizeof(tex_t) && a >= wb && a - wb <= ws - sizeof(tex_t);\n'
           '        const int mapped = in && s2a_mem_mapped(a, sizeof(tex_t));')
mutations = [
    ('恢复端加回窗口判据（模块区对象被丢）', [(WIN_OLD, WIN_NEW)], 'rp_snap_texaddr_load(f, wb, ws) == 2'),
    ('恢复端加回窗口判据（模块区对象不登记，再存少一条）', [(WIN_OLD, WIN_NEW)], 'fread(&n, 8, 1, g) == 1 && n == 2'),
    ('恢复端不查序号（序号对不上也登记）', [('((const tex_t *)(uintptr_t)a)->serial == rec[0];', '((const tex_t *)(uintptr_t)a)->serial == rec[0] || 1;')],
     'rp_snap_texaddr_load(f, wb, ws) == 1 && g_red_lines == red0 + 1'),
]
others = ['graphics/nvn/tests/t_nvn_replay.c', 'graphics/nvn/tests/nvn_clear_view_unused.c',
          *('graphics/nvn/replay/' + x for x in ('rp_exec.c', 'rp_split.c', 'rp_copy_t2b.c', 'rp_clear_tex.c', 'rp_draw_tex.c', 'rp_state.c', 'rp_res.c', 'rp_buf.c', 'rp_draw.c', 'rp_pass.c', 'rp_present.c', 'nvn_unimpl.c')),
          'graphics/nvn/gfx/nvn/nvn_tex.c', 'graphics/nvn/gfx/tex/nvn_deswizzle.c']
flags = ['-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-parameter', '-std=c11', '-D_DEFAULT_SOURCE', '-DS2A_TEST_TS_ALLOC', '-DS2A_GPU_LAND_TEST', '-DS2A_TEST_TREG_SCRUB',
         *('-I' + str(ROOT / x) for x in ('.', 'graphics/nvn/gfx/nvn', 'graphics/nvn/gfx/nvn/include', 'graphics/nvn/gfx/tex', 'graphics/nvn/replay'))]
link = subprocess.run([sys.executable, str(ROOT / 'tools/weak_link_decl.py'), 'flags', 'replay'], check=True, capture_output=True, text=True).stdout.split() if sys.platform == 'darwin' else []
objs = []


def run(name, code):
    d = OUT / name
    shutil.rmtree(d, ignore_errors=True); d.mkdir(parents=True)
    src = d / 'rp_entry.c'; src.write_text(code, encoding='utf-8')
    o = d / 'rp_entry.o'
    cc_cache.run([CC, *flags, *(['-Werror'] if name == 'positive' else ['-w']), '-c', str(src), '-o', str(o)], check=True, cwd=ROOT)
    exe = d / 't'
    cc_cache.run([CC, *objs, str(o), *link, '-lm', '-lpthread', '-o', str(exe)], check=True, cwd=ROOT)
    return subprocess.run([str(exe), str(ROOT / 'docs/直连_Vulkan回放接线表.tsv')], capture_output=True, text=True, cwd=ROOT, timeout=180)


def main():
    for x in others:
        o = OUT / ('obj_%s.o' % Path(x).stem)
        cc_cache.run([CC, *flags, '-Werror', '-c', str(ROOT / x), '-o', str(o)], check=True, cwd=ROOT)
        objs.append(str(o))
    base = (ROOT / TARGET).read_text(encoding='utf-8')
    pos = run('positive', base)
    if pos.returncode:
        red_exit('正对照没过', pos)
    print('正对照：', [l for l in pos.stdout.splitlines() if '项检查' in l][-1:], flush=True)
    print('【负对照开始】', flush=True)
    for i, (name, edits, want) in enumerate(mutations):
        code = base
        for old, new in edits:
            assert code.count(old) == 1, (name, '变异锚点', old[:60])
            code = code.replace(old, new)
        r = run('m%d' % i, code)
        out = r.stdout + r.stderr
        if r.returncode == 0:
            raise SystemExit(name + '：变异体居然通过了')
        if want not in out:
            reds = [l for l in out.splitlines() if '【红】' in l]
            raise SystemExit('%s：红在别处，期望含 %r\n%s' % (name, want, '\n'.join(reds[:6])))
        print('  %s：已拦住（红在「%s」）' % (name, want), flush=True)
    print('【负对照结束】', flush=True)
    print("PASS: 贴图地址表载回判据共 %d 个变异体全部被单测拦住" % len(mutations))


main()
