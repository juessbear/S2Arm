// 安卓即时存档的虚拟池存取（graphics/nvn/gfx/nvn/hle_nvn.c s2a_hle_vpool_save / load / alias_replay）。
//   hle_nvn.c 真编真链（-D__ANDROID__，其余符号 --unresolved-symbols=ignore-all 放过）；NVN 函数是 static，一律经 h_nvnBootstrapLoader 按名字取。
//   回放核、背板、虚拟池区由本文件给强定义（替身）：别名区间表按 4 KB 页记，背板按 4 KB 页计 ref，池表记 nvn_be_pool_add / del。
//   物理池是 MAP_SHARED|MAP_ANONYMOUS（vm_remap 在宿主上走 mremap(old_size=0)，私有页别名不上）。T_PAGE16=1：getpagesize 回 16384，模拟 16 KB 宿主页。
//   用法：snap_vpool_test <用例>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

int s2a_hle_vpool_save(FILE *f) __attribute__((weak));
int s2a_hle_vpool_load(FILE *f) __attribute__((weak));
int s2a_hle_vpool_alias_replay(void) __attribute__((weak));
void *h_nvnBootstrapLoader(const char *name);
int nvn_host_readable(uint64_t a, uint64_t n);
int nvn_sparse_shadow(uint64_t a, uint64_t n, uint64_t want);

#define FAIL(...) do { fprintf(stderr, "FAIL " __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)
#define CHECK(c, ...) do { if (!(c)) FAIL(__VA_ARGS__); } while (0)

// ---- 宿主页 ----
int getpagesize(void) { static long p; if (!p) { const char *e = getenv("T_PAGE16"); p = e && *e == '1' ? 16384 : sysconf(_SC_PAGESIZE); } return (int)p; }
size_t plat_page_size(void) { return (size_t)getpagesize(); }

// ---- 虚拟池区：1 GB 不可访问保留，按 16 KB 切 ----
enum { AR_LEN = 1 << 30 };
static uint8_t *g_ar; static uint64_t g_ar_used;
static void ar_init(void) {
    if (g_ar) return;
    uint8_t *m = mmap(NULL, AR_LEN + 0x4000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) FAIL("虚拟池区保留失败");
    g_ar = (uint8_t *)(((uintptr_t)m + 0x3FFF) & ~(uintptr_t)0x3FFF);
}
void *s2a_vp_arena_map(uint64_t len) {
    const char *e = getenv("T_NO_ARENA"); if (e && *e == '1') return NULL;
    ar_init(); len = (len + 0x3FFF) & ~0x3FFFull; if (g_ar_used + len > AR_LEN) return NULL;
    void *a = g_ar + g_ar_used; g_ar_used += len; return a;
}
int s2a_vp_arena_has(const void *p, uint64_t n) { ar_init(); return (const uint8_t *)p >= g_ar && (const uint8_t *)p + n <= g_ar + AR_LEN; }

// ---- 背板：[g_bk, g_bk + g_bkn) 里逐 4 KB 页计数 ----
static uint8_t *g_bk; static uint64_t g_bkn; static int g_ref[64];
int s2a_mem_backing_alias_ref(uint64_t src, uint64_t n) {
    uint64_t b = (uint64_t)(uintptr_t)g_bk;
    if (!g_bkn || src < b || src + n > b + g_bkn) return 0;
    for (uint64_t o = 0; o < n; o += 0x1000) g_ref[(src - b + o) >> 12]++;
    return 1;
}
void s2a_mem_backing_alias_unref(uint64_t src, uint64_t n) {
    uint64_t b = (uint64_t)(uintptr_t)g_bk;
    if (!g_bkn || src < b || src + n > b + g_bkn) { fprintf(stderr, "FAIL 背板外 unref %#llx+%#llx\n", (unsigned long long)src, (unsigned long long)n); abort(); }
    for (uint64_t o = 0; o < n; o += 0x1000) if (g_ref[(src - b + o) >> 12]-- <= 0) { fprintf(stderr, "FAIL 背板引用下溢 %#llx\n", (unsigned long long)(src + o)); abort(); }
}

// ---- 回放核池表：nvn_be_pool_add / del ----
static struct { const uint8_t *mem; uint64_t size; } g_pool[64]; static int g_npool, g_pool_adds;
void nvn_be_pool_add(const void *mem, uint64_t size) { g_pool_adds++; if (g_npool < 64) { g_pool[g_npool].mem = mem; g_pool[g_npool++].size = size; } }
void nvn_be_pool_del(const void *mem) { for (int i = 0; i < g_npool; i++) if (g_pool[i].mem == mem) { g_pool[i] = g_pool[--g_npool]; return; } }
// 游戏的池按池对象登记 / 注销（hle_nvn.c nvnMemoryPoolInitialize / Finalize）；只记起点，注销多记一次对象
static const void *g_del_own;
void nvn_be_pool_add_obj(const void *own, const void *mem, uint64_t size) { (void)own; nvn_be_pool_add(mem, size); }
void nvn_be_pool_del_obj(const void *own, const void *mem) { g_del_own = own; nvn_be_pool_del(mem); }
static int pool_hit(uint64_t a, uint64_t n) {   // 整段落在一个登记过、又不在虚拟池区里的池里（同 rp_pool_find）
    for (int i = 0; i < g_npool; i++) { uint64_t m = (uint64_t)(uintptr_t)g_pool[i].mem;
        if (!s2a_vp_arena_has(g_pool[i].mem, 1) && a >= m && a + n <= m + g_pool[i].size) return 1; }
    return 0;
}
int rp_pool_find(uint64_t addr, uint64_t len, const uint8_t **mem, uint64_t *size) { (void)mem; (void)size; return pool_hit(addr, len); }

// ---- 回放缓冲别名：按 4 KB 页记 va → pa；调用另记一份 ----
enum { AM_N = 8192 };
static struct am { uint64_t va, pa; } g_am[AM_N]; static int g_nam;
static struct { uint64_t at, len, phys; int ok; } g_call[256]; static int g_ncall;
int rp_buf_alias_set(uint64_t at, uint64_t len, uint64_t phys) {
    int ok = !phys || pool_hit(phys, len);
    if (g_ncall < 256) { g_call[g_ncall].at = at; g_call[g_ncall].len = len; g_call[g_ncall].phys = phys; g_call[g_ncall].ok = ok; } g_ncall++;
    if (!ok) return 0;
    int j = 0; for (int i = 0; i < g_nam; i++) if (g_am[i].va < at || g_am[i].va >= at + len) g_am[j++] = g_am[i];
    g_nam = j;
    if (phys) for (uint64_t o = 0; o < len; o += 0x1000) { if (g_nam == AM_N) FAIL("别名替身表满"); g_am[g_nam++] = (struct am){at + o, phys + o}; }
    return 1;
}

// ---- 其余前端依赖：空实现 ----
void nvn_be_alias_drop_pool(const void *p) { (void)p; }
void nvn_dirty_protect(const void *a, size_t n) { (void)a; (void)n; }
uint64_t nvn_dirty_now(void) { return 1; }
int nvn_dirty_since(const void *a, size_t n, uint64_t s) { (void)a; (void)n; (void)s; return 0; }
void nvn_dirty_add_range(const void *m, size_t n) { (void)m; (void)n; }
void nvn_dirty_remove_range(const void *m) { (void)m; }
void nvn_dirty_add_range_obj(const void *o, const void *m, size_t n) { (void)o; (void)m; (void)n; }
void nvn_dirty_remove_range_obj(const void *o, const void *m) { (void)o; (void)m; }
int nvn_be_xq_fence(const void *q, void *s) { (void)q; (void)s; return 0; }
void nvn_be_xq_sync_forget(const void *s) { (void)s; }
uint64_t nvn_be_queue_fence(const void *q) { (void)q; return 77; }
int hle_snap_save(FILE *f); int hle_snap_restore(FILE *f);
void s2a_mem_lockorder_vp_enter(void) {}
int nvn2_on(void) { return 0; }
void nvn2_vi_frames_register(uint64_t (*f)(void)) { (void)f; }   // hle_nvn.c 的构造函数调它

// ---- NVN（按名字取） ----
typedef struct { void *phys; int64_t poff, voff; uint64_t size; int32_t storage_class, pad; } map_req;
struct pool_hd { uint32_t magic, flags; uint8_t *mem; uint64_t size; };
static void (*f_defaults)(void *), (*f_flags)(void *, int), (*f_storage)(void *, void *, size_t), (*f_fin)(void *);
static uint8_t (*f_init)(void *, void *), (*f_mapv)(void *, int, const void *);
static _Alignas(16) uint8_t g_bld[256], g_vp[256], g_p1[256], g_p2[256];
static uint8_t *P1, *P2;
enum { VSIZE = 1 << 20, PSIZE = 0x10000 };
static uint8_t *vbase(void) { return ((struct pool_hd *)g_vp)->mem; }
static void pool_init(void *obj, void *mem, uint64_t size, int flags) {
    f_defaults(g_bld); f_flags(g_bld, flags); f_storage(g_bld, mem, size);
    CHECK(f_init(obj, g_bld), "MemoryPoolInitialize 回了 0");
}
static void vmap(uint8_t *phys, int64_t poff, int64_t voff, uint64_t size) {
    void *o = phys == P1 ? (void *)g_p1 : phys == P2 ? (void *)g_p2 : NULL;
    map_req r = {o, poff, voff, size, 0, 0};
    CHECK(f_mapv(g_vp, 1, &r), "MapVirtual %#llx+%#llx 回了 0", (unsigned long long)voff, (unsigned long long)size);
}
static uint8_t *shared(size_t n) {
    uint8_t *m = mmap(NULL, n + 0x4000, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) FAIL("物理池 mmap 失败");
    return (uint8_t *)(((uintptr_t)m + 0x3FFF) & ~(uintptr_t)0x3FFF);
}

// 页表模型（测试自己按请求记）：虚拟池每个 4 KB 背后的物理页，NULL 没映射
static const uint8_t *g_model[VSIZE >> 12];
static void mmodel(uint8_t *phys, uint64_t poff, uint64_t voff, uint64_t size) { for (uint64_t o = 0; o < size; o += 0x1000) g_model[(voff + o) >> 12] = phys ? phys + poff + o : NULL; }
static void req(uint8_t *phys, uint64_t poff, uint64_t voff, uint64_t size) { vmap(phys, (int64_t)poff, (int64_t)voff, size); mmodel(phys, poff, voff, size); }
// [lo, hi) 里每个 4 KB 等于模型（没映射的为 0）
static void content(uint64_t lo, uint64_t hi, const char *what) {
    static const uint8_t zero[0x1000];
    for (uint64_t o = lo; o < hi; o += 0x1000) { const uint8_t *e = g_model[o >> 12] ? g_model[o >> 12] : zero;
        CHECK(!memcmp(vbase() + o, e, 0x1000), "%s：虚拟池偏移 %#llx 的 4 KB 不等于页表（%s）", what, (unsigned long long)o, g_model[o >> 12] ? "物理页" : "零"); }
}

// 存档前后要相同的状态
static const uint64_t PROBE[] = {0, 0x8000, 0xFFF8, 0x10000, 0x14000, 0x15000, 0x20000, 0x27FF8, 0x28000, 0xFFFF8};
enum { NPROBE = sizeof PROBE / sizeof *PROBE };
struct st { int nam; struct am am[AM_N]; int ref[64]; int rd[NPROBE]; };
static int am_cmp(const void *a, const void *b) { const struct am *x = a, *y = b; return x->va < y->va ? -1 : x->va > y->va; }
static void take(struct st *s) {
    s->nam = g_nam; memcpy(s->am, g_am, sizeof g_am); qsort(s->am, (size_t)s->nam, sizeof *s->am, am_cmp);
    memcpy(s->ref, g_ref, sizeof g_ref);
    for (int i = 0; i < NPROBE; i++) s->rd[i] = nvn_host_readable((uint64_t)(uintptr_t)vbase() + PROBE[i], 8);
}
static void same(const struct st *a, const struct st *b) {
    CHECK(a->nam == b->nam, "回放缓冲别名页数 %d → %d", a->nam, b->nam);
    for (int i = 0; i < a->nam; i++) CHECK(a->am[i].va == b->am[i].va && a->am[i].pa == b->am[i].pa, "回放缓冲别名第 %d 页 %#llx→%#llx 变成 %#llx→%#llx", i,
                                          (unsigned long long)a->am[i].va, (unsigned long long)a->am[i].pa, (unsigned long long)b->am[i].va, (unsigned long long)b->am[i].pa);
    for (int i = 0; i < 64; i++) CHECK(a->ref[i] == b->ref[i], "背板第 %d 页 ref %d → %d", i, a->ref[i], b->ref[i]);
    for (int i = 0; i < NPROBE; i++) CHECK(a->rd[i] == b->rd[i], "nvn_host_readable(基址 + %#llx) %d → %d", (unsigned long long)PROBE[i], a->rd[i], b->rd[i]);
}

static FILE *save(int want) {
    FILE *f = tmpfile(); CHECK(f, "tmpfile");
    int n = s2a_hle_vpool_save(f); fflush(f);
    CHECK(n == want, "s2a_hle_vpool_save 回 %d，期望 %d", n, want);
    return f;
}
static long flen(FILE *f) { struct stat sb; fflush(f); return fstat(fileno(f), &sb) ? -1 : (long)sb.st_size; }
static _Alignas(16) uint8_t g_vp_saved[256];
static void sim_load(void) {   // 模拟 load_mem：池对象字节存档时什么样，恢复时还是什么样；本局的虚拟池先收尾
    memcpy(g_vp_saved, g_vp, sizeof g_vp); f_fin(g_vp); memcpy(g_vp, g_vp_saved, sizeof g_vp);
    g_ncall = 0; g_pool_adds = 0;
}

// 游戏内存映射表替身：只认测试放池对象的静态缓冲（g_vp / g_p1 / g_p2），其余回 0
int s2a_mem_mapped(uint64_t addr, uint64_t size) {
    const void *b[] = {g_vp, g_p1, g_p2};
    for (unsigned i = 0; i < 3; i++) { uint64_t lo = (uint64_t)(uintptr_t)b[i]; if (addr >= lo && size <= 256 && addr - lo <= 256 - size) return 1; }
    return 0;
}

enum { C_RT, C_ADJ, C_UNB, C_16K, C_SHOUT };
static void setup(int c) {
    pool_init(g_vp, NULL, c == C_SHOUT ? 0x12000 : VSIZE, 0x200);   // C_SHOUT：池大小 4 KB 对齐、16 KB 不对齐
    CHECK(vbase(), "虚拟池没有地址段");
    uint8_t *m = shared(c == C_ADJ ? 2 * PSIZE : 4 * PSIZE);
    P1 = m; P2 = c == C_ADJ ? m + PSIZE : m + 2 * PSIZE;   // 相邻用例：同一段 mmap 相邻切出；其余：中间隔 64 KB
    for (uint64_t i = 0; i < PSIZE; i += 4) { *(uint32_t *)(P1 + i) = 0x11000000u | (uint32_t)i; *(uint32_t *)(P2 + i) = 0x22000000u | (uint32_t)i; }
    pool_init(g_p1, P1, PSIZE, 0x9); pool_init(g_p2, P2, PSIZE, 0x9);
    g_bk = P1; g_bkn = PSIZE;
    if (c == C_RT) { req(P1, 0, 0, 0x10000); req(P2, 0x4000, 0x20000, 0x8000); req(P1, 0x8000, 0x4000, 0x4000); }   // 第三个请求盖在第一个中间
    if (c == C_ADJ) { req(P1, 0, 0, PSIZE); req(P2, 0, PSIZE, PSIZE); }
    if (c == C_UNB) req(P2, 0, 0, 0x8000);
    if (c == C_SHOUT) {
        req(P1, 0x1000, 0xC000, 0x5000);     // 4 KB 对齐、16 KB 不对齐：只进页表，宿主页 0xC000 / 0x10000 都没有别名
        CHECK(nvn_sparse_shadow((uint64_t)(uintptr_t)vbase() + 0xC000, 8, 0x8000), "nvn_sparse_shadow 没把宿主页 0xC000 做成副本");   // vsh_cover 的 hi 夹到池长 0x12000，循环越过 hi 没收口 run
    }
    if (c == C_16K) {
        req(P1, 0, 0, 0x10000);              // 整页别名 [0, 64 KB)
        req(P2, 0x1000, 0x9000, 0x2000);     // 4 KB 对齐、16 KB 不对齐，落在别名段里：宿主页 0x8000 当即成副本
        req(NULL, 0, 0xB000, 0x1000);        // 副本页里撤一个 4 KB
        req(P2, 0x5000, 0x15000, 0x1000);    // 不在任何 run 里的宿主页 0x14000：只进页表
        CHECK(nvn_host_readable((uint64_t)(uintptr_t)vbase() + 0x15000, 16), "nvn_host_readable 没把宿主页 0x14000 做成副本");
    }
}
static FILE *roundtrip(int c, struct st *before) {
    setup(c); take(before);
    FILE *f = save(1); rewind(f);
    sim_load();
    int n = s2a_hle_vpool_load(f); CHECK(n == 1, "s2a_hle_vpool_load 回 %d，期望 1", n);
    int b = s2a_hle_vpool_alias_replay(); CHECK(b == 0, "s2a_hle_vpool_alias_replay 回 %d，期望 0", b);
    CHECK(g_pool_adds == 0, "载回 / 别名重放期间 nvn_be_pool_add 调了 %d 次（池表由 gfx_rp.bin 载回）", g_pool_adds);
    for (int i = 0; i < g_ncall && i < 256; i++) CHECK(g_call[i].ok, "rp_buf_alias_set(%#llx, %#llx, %#llx) 的物理段不在一个池里", (unsigned long long)g_call[i].at, (unsigned long long)g_call[i].len, (unsigned long long)g_call[i].phys);
    return f;
}
static int maps_perm(uint64_t a, char *perm) {   // /proc/self/maps 里含 a 的那一行的权限
    FILE *m = fopen("/proc/self/maps", "r"); char l[512]; int hit = 0;
    while (m && fgets(l, sizeof l, m)) { unsigned long long lo, hi; char p[8];
        if (sscanf(l, "%llx-%llx %7s", &lo, &hi, p) == 3 && a >= lo && a < hi) { strcpy(perm, p); hit = 1; break; } }
    if (m) fclose(m); return hit;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    if (!s2a_hle_vpool_save) FAIL("缺 s2a_hle_vpool_save");
    if (!s2a_hle_vpool_load) FAIL("缺 s2a_hle_vpool_load");
    if (!s2a_hle_vpool_alias_replay) FAIL("缺 s2a_hle_vpool_alias_replay");
#define GET(v, n) do { *(void **)&v = h_nvnBootstrapLoader(n); CHECK(v, "取不到 %s", n); } while (0)
    GET(f_defaults, "nvnMemoryPoolBuilderSetDefaults"); GET(f_flags, "nvnMemoryPoolBuilderSetFlags"); GET(f_storage, "nvnMemoryPoolBuilderSetStorage");
    GET(f_init, "nvnMemoryPoolInitialize"); GET(f_mapv, "nvnMemoryPoolMapVirtual"); GET(f_fin, "nvnMemoryPoolFinalize");
    const char *c = argv[1]; struct st *a = calloc(1, sizeof *a), *b = calloc(1, sizeof *b);
    if (!strcmp(c, "vpool-roundtrip") || !strcmp(c, "vpool-finalize-after-load")) {
        roundtrip(C_RT, a); take(b); same(a, b);
        content(0, 0x10000, "恢复后"); content(0x20000, 0x28000, "恢复后");
        P2[0x4000] = 0xAB; P1[0x10] = 0xCD;
        CHECK(vbase()[0x20000] == 0xAB, "写物理池 P2 后虚拟池地址看不到");
        CHECK(vbase()[0x10] == 0xCD, "写物理池 P1 后虚拟池地址看不到");
        if (!strcmp(c, "vpool-finalize-after-load")) {
            f_fin(g_vp);
            for (int i = 0; i < 64; i++) CHECK(g_ref[i] == 0, "收尾载回的虚拟池后背板第 %d 页 ref 还是 %d", i, g_ref[i]);
        }
        return 0;
    }
    if (!strcmp(c, "vpool-roundtrip-adjacent-pools")) {
        roundtrip(C_ADJ, a); take(b); same(a, b); content(0, 2 * PSIZE, "恢复后");
        return 0;
    }
    if (!strcmp(c, "vpool-roundtrip-unbacked")) {
        roundtrip(C_UNB, a); take(b); same(a, b); content(0, 0x8000, "恢复后");
        for (int i = 0; i < 64; i++) CHECK(g_ref[i] == 0, "源不在背板里却记了 ref（第 %d 页 %d）", i, g_ref[i]);
        int hit = 0; for (int i = 0; i < g_ncall && i < 256; i++) hit |= g_call[i].phys == (uint64_t)(uintptr_t)P2 && g_call[i].at == (uint64_t)(uintptr_t)vbase() && g_call[i].len == 0x8000;
        CHECK(hit, "源不在背板里时没有登记回放缓冲别名");
        return 0;
    }
    if (!strcmp(c, "vpool-roundtrip-16k")) {
        CHECK(getpagesize() == 16384, "没设 T_PAGE16=1");
        roundtrip(C_16K, a); take(b); same(a, b);
        content(0, 0x10000, "恢复后"); content(0x14000, 0x18000, "恢复后副本页");
        for (int i = 0; i < g_ncall && i < 256; i++) { uint64_t lo = g_call[i].at - (uint64_t)(uintptr_t)vbase(), hi = lo + g_call[i].len;
            if (!g_call[i].phys) continue;
            CHECK(hi <= 0x8000 || lo >= 0xC000, "别名段 %#llx..%#llx 盖住了副本页 0x8000", (unsigned long long)lo, (unsigned long long)hi);
            CHECK(hi <= 0x14000 || lo >= 0x18000, "别名段 %#llx..%#llx 盖住了副本页 0x14000", (unsigned long long)lo, (unsigned long long)hi); }
        char p[8] = "";
        CHECK(maps_perm((uint64_t)(uintptr_t)vbase() + 0x10000, p) && !strcmp(p, "---p"), "不在任何 run 里的宿主页 0x10000 权限是 %s，期望 ---p", p);
        return 0;
    }
    if (!strcmp(c, "live-objects")) {   // 活着的池 / 同步对象两张宿主表随 gfx_hle.bin 走：恢复后同步对象照样能发布栅栏，池对象重建认得出旧登记
        static _Alignas(16) uint8_t sy[256], sy0[256]; uint8_t (*s_init)(void *, void *); void (*s_fin)(void *), (*q_fence)(void *, void *, int, int);
        GET(s_init, "nvnSyncInitialize"); GET(s_fin, "nvnSyncFinalize"); GET(q_fence, "nvnQueueFenceSync");
        P1 = shared(PSIZE); pool_init(g_p1, P1, PSIZE, 0x9); CHECK(s_init(sy, NULL), "SyncInitialize 回了 0");
        FILE *f = tmpfile(); CHECK(f && !hle_snap_save(f), "hle_snap_save 失败"); rewind(f);
        uint8_t p0[256]; memcpy(p0, g_p1, 256); memcpy(sy0, sy, 256);
        f_fin(g_p1); s_fin(sy); memcpy(g_p1, p0, 256); memcpy(sy, sy0, 256);   // 模拟新进程：宿主表空、对象字节照存档时
        q_fence(NULL, sy, 0, 0); CHECK(!memcmp(sy, sy0, 256), "表里没有的同步对象也被写了");
        CHECK(!hle_snap_restore(f), "hle_snap_restore 失败");
        q_fence(NULL, sy, 0, 0); CHECK(memcmp(sy, sy0, 256), "恢复后对存档前建的同步对象发布栅栏被拦下");
        g_del_own = NULL; pool_init(g_p1, P1, PSIZE, 0x9); CHECK(g_del_own == g_p1, "恢复后同一池对象重建，旧登记没按对象注销");
        return 0;
    }
    if (!strncmp(c, "hle-bad-", 8)) {   // 坏 gfx_hle.bin：个数 / 下标从文件读出，损坏时回 -1、不越界；先核没改过的照常恢复
        FILE *f = tmpfile(); CHECK(f && !hle_snap_save(f), "hle_snap_save 失败"); rewind(f); CHECK(!hle_snap_restore(f), "没改过的恢复失败");
        // 表全空时文件尾的排布（hle_snap_save）：…、后填贴图个数 u64、各档空闲块 13 × 8、块数 i32、各档正在切的块号 13 × 4、录制数 4、三张句柄表 3 × 4、活对象表 16
        long tail = flen(f) - 16 - 12 - 4, carving = tail - 13 * 4, nch = carving - 4, nft = nch - 13 * 8 - 8; int32_t neg = -1, five = 5; uint64_t wrap = 1ull << 61;
        const char *w = c + 8; int ok = !strcmp(w, "texpool") ? pwrite(fileno(f), &neg, 4, 4) == 4 : !strcmp(w, "samppool") ? pwrite(fileno(f), &neg, 4, 8) == 4 : !strcmp(w, "chunks") ? pwrite(fileno(f), &neg, 4, nch) == 4
            : !strcmp(w, "carving") ? pwrite(fileno(f), &five, 4, carving) == 4 : !strcmp(w, "filltex") ? pwrite(fileno(f), &wrap, 8, nft) == 8 : 0;
        CHECK(ok, "认不得用例 %s", c); rewind(f);
        int rc = hle_snap_restore(f); CHECK(rc == -1, "%s：期望 -1 → 实 %d", c, rc);
        return 0;
    }
    if (!strcmp(c, "vpool-save-phys-gone")) {
        setup(C_RT); f_fin(g_p1);
        FILE *f = save(-1); CHECK(flen(f) == 0, "存档失败却写了 %ld 字节", flen(f));
        return 0;
    }
    if (!strcmp(c, "vpool-save-sh-outside-run")) {
        CHECK(getpagesize() == 16384, "没设 T_PAGE16=1");
        setup(C_SHOUT); FILE *f = save(-1); CHECK(flen(f) == 0, "存档失败却写了 %ld 字节", flen(f));
        return 0;
    }
    if (!strcmp(c, "vpool-save-pool-mismatch")) {
        setup(C_RT); struct pool_hd *o = (struct pool_hd *)g_vp; uint64_t sz = o->size;
        o->size = sz + 0x1000; FILE *f = save(-1); CHECK(flen(f) == 0, "存档失败却写了 %ld 字节", flen(f)); o->size = sz;   // 改回
        o->magic = 0; f = save(-1); CHECK(flen(f) == 0, "存档失败却写了 %ld 字节", flen(f));
        return 0;
    }
    if (!strcmp(c, "vpool-load-pool-unmapped")) {
        setup(C_RT); FILE *f = save(1);
        uint8_t *m = mmap(NULL, 0x4000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); CHECK(m != MAP_FAILED, "mmap");
        munmap(m, 0x4000); uint64_t bad = (uint64_t)(uintptr_t)m;   // 映射过又撤了的一页：读它会 SIGSEGV
        CHECK(pwrite(fileno(f), &bad, 8, sizeof(uint32_t) * 2 + 8) == 8, "pwrite");   // 文件头 {u32, u32, u64} 之后第一个池头的 pool 字段
        rewind(f);
        int n = s2a_hle_vpool_load(f); CHECK(n == -1, "s2a_hle_vpool_load 回 %d，期望 -1", n);
        return 0;
    }
    if (!strcmp(c, "vpool-save-outside-arena")) {
        setup(C_RT); FILE *f = save(-1); CHECK(flen(f) == 0, "存档失败却写了 %ld 字节", flen(f));
        return 0;
    }
    if (!strcmp(c, "vpool-load-pool-mismatch") || !strcmp(c, "vpool-load-dup") || !strcmp(c, "vpool-load-truncated") || !strcmp(c, "vpool-load-bad-ver")) {
        setup(C_RT); FILE *f = save(1);
        if (!strcmp(c, "vpool-load-truncated")) CHECK(!ftruncate(fileno(f), flen(f) - 8), "ftruncate");
        if (!strcmp(c, "vpool-load-bad-ver")) { uint32_t v = 2; CHECK(pwrite(fileno(f), &v, 4, 4) == 4, "pwrite"); }
        rewind(f);
        if (strcmp(c, "vpool-load-dup")) sim_load();
        if (!strcmp(c, "vpool-load-pool-mismatch")) ((struct pool_hd *)g_vp)->magic = 0;
        int n = s2a_hle_vpool_load(f); CHECK(n == -1, "s2a_hle_vpool_load 回 %d，期望 -1", n);
        return 0;
    }
    return 2;
}
