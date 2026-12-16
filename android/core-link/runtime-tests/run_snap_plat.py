#!/usr/bin/env python3
# 即时存档平台接缝（runtime/src/snap_plat.h）Linux 段主机单测：逐例编译运行 snap_plat_test.c，LZ4 源码取自 prepare_deps.py 的产物
import argparse,json,os,pathlib,subprocess
root=pathlib.Path(__file__).resolve().parents[3]
CASES=['apply','apply-nothread','cond','exe','free','footprint','res-unit','res-swap','region','obj','alias','alias-span','probe','extent-memfd','extent-tail','nocache','clone','lz4']
def find_lz4():
    cands=[]
    if os.environ.get('S2A_REWRITER_DEPS'):cands.append(pathlib.Path(os.environ['S2A_REWRITER_DEPS']))
    cands+=[root/'build/rewriter-deps',pathlib.Path(os.environ.get('S2A_RUN_ROOT',str(pathlib.Path.home()/'.s2arm/run')))/'s2arm/deps/rewriter-deps']
    for c in cands:
        if (c/'lz4-4.4.5/lz4libs/lz4.c').is_file():return c/'lz4-4.4.5/lz4libs'
    print('缺 LZ4 4.4.5 源码：先跑 python3 runtime/rewriter/prepare_deps.py build/rewriter-deps');raise SystemExit(2)
p=argparse.ArgumentParser();p.add_argument('--out',type=pathlib.Path,required=True);p.add_argument('--cc',default='cc');p.add_argument('--lz4-dir',type=pathlib.Path);a=p.parse_args()
lz4=a.lz4_dir.resolve() if a.lz4_dir else find_lz4()
out=a.out.resolve();out.mkdir(parents=True,exist_ok=True)
flags=[a.cc,'-std=gnu11','-D_GNU_SOURCE','-DSNAP_PLAT_TEST','-pthread','-Wall','-Wextra','-Werror','-I',str(root/'runtime/src'),'-I',str(lz4)]
subprocess.run(flags+['-c',str(pathlib.Path(__file__).with_name('snap_plat_test.c')),'-o',str(out/'t.o')],check=True)
subprocess.run(flags+['-Wno-error','-c',str(lz4/'lz4.c'),'-o',str(out/'lz4.o')],check=True)
exe=out/'snap_plat_test';subprocess.run(flags+[str(out/'t.o'),str(out/'lz4.o'),'-o',str(exe)],check=True)
# snapshot-syntax：snapshot.c 只经 snap_plat.h 调平台，在 Linux 上要能过语法检查。只把「漏改的苹果调用」那几类错当错（gcc 其余告警照打、不算败：源码按 clang 写）
SYNTAX=[a.cc,'-std=gnu11','-D_GNU_SOURCE','-fsyntax-only','-Wno-attributes','-Werror=implicit-function-declaration','-Werror=int-conversion','-Werror=incompatible-pointer-types','-Werror=implicit-int']+ \
    [f'-I{root/d}' for d in ('runtime/include','runtime/src','platform','android/native','android/native/runtime')]+[f'-I{lz4}',str(root/'runtime/src/snapshot.c')]
results=[]
for case in CASES+['snapshot-syntax']:
    try:r=subprocess.run(SYNTAX if case=='snapshot-syntax' else [str(exe),case],capture_output=True,text=True,timeout=120 if case=='snapshot-syntax' else 10);rc,so,se=r.returncode,r.stdout,r.stderr
    except subprocess.TimeoutExpired:rc,so,se=-1,'','超时'
    if case=='snapshot-syntax' and rc==0 and se:print(se)
    passed=rc==0;results.append(dict(case=case,passed=passed,returncode=rc,stdout=so,stderr=se));print(case,'PASS' if passed else 'FAIL')
    if not passed:print(se)
(out/'results.json').write_text(json.dumps(results,ensure_ascii=False,indent=2)+'\n')
if not all(x['passed'] for x in results):raise SystemExit(1)
