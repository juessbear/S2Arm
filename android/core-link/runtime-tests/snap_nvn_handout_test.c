// 安卓 NVN 取函数地址的身份（graphics/nvn/gfx/nvn/hle_nvn.c 的 nvn_lookup / nvn_snap_proc）：
//   存档局经 nvnBootstrapLoader 取函数地址时按「nvn:<名字>:f」登记；恢复时 nvn_snap_proc 按名字回新进程里交给游戏的那个桩（s2a_nvn_set_xwrap 包过的），没包回 0。
//   hle_nvn.c 真编真链（-D__ANDROID__，其余符号 --unresolved-symbols=ignore-all 放过：本用例只走名字表 / 槽表）；s2a_snap_* 与大栈包装器由本文件给。
//   用法：snap_nvn_handout_test <nvn-before-xwrap|nvn-roundtrip|nvn-unknown|nvn-mode-off>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

uint64_t nvn_snap_proc(const char *name, int counting);
void s2a_nvn_set_xwrap(void *(*w)(const char *, void *));
void *h_nvnBootstrapLoader(const char *name);

// 被包的名字：非 nvnCommandBuffer*、不是空实现、不在带栈参的四个里，hle_nvn.c 里有 NVN() 实现
#define NAME "nvnDeviceBuilderSetDefaults"

// hle_nvn.c 的构造函数会调它（nvn2.c 提供，本用例不链）：不给的话 ignore-all 把它放成空指针，进程在 main 之前就崩
void nvn2_vi_frames_register(uint64_t (*f)(void)) { (void)f; }

static int g_mode = 1;
static struct { uint64_t v; char id[160]; } g_rec[64];
static int g_nrec;
void s2a_snap_handout_id(uint64_t v, const char *id) { if (g_nrec < 64) { g_rec[g_nrec].v = v; snprintf(g_rec[g_nrec].id, sizeof g_rec[g_nrec].id, "%s", id); } g_nrec++; }
int s2a_snap_mode(void) { return g_mode; }

// 假包装器：每个被包的函数回自己表里不同的地址，并记下是为哪个名字包的
static char g_fake[1024];
static const char *g_fake_name[1024];
static unsigned g_nfake;
static void *fake_wrap(const char *name, void *real) { (void)real; unsigned k = g_nfake < 1024 ? g_nfake++ : 1023; g_fake_name[k] = name; return &g_fake[k]; }

#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); return 1; } } while (0)

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const char *c = argv[1];
    if (!strcmp(c, "nvn-before-xwrap")) {
        CHECK(nvn_snap_proc(NAME, 0) == 0, "没包大宿主栈时 nvn_snap_proc 回了非 0（裸实现地址）");
        CHECK(nvn_snap_proc(NAME, 1) == 0, "没包大宿主栈时 nvn_snap_proc(counting) 回了非 0");
        return 0;
    }
    s2a_nvn_set_xwrap(fake_wrap);
    if (!strcmp(c, "nvn-roundtrip")) {
        g_nrec = 0;
        void *p = h_nvnBootstrapLoader(NAME);
        CHECK(p >= (void *)g_fake && p < (void *)(g_fake + g_nfake), "取到 %p，不在假包装器的表里", p);
        CHECK(g_fake_name[(char *)p - g_fake] && !strcmp(g_fake_name[(char *)p - g_fake], NAME), "该桩不是为 %s 包的", NAME);
        char id[160]; snprintf(id, sizeof id, "nvn:%s:f", NAME);
        int hit = 0; for (int i = 0; i < g_nrec && i < 64; i++) hit += g_rec[i].v == (uint64_t)(uintptr_t)p && !strcmp(g_rec[i].id, id);
        CHECK(hit == 1, "登记里 (%p, %s) 出现 %d 次，期望 1（共 %d 条）", p, id, hit, g_nrec);
        CHECK(nvn_snap_proc(NAME, 0) == (uint64_t)(uintptr_t)p, "nvn_snap_proc(名字, 0) 不是取到的桩");
        CHECK(nvn_snap_proc(NAME, 1) == (uint64_t)(uintptr_t)p, "nvn_snap_proc(名字, 1) 不是取到的桩");
        return 0;
    }
    if (!strcmp(c, "nvn-unknown")) {
        CHECK(nvn_snap_proc("nvnNoSuchFunction", 0) == 0, "不存在的名字回了非 0");
        return 0;
    }
    if (!strcmp(c, "nvn-mode-off")) {
        g_mode = 0; g_nrec = 0;
        CHECK(h_nvnBootstrapLoader(NAME) != NULL, "取地址回了空");
        CHECK(g_nrec == 0, "存档开关关着却登记了 %d 条", g_nrec);
        return 0;
    }
    return 2;
}
