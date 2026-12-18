// 即时存档宿主地址槽（runtime/src/loader.c relocate 末尾登记、s2a_snap_hostslots_reapply 恢复时重写）：真编 loader.c，合成一块 AArch64 RELA 模块。
//   两个子进程同一模块地址：A 装载（重定位）→ 游戏运行中改槽 → 存模块内存；B 装载 → 写回 A 的模块内存（同 load_mem）→ reapply。
//   arena：模块在模块区（安卓，窗口外）里，指向模块内部的 RELATIVE / GLOB_DAT 槽恢复后必须是运行中的值，不是装载值
//   host：指向宿主的槽（每个进程地址不同）恢复后必须是 B 本进程的值
//   用例名由 argv[1] 选；失败 return 1 并往 stderr 打「FAIL ...」。run_snap_engine.py 编、跑、做负对照。
#include "native.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

void s2a_loader_test_relocate(module_t *m);
int s2a_snap_hostslots_reapply(void);

enum { GLOB_DAT = 1025, RELATIVE = 1027, STB_LOCAL = 0, STB_GLOBAL = 1, STT_OBJECT = 1 };
#define IMG 0x4000   // 一个 16 KB 页（reapply 按 16 KB 页 mprotect）
#define SLOT_REL 0x40
#define SLOT_GLOB 0x48
#define SLOT_HOST 0x50

static uint8_t *g_img;
static uint64_t g_host_addr;   // 本进程 "imp" 解析到的宿主地址（A、B 不同，模拟地址随机化）

// 模块区替身（vawin_android.inc 的 s2a_mod_arena_has）：模块映像所在的那段
int s2a_mod_arena_has(const void *p, uint64_t n) { uintptr_t a = (uintptr_t)p, b = (uintptr_t)g_img; return a >= b && a + n <= b + IMG; }
// 窗口替身：一段不含模块、不含宿主地址的低地址
void s2a_window_get(uint64_t *b, uint64_t *s) { *b = 0x10000; *s = 0x10000; }
int s2a_snap_mode(void) { return 1; }

// 其余依赖的替身（同 tests/loader_jumpslot.c）
uint64_t s2a_direct_lookup(const char *name) { return name && !strcmp(name, "imp") ? g_host_addr : 0; }
uint64_t s2a_far_bind(const char *name, uint64_t v) { (void)name; return v; }
void *s2a_libc_lookup(const char *name) { (void)name; return NULL; }
uint64_t s2a_direct_stub(const char *name) { (void)name; return 0; }
void *sw_xstack_wrap(const char *name, void *fn) { (void)name; return fn; }
int s2a_loader_store64(uint64_t *where, uint64_t v) { *where = v; return 0; }
int s2a_gfx_mode(void) { return 0; }
int plat_tsd_init(void) { return 0; }
uint64_t plat_tsd_base(void) { return 0; }
int plat_tsd_offset(uint32_t key, uint64_t *out) { (void)key; if (out) *out = 0; return 0; }
int s2a_window_ok(void) { return 0; }
uint64_t s2a_mem_mod_base(const char *npdm) { (void)npdm; return 0; }
void s2a_widen_load(module_t *m, const char *dir) { (void)m; (void)dir; }
void s2a_cpatch_load(module_t *m, const char *dir) { (void)m; (void)dir; }
void s2a_patch_data_apply(module_t *m) { (void)m; }
void gate_register(uint64_t ret_abs, const char *kind, int arg, uint64_t orig) { (void)ret_abs; (void)kind; (void)arg; (void)orig; }

static Elf64_Rela rela_of(uint64_t off, uint32_t sym, uint32_t type, int64_t addend) {
    Elf64_Rela r; r.r_offset = off; r.r_info = ((uint64_t)sym << 32) | type; r.r_addend = addend; return r;
}
// 装载：在 g_img 上建合成模块并走 relocate（开快照模式，记宿主地址槽）
static void load_module(uint64_t host) {
    g_host_addr = host;
    memset(g_img, 0, IMG);
    memcpy(g_img + 0x480, "\0obj\0imp", 9);
    Elf64_Sym *sym = (Elf64_Sym *)(g_img + 0x300);
    sym[1].st_name = 1; sym[1].st_info = (STB_LOCAL << 4) | STT_OBJECT; sym[1].st_shndx = 1; sym[1].st_value = 0x100;   // 本模块的数据
    sym[2].st_name = 5; sym[2].st_info = (STB_GLOBAL << 4) | STT_OBJECT; sym[2].st_shndx = 0;                           // 导入：宿主地址
    Elf64_Rela *rela = (Elf64_Rela *)(g_img + 0x500);
    rela[0] = rela_of(SLOT_REL, 0, RELATIVE, 0x100);
    rela[1] = rela_of(SLOT_GLOB, 1, GLOB_DAT, 0x10);
    rela[2] = rela_of(SLOT_HOST, 2, GLOB_DAT, 0);
    Elf64_Dyn *dyn = (Elf64_Dyn *)(g_img + 0x200);
    dyn[0].d_tag = 7; dyn[0].d_un.d_ptr = 0x500; dyn[1].d_tag = 8; dyn[1].d_un.d_val = 3 * sizeof(Elf64_Rela); dyn[2].d_tag = 0;
    static module_t m; memset(&m, 0, sizeof m);
    snprintf(m.name, sizeof m.name, "t");
    m.base = g_img; m.size = IMG; m.dyn = dyn; m.symtab = sym; m.strtab = (const char *)(g_img + 0x480); m.nsym = 3;
    s2a_loader_test_relocate(&m);
}
static uint64_t slot(unsigned off) { uint64_t v; memcpy(&v, g_img + off, 8); return v; }
static void set_slot(unsigned off, uint64_t v) { memcpy(g_img + off, &v, 8); }

static uint8_t *g_saved;   // 存下的模块内存（两个子进程共享）
static uint64_t host_a, host_b;
static int proc_a(void) {   // 装载 → 运行中改槽 → 存
    load_module((uint64_t)(uintptr_t)&host_a);
    uint64_t base = (uint64_t)(uintptr_t)g_img;
    if (slot(SLOT_REL) != base + 0x100 || slot(SLOT_GLOB) != base + 0x110 || slot(SLOT_HOST) != (uint64_t)(uintptr_t)&host_a) { fprintf(stderr, "FAIL A 装载值不对\n"); return 1; }
    set_slot(SLOT_REL, base + 0x200); set_slot(SLOT_GLOB, base + 0x300);   // 游戏改了模块里的指针全局
    memcpy(g_saved, g_img, IMG);
    return 0;
}
static int proc_b(const char *c) {   // 装载 → 写回 A 的内存 → 重写宿主地址槽
    load_module((uint64_t)(uintptr_t)&host_b);
    memcpy(g_img, g_saved, IMG);
    if (s2a_snap_hostslots_reapply()) { fprintf(stderr, "FAIL reapply 回 -1\n"); return 1; }
    uint64_t base = (uint64_t)(uintptr_t)g_img; int bad = 0;
    if (!strcmp(c, "arena")) {
        if (slot(SLOT_REL) != base + 0x200) { fprintf(stderr, "FAIL 模块区内 RELATIVE 槽恢复后 %#llx，期望运行中的值 %#llx（装载值 %#llx）\n", (unsigned long long)slot(SLOT_REL), (unsigned long long)(base + 0x200), (unsigned long long)(base + 0x100)); bad = 1; }
        if (slot(SLOT_GLOB) != base + 0x300) { fprintf(stderr, "FAIL 模块区内 GLOB_DAT 槽恢复后 %#llx，期望运行中的值 %#llx（装载值 %#llx）\n", (unsigned long long)slot(SLOT_GLOB), (unsigned long long)(base + 0x300), (unsigned long long)(base + 0x110)); bad = 1; }
    } else if (slot(SLOT_HOST) != (uint64_t)(uintptr_t)&host_b) {
        fprintf(stderr, "FAIL 宿主地址槽恢复后 %#llx，期望本进程的 %p（存档进程的 %p）\n", (unsigned long long)slot(SLOT_HOST), (void *)&host_b, (void *)&host_a); bad = 1;
    }
    if (!bad) printf("PASS %s\n", c);
    return bad;
}

int main(int argc, char **argv) {
    if (argc != 2 || (strcmp(argv[1], "arena") && strcmp(argv[1], "host"))) { fprintf(stderr, "FAIL 用法: %s arena|host\n", argv[0]); return 2; }
    uint8_t *r = mmap(NULL, 2 * IMG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    g_saved = mmap(NULL, IMG, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (r == MAP_FAILED || g_saved == MAP_FAILED) { perror("mmap"); return 2; }
    g_img = (uint8_t *)(((uintptr_t)r + IMG - 1) & ~(uintptr_t)(IMG - 1));
    for (int step = 0; step < 2; step++) {
        fflush(NULL); pid_t c = fork(); if (c < 0) { perror("fork"); return 2; }
        if (!c) { int rc = step ? proc_b(argv[1]) : proc_a(); fflush(NULL); _exit(rc); }
        int st; if (waitpid(c, &st, 0) != c || !WIFEXITED(st) || WEXITSTATUS(st)) { fprintf(stderr, "FAIL 子进程 %c 状态 %d\n", step ? 'B' : 'A', st); return 1; }
    }
    return 0;
}
