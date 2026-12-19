#!/usr/bin/env python3
# 即时存档平台接缝（runtime/src/snap_plat.h）Linux 段主机单测：逐例编译运行 snap_plat_test.c，LZ4 源码取自 prepare_deps.py 的产物
import argparse,json,os,pathlib,subprocess
root=pathlib.Path(__file__).resolve().parents[3]
CASES=['apply','apply-nothread','cond','exe','free','footprint','program-id','mem-avail','res-unit','res-swap','region','obj','alias','alias-span','region-16k','region-16k-code','region-16k-nodup','region-16k-tinycode','alias-reserve-zero','alias-private-data','alias-locked','alias-locked-roomy','alias-locked-oldkernel','alias-locked-oldkernel-roomy','alias-move-fail','alias-move-fail-taken','alias-move-fail-mid','far-none-roundtrip','far-none-reject','swap-in','probe','extent-memfd','extent-tail','nocache','clone','lz4']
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
# snap_far_none.c（安卓无远端段）与 snapdel.c（目录交换）按 snapshot.c 同口径编（native.h 带 gcc 不认的属性，只压 -Wattributes，其余告警照打不算败）
INC=[f'-I{root/d}' for d in ('runtime/include','runtime/src','platform','android/native','android/native/runtime')]
EXTRA=[a.cc,'-std=gnu11','-D_GNU_SOURCE','-Wno-attributes','-Wno-format-truncation','-Wno-misleading-indentation']+INC+[f'-I{lz4}']
for src,o in (('android/native/runtime/snap_far_none.c','far_none.o'),('runtime/src/snapdel.c','snapdel.o')):
    subprocess.run(EXTRA+['-c',str(root/src),'-o',str(out/o)],check=True)
# 链接时包一层 mremap（snap_plat_test.c __wrap_mremap）：模拟 v6.16 及以前「带 FIXED 先解目标」的顺序与挪进占位失败；不开开关时透传
WRAP=['-Wl,--wrap=mremap']
exe=out/'snap_plat_test';subprocess.run(flags+WRAP+[str(out/'t.o'),str(out/'lz4.o'),str(out/'far_none.o'),str(out/'snapdel.o'),'-o',str(exe)],check=True)
# snapshot-syntax：snapshot.c 只经 snap_plat.h 调平台，在 Linux 上要能过语法检查。只把「漏改的苹果调用」那几类错当错（gcc 其余告警照打、不算败：源码按 clang 写）
SYNTAX=[a.cc,'-std=gnu11','-D_GNU_SOURCE','-fsyntax-only','-Wno-attributes','-Werror=implicit-function-declaration','-Werror=int-conversion','-Werror=incompatible-pointer-types','-Werror=implicit-int']+ \
    [f'-I{root/d}' for d in ('runtime/include','runtime/src','platform','android/native','android/native/runtime')]+[f'-I{lz4}',str(root/'runtime/src/snapshot.c')]
# weak-ref：snapshot.c 对引擎外模块（nvn_snap_save / nvn_be_drain / S2A_SnapLogSave）的引用在 ELF 上必须是弱符号（nm 的 w），不是未定义（U）——
#   weak_import 在非苹果由 snapfmt.h 定义成 weak；gcc 不认 weak_import 时引用编成强引用，目标文件里缺这几个符号就链接失败
def weak_ref():
    o=out/'snapshot.o';c=subprocess.run(EXTRA+['-c',str(root/'runtime/src/snapshot.c'),'-o',str(o)],capture_output=True,text=True)
    if c.returncode:return c.returncode,'',c.stderr
    nm=subprocess.run(['nm',str(o)],capture_output=True,text=True).stdout;kind={}
    for l in nm.splitlines():
        t=l.split()
        if len(t)>=2:kind[t[-1]]=t[-2]
    bad=[f'{n}={kind.get(n,"缺")}' for n in ('nvn_snap_save','nvn_be_drain','S2A_SnapLogSave') if kind.get(n)!='w']
    return (1 if bad else 0),'',('期望 w（弱引用），实：'+' '.join(bad)) if bad else ''
results=[]
for case in CASES+['snapshot-syntax','weak-ref']:
    if case=='weak-ref':rc,so,se=weak_ref()
    else:
      try:r=subprocess.run(SYNTAX if case=='snapshot-syntax' else [str(exe),case],capture_output=True,text=True,timeout=120 if case=='snapshot-syntax' else 10);rc,so,se=r.returncode,r.stdout,r.stderr
      except subprocess.TimeoutExpired:rc,so,se=-1,'','超时'
    if case=='snapshot-syntax' and rc==0 and se:print(se)
    passed=rc==0;results.append(dict(case=case,passed=passed,returncode=rc,stdout=so,stderr=se));print(case,'PASS' if passed else 'FAIL')
    if not passed:print(se)
# 负对照：snap_plat_alias_ro 的变异各编一份 snap_plat.h（-I 排在 runtime/src 前），指定用例必须红在期望的那一句上（一种变异可改几处）：
#   前三种是私有段按拷贝建别名（alias 用例）；alias-noeagain 去掉「mremap 回 EAGAIN 改走拷贝」（alias-locked 用例，被 mlock 的共享段）；
#   alias-onestep 退回 5ed94ecac 的单次带 FIXED（旧内核顺序下 alias-locked-oldkernel 红在 errno 12）；
#   alias-move-unmap 挪进失败时不补空洞、整块照解（别的线程占走空洞的映射被解掉）；alias-move-leak 挪进失败不解副本；
#   alias-move-keepleak 绕开被占走的那段时连头尾也不解（中段失败的 alias-move-fail-mid）
MUTS=[('alias-nocopy','process_vm_readv(getpid(), &lv, 1, &rv, 1, 0)','((void)lv, (void)rv, (ssize_t)len)','别名与原页不等','alias'),
      ('alias-writable','if (ok && !mprotect(dst, (size_t)n, PROT_READ))','if (ok && !mprotect(dst, (size_t)n, PROT_READ | PROT_WRITE))','期望 1（只读）','alias'),
      ('alias-einval','if (strcmp(perm, "---p") || ino) {','if (strcmp(perm, "---p") || ino) { ok = 0; step = SNAP_ALIAS_PRIVATE; break; } if (0) {','建别名失败 步骤「私有段','alias'),
      ('alias-noeagain','if (er != EAGAIN) {','if (1) {','锁住段建别名失败 步骤「mremap」errno 11','alias-locked'),
      ('alias-onestep',[('void *t = mremap((void *)(uintptr_t)at, 0, len, MREMAP_MAYMOVE);','void *t = mremap((void *)(uintptr_t)at, 0, len, MREMAP_MAYMOVE | MREMAP_FIXED, d);'),
                        ('} else if (mremap(t, len, len, MREMAP_MAYMOVE | MREMAP_FIXED, d) == MAP_FAILED) {','} else if (0) {')],None,'步骤「锁页段改拷贝（mremap 回 EAGAIN）」errno 12','alias-locked-oldkernel'),
      ('alias-move-unmap','if (r != d) {','if (0) {','被解掉了','alias-move-fail-taken'),
      ('alias-move-leak','er = errno; munmap(t, len); ok = 0;','er = errno; ok = 0;','没解掉（泄漏）','alias-move-fail'),
      ('alias-move-keepleak','if (keep_n) { munmap(dst, (size_t)(keep - dst)); munmap(keep + keep_n, (size_t)(dst + n - (keep + keep_n))); }','if (keep_n) { (void)keep; }','头段','alias-move-fail-mid')]
src=(root/'runtime/src/snap_plat.h').read_text()
print('【负对照开始】',flush=True)
for name,old,new,want,case in MUTS:
    d=out/f'mut-{name}';d.mkdir(exist_ok=True)
    pairs=old if isinstance(old,list) else [(old,new)];bad=[o for o,_ in pairs if src.count(o)!=1]
    if bad:rc,so,se=-2,'',f'变异点不唯一或找不到：{bad}'
    else:
        ms=src
        for o,nw in pairs:ms=ms.replace(o,nw)
        (d/'snap_plat.h').write_text(ms)
        i=flags.index('-I');mf=flags[:i]+['-I',str(d)]+flags[i:]
        subprocess.run(mf+['-c',str(pathlib.Path(__file__).with_name('snap_plat_test.c')),'-o',str(d/'t.o')],check=True)
        subprocess.run(flags+WRAP+[str(d/'t.o'),str(out/'lz4.o'),str(out/'far_none.o'),str(out/'snapdel.o'),'-o',str(d/'t')],check=True)
        r=subprocess.run([str(d/'t'),case],capture_output=True,text=True,timeout=10);rc,so,se=r.returncode,r.stdout,r.stderr
    passed=rc>0 and want in se;results.append(dict(case='neg-'+name,passed=passed,returncode=rc,stdout=so,stderr=se))
    print('neg-'+name,'PASS（变异被拒）' if passed else 'FAIL（变异没被抓到）');print(se.strip())
print('【负对照结束】',flush=True)
(out/'results.json').write_text(json.dumps(results,ensure_ascii=False,indent=2)+'\n')
if not all(x['passed'] for x in results):raise SystemExit(1)
