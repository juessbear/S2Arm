// 即时存档读游戏内存走只读别名（D-KNAN，0.6.13 iPhone 王国之泪：存档压缩时 SIGBUS 在一页 16 KB、当时权限 --- 的游戏别名区页上）。
//   存档冻结的是游戏线程，宿主线程照跑：写跟踪（graphics/track/track.c s2a_track_reprotect）会把「GPU 改过、还没落地」的页设成不可访问，
//   直接改原页权限（原先第一步 mprotect 加读、第二步直接读原页）就和它撞：加读之后被设回不可访问，压缩一读即崩；可读的页扫完之后也可能被设成不可访问。
//   这里给要读的那一段临时共享映射一份只读别名（vm_remap，同一物理页），从别名读：原页的权限谁改、怎么改都不影响别名，原页权限也一概不动、存完不用还原
//   （同 track.c s2a_track_copy_precise 读不可读页的做法）。别名建不出（源段最大权限没有读、地址空间不够）回 NULL，调用方放弃这次存档，不崩。
//   宿主与单测（runtime/tests/t_snap_alias.c）同一份。地址空间：只按需映射小段（扫描时一个滑动块、压缩时每段一个），不给整个窗口建别名
#ifndef S2A_SNAPALIAS_H
#define S2A_SNAPALIAS_H
#include <stdint.h>
#include <sys/mman.h>
#include "snap_plat.h"   // 建 / 放别名：snap_plat_alias_ro / snap_plat_alias_free（苹果 vm_remap，Linux mremap）

typedef struct { uintptr_t al; uint64_t lo, n; } snap_alias;

// [a, a + n) 建只读别名（a、n 按宿主页对齐）；成功回别名里 a 处的指针，失败回 NULL
static inline const uint8_t *snap_alias_map(snap_alias *s, uint64_t a, uint64_t n) {
    s->al = 0; s->lo = s->n = 0;
    const uint8_t *al = snap_plat_alias_ro(a, n); if (!al) return NULL;
    s->al = (uintptr_t)al; s->lo = a; s->n = n; return al;
}
static inline void snap_alias_unmap(snap_alias *s) { if (s->al) snap_plat_alias_free((const uint8_t *)s->al, s->n); s->al = 0; s->lo = s->n = 0; }

// 扫描用的滑动块：回 pa 那一页在别名里的指针。当前块不含它就换块：块按 blk 对齐、截在 [rlo, rhi) 里（rlo / rhi / blk 按页对齐）
static inline const uint8_t *snap_alias_at(snap_alias *s, uint64_t pa, uint64_t pg, uint64_t rlo, uint64_t rhi, uint64_t blk) {
    if (s->al && pa >= s->lo && pa + pg <= s->lo + s->n) return (const uint8_t *)s->al + (pa - s->lo);
    snap_alias_unmap(s);
    uint64_t b = pa & ~(blk - 1), e;
    if (b < rlo) b = rlo;
    e = b + blk; if (e > rhi) e = rhi; if (e < pa + pg) e = pa + pg;
    if (!snap_alias_map(s, b, e - b)) return NULL;
    return (const uint8_t *)s->al + (pa - b);
}
#endif
