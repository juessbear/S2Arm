#!/usr/bin/env python3
# 即时存档平台接缝（runtime/src/snap_plat.h）Linux 段主机单测：逐例编译运行 snap_plat_test.c，LZ4 源码取自 prepare_deps.py 的产物
import argparse,json,os,pathlib,subprocess
root=pathlib.Path(__file__).resolve().parents[3]
CASES=['apply','apply-nothread','cond','exe','free','footprint','program-id','mem-avail','res-unit','res-swap','res-shmem-swap','bseg-subunit','bseg-oom','region','obj','alias','alias-span','region-16k','region-16k-code','region-16k-nodup','region-16k-tinycode','alias-reserve-zero','alias-private-data','alias-locked','alias-locked-roomy','alias-locked-oldkernel','alias-locked-oldkernel-roomy','alias-move-fail','alias-move-fail-taken','alias-move-fail-mid','far-none-roundtrip','far-none-reject','swap-in','probe','extent-memfd','extent-tail','nocache','clone','lz4']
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
# 链接时包一层 mremap（snap_plat_test.c __wrap_mremap）：模拟 v6.16 及以前「带 FIXED 先解目标」的顺序与挪进占位失败；realloc（__wrap_realloc）：bseg-oom 段表扩容失败。不开开关时透传
WRAP=['-Wl,--wrap=mremap,--wrap=realloc']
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
# 映射对账与重开（runtime/src/snapregions.h，D-CC27）：与 Mac 同一份单测 runtime/tests/t_snap_regions.c，这里编 Linux 段（一次读完 /proc/self/maps）
subprocess.run(flags+[str(root/'runtime/tests/t_snap_regions.c'),'-o',str(out/'t_snap_regions')],check=True)
r=subprocess.run([str(out/'t_snap_regions')],capture_output=True,text=True,timeout=30)
results.append(dict(case='regions',passed=r.returncode==0,returncode=r.returncode,stdout=r.stdout,stderr=r.stderr));print('regions','PASS' if r.returncode==0 else 'FAIL\n'+r.stdout+r.stderr)
# 存档端到端（snap_dump_e2e_test.c 真编 snapshot.c 的 dump_mem / load_mem，安卓口径）：引擎外模块大多不链（--unresolved-symbols=ignore-all，
#   这几条路径不走到）；lseek 包一层模拟背板按块查失败，open 包一层模拟页表打不开，process_vm_readv 包一层数快速比对。e2e 用例按 -I 找 snapshot.c，负对照把变异过的整份 runtime/src 排在前面
E2E=[a.cc,'-std=gnu11','-D_GNU_SOURCE','-D__ANDROID__','-DS2A_UNIT_TEST','-pthread','-w','-O1']
E2E_TAIL=INC+[f'-I{lz4}',str(pathlib.Path(__file__).with_name('snap_dump_e2e_test.c')),str(lz4/'lz4.c'),'-Wl,--wrap=lseek,--wrap=open,--wrap=process_vm_readv,--unresolved-symbols=ignore-all']
def e2e_build(srcdir,exe_):
    subprocess.run(E2E+[f'-I{srcdir}']+E2E_TAIL+[str(srcdir/'snapdel.c'),'-o',str(exe_)],check=True)
E2E_CASES=['e2e','e2e-resident','e2e-seekfail','e2e-alias','e2e-bmiss','e2e-mod-swap','e2e-mod-zeroed','e2e-mod-resfail','e2e-dup'];e2e_build(root/'runtime/src',out/'snap_dump_e2e_test')
for case in E2E_CASES:
    try:r=subprocess.run([str(out/'snap_dump_e2e_test'),case],capture_output=True,text=True,timeout=30);rc,so,se=r.returncode,r.stdout,r.stderr
    except subprocess.TimeoutExpired:rc,so,se=-1,'','超时'
    passed=rc==0;results.append(dict(case=case,passed=passed,returncode=rc,stdout=so,stderr=se))
    # 77 = 主机换不出，这一例没测到：不算过（末尾照样非 0 退出），字样与 FAIL 分开
    print(case,'PASS' if passed else '没测到（主机换不出，不算过）' if rc==77 else 'FAIL')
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
# 背板补标（snapfile.h snap_bseg_* / snapshot.c dump_mem）的变异：整份 runtime/src 拷一份改一处，按「用例: 期望红在的那一句」逐个核
#   bk-nomark      dump_mem 不调补标（12-20 前的做法：换出的共享页不存）→ e2e 红在单元 0、e2e-alias 红在单元 33（存档时不可访问的别名段）
#   bk-nomark-vec  补标查到数据区也不置位 → res-shmem-swap 与 e2e 都红
#   bk-fallback-all 按块查失败时整段按有数据 → e2e-seekfail 红在「空洞读成实页」
#   bk-list-oom-partial 段表扩容失败时回半张表（不回 -1、不打红）→ bseg-oom 红
#   bk-unit-from-seg 单元号按段起点算（不按区起点）→ bseg-subunit 红在单元 0；bk-noclip 查数据区不截到段尾 → bseg-subunit 红在相邻匿名单元 4
#   bk-nolog-seekfail / bk-nolog-bmiss 两句红的字样改掉（等于不打）→ e2e-seekfail / e2e-bmiss 红
#   bk-pgoff-is-va 文件偏移按地址算（不读 maps 的偏移）→ e2e 红在单元 0；bk-pgoff-first 各段都按第一段的偏移算 → e2e 红在单元 17（偏移 ≠ 地址的段）；两种 e2e-alias 都红在单元 33
#   mod-noforce    模块区照旧只按页表挑（12-23 前的做法）→ e2e-mod-swap 红在 .data 单元 2（变回装载初值）
#   mod-zeroskip   模块区照旧跳过零页 → e2e-mod-zeroed 红在 .data 单元 4（该是 0，变回装载初值）
#   mod-zerodup    模块区零页照样按内容去重 → e2e-mod-zeroed 红在去重页数
#   res-nolog      查驻留失败的红字样改掉（等于不打）→ e2e-mod-resfail 红
#   dup-nocmp      快速比对只认哈希、不逐字节比 → e2e-dup 红在碰撞页；dup-readok 读不满一页也当读到 → 红在不可读的源页
#   dup-nofast     不走快速比对（12-23 前的做法）→ e2e-dup 红在「没走快速比对」
BK=[('bk-nomark','snapshot.c',[('if (nbseg > 0 && snap_bseg_mark(bseg, nbseg, lo, np, pg, vec, &bst) && !bk_bad++)','if (0 && !bk_bad++)')],[('e2e','单元 0 载回后不对'),('e2e-alias','单元 33 载回后不对')]),
    ('bk-nomark-vec','snapfile.h',[('vec[u] |= SNAP_RES_PAGED_OUT | SNAP_RES_BACKING; st->nfile++;','st->nfile++;')],[('e2e','单元 0 载回后不对'),('res-shmem-swap','单元 0（写满、已换出）要存=0')]),
    ('bk-fallback-all','snapfile.h',[('if (data < 0) { if (!st->fallback++) st->err = errno; rc = -1; break; }','if (data < 0) { if (!st->fallback++) st->err = errno; rc = -1; data = 1; len = (off_t)(b - v); }')],[('e2e-seekfail','读成了实页')]),
    ('bk-list-oom-partial','snapfile.h',[('if (!t) { free(*out); *out = NULL; n = -1; break; }','if (!t) break;')],[('bseg-oom','期望 -1、空')]),
    ('bk-unit-from-seg','snapfile.h',[('for (uint64_t u = (v - lo) / pg, ue = (v + (uint64_t)len - 1 - lo) / pg;','for (uint64_t u = (v - s[j].lo) / pg, ue = (v + (uint64_t)len - 1 - s[j].lo) / pg;')],[('bseg-subunit','单元 0（---p 匿名）补标=1')]),
    ('bk-noclip','snapfile.h',[('b = s[j].hi < hi ? s[j].hi : hi;','b = hi;')],[('bseg-subunit','单元 4（相邻 ---p 匿名）补标=1')]),
    ('bk-nolog-seekfail','snapshot.c',[('背板按块查数据区失败（errno','背板按块查数据区出错（errno')],[('e2e-seekfail','「背板按块查数据区失败」的红没打')]),
    ('bk-nolog-bmiss','snapshot.c',[('映射对不上背板描述符（','映射对不上背板（')],[('e2e-bmiss','「对不上背板描述符」的红没打')]),
    ('bk-pgoff-is-va','snapfile.h',[('(off_t)(s[j].off + (v - s[j].lo))','(off_t)v')],[('e2e','单元 0 载回后不对'),('e2e-alias','单元 33 载回后不对')]),
    ('bk-pgoff-first','snapfile.h',[('(off_t)(s[j].off + (v - s[j].lo))','(off_t)(s[0].off + (v - s[0].lo))')],[('e2e','单元 17 载回后不对'),('e2e-alias','单元 33 载回后不对')]),
    ('mod-noforce','snapshot.c',[('if (ri > 0 && !noread) for','if (0) for')],[('e2e-mod-swap','模块单元 2（.data）载回后不对')]),
    ('mod-zeroskip','snapshot.c',[('if (!ri && zp) continue;','if (zp) continue;')],[('e2e-mod-zeroed','模块单元 4（.data）载回后不对')]),
    ('mod-zerodup','snapshot.c',[('if (hk && hv && !zp) {','if (hk && hv) {')],[('e2e-mod-zeroed','模块区零页进了去重')]),
    ('res-nolog','snapshot.c',[('存档：查驻留失败','存档：查驻留出错')],[('e2e-mod-resfail','「查驻留失败」的红没打')]),
    ('dup-nocmp','snapshot.c',[('same = !memcmp(dupb, pp, pg);','same = 1;')],[('e2e-dup','内容不同的页被当成重复')]),
    ('dup-readok','snap_plat.h',[('== (ssize_t)len ? 0 : -1;','== (ssize_t)len ? 0 : 0;')],[('e2e-dup','源页不可读的重复页没去重')]),
    ('dup-nofast','snapshot.c',[('!snap_plat_read(q, dupb, pg)','0')],[('e2e-dup','没走快速比对')])]
import shutil
for name,fn,pairs,runs in BK:
    d=out/f'mut-{name}';shutil.rmtree(d,ignore_errors=True);shutil.copytree(root/'runtime/src',d/'src')
    ms=(d/'src'/fn).read_text();bad=[o for o,_ in pairs if ms.count(o)!=1];ok=not bad;log=f'变异点不唯一或找不到：{bad}' if bad else ''
    if ok:
        for o,nw in pairs:ms=ms.replace(o,nw)
        (d/'src'/fn).write_text(ms);e2e_build(d/'src',d/'e2e')
        if any(not c.startswith('e2e') for c,_ in runs):
            i=flags.index('-I');mf=flags[:i]+['-I',str(d/'src')]+flags[i:]
            subprocess.run(mf+['-c',str(pathlib.Path(__file__).with_name('snap_plat_test.c')),'-o',str(d/'t.o')],check=True)
            subprocess.run(flags+WRAP+[str(d/'t.o'),str(out/'lz4.o'),str(out/'far_none.o'),str(out/'snapdel.o'),'-o',str(d/'t')],check=True)
        for case,want in runs:
            r=subprocess.run([str(d/('e2e' if case.startswith('e2e') else 't')),case],capture_output=True,text=True,timeout=30)
            hit=r.returncode>0 and r.returncode!=77 and want in r.stderr;ok=ok and hit;log+=f'[{case} rc={r.returncode}] '+r.stderr.strip()+'\n'
    results.append(dict(case='neg-'+name,passed=ok,returncode=0 if ok else 1,stdout='',stderr=log))
    print('neg-'+name,'PASS（变异被拒）' if ok else 'FAIL（变异没被抓到）');print(log.strip())
print('【负对照结束】',flush=True)
(out/'results.json').write_text(json.dumps(results,ensure_ascii=False,indent=2)+'\n')
if not all(x['passed'] for x in results):raise SystemExit(1)
