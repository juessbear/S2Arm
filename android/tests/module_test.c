#include "module.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static char dir[] = "/tmp/s2a_module_test_XXXXXX";
static const uint64_t slots[S2A_KEY_N] = {0x188, 0x198, 0x1a8, 0x1b8};

static void write_file(const char *name, const void *data, size_t n) {
    char path[256];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    fwrite(data, 1, n, f);
    fclose(f);
}

// fixups.tsv header as the C rewriter (runtime/rewriter/rewriter.c) writes it; `target` NULL = Apple output.
static void fixups(const char *name, const char *target, long long patch_off, unsigned long long key_page_off,
                   unsigned long long image_size, unsigned long long file_image_len) {
    char text[1024];
    int k = snprintf(text, sizeof text, "# BUILD_ID\t000102\n");
    if (target) k += snprintf(text + k, sizeof text - k, "# TARGET\t%s\n# REWRITE_ABI\tandroid-sp-safe-v1\n", target);
    k += snprintf(text + k, sizeof text - k, "# PATCH_OFF\t%s%#llx\n# KEY_PAGE_OFF\t%#llx\n# KEY_PAGE_SIZE\t0x4000\n"
                  "# TEXT_END\t0x1000\n# RO_OFF\t0x1000\n# DATA_OFF\t0x2000\n",
                  patch_off < 0 ? "-" : "", patch_off < 0 ? -patch_off : patch_off, key_page_off);
    if (image_size) k += snprintf(text + k, sizeof text - k, "# IMAGE_SIZE\t%#llx\n# FILE_IMAGE_LEN\t%#llx\n", image_size, file_image_len);
    k += snprintf(text + k, sizeof text - k, "# KEY_K18_IDX\t0\n# KEY_KTLS_IDX\t1\n# KEY_KTLR_IDX\t2\n# KEY_KGATE_IDX\t3\n");
    char file[64];
    snprintf(file, sizeof file, "%s.fixups.tsv", name);
    write_file(file, text, (size_t)k);
}

// Permissions of the mapping containing p, e.g. "r-xp".
static void perms(const void *p, char out[5]) {
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    uintptr_t lo, hi;
    strcpy(out, "????");
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %4s", &lo, &hi, out) == 3 && (uintptr_t)p >= lo && (uintptr_t)p < hi) break;
        else strcpy(out, "????");
    fclose(f);
}

static void check_key_page(const struct s2a_module *m) {
    const uint64_t *page = (const uint64_t *)(m->base + m->l.key_page_off);
    for (unsigned k = 0; k < S2A_KEY_N; k++) CHECK(page[k] == slots[k]);
}

// 模块区替身（生产定义在 android/native/runtime/platform/vawin_android.inc，module.c 弱引用）：
//   g_arena 是本测试 mmap(PROT_NONE) 的一段保留；g_arena_on 时 take 回它的起点，关着回 NULL（没有模块区）。
#define ARENA_LEN (64ull << 20)
static uint8_t *g_arena;
static int g_arena_on;
void *s2a_mod_arena_take(uint64_t len) { return g_arena_on && len <= ARENA_LEN ? g_arena : NULL; }
int s2a_mod_arena_has(const void *p, uint64_t n) {
    uintptr_t a = (uintptr_t)p, b = (uintptr_t)g_arena;
    return g_arena && a >= b && a + n <= b + ARENA_LEN;
}

// arena-map / arena-unmap / arena-none；text 是 near 的 fixups.tsv。失败时往 stderr 打「FAIL <用例>」
static void arena_case(const char *name, const char *text, size_t text_len, const uint8_t *near) {
    char err[256], p[5];
    struct s2a_module m;
    int before = failures;
    g_arena_on = strcmp(name, "arena-none") != 0;
    CHECK(s2a_module_map_mem("asset near", text, text_len, near, 0x10010, slots, &m, err, sizeof err) == 0);
    if (m.base) {
        if (g_arena_on) CHECK(m.map == g_arena);
        else CHECK(!s2a_mod_arena_has(m.map, 1));   // 没有模块区：照旧 mmap(NULL)，不落进保留段
        CHECK(!memcmp(m.base, near, 0x1000) && !memcmp(m.base + 0x10000, near + 0x10000, 14));
        CHECK(m.patch_size == 0x4000);
        check_key_page(&m);
        perms(m.base, p); CHECK(!strcmp(p, "r-xp"));
        perms(m.base + 0x4000, p); CHECK(!strcmp(p, "r--p"));
        perms(m.base + 0x8000, p); CHECK(!strcmp(p, "rw-s"));   // data / bss 仍是共享可写
        perms(m.base + 0x10000, p); CHECK(!strcmp(p, "r-xp"));
        uint8_t *map = m.map; size_t size = m.map_size;
        s2a_module_unmap(&m);
        if (!strcmp(name, "arena-unmap")) {   // 卸下后那段盖回不可访问保留，不留洞
            perms(map, p); CHECK(!strcmp(p, "---p"));
            perms(map + size - 1, p); CHECK(!strcmp(p, "---p"));
        }
    }
    g_arena_on = 0;
    if (failures != before) fprintf(stderr, "FAIL %s\n", name);
}

static int finish(void) {
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -r '%s'", dir);
    if (system(cmd)) failures++;
    if (failures) return 1;
    puts("rewritten module mapping: ok");
    return 0;
}

// Optional: module_test <dir> <name> also maps real S2A_TARGET=android rewriter output.
int main(int argc, char **argv) {
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    char err[256], p[5];
    struct s2a_module_layout l;
    struct s2a_module m;

    // Near layout: image (text 0x1000, ro, data, key page at 0x4000) then the patch area at 0x10000.
    uint8_t *near = calloc(1, 0x10010);
    memset(near, 0xd5, 0x1000);
    memcpy(near + 0x10000, "\x1f\x20\x03\xd5patch-area", 14);
    write_file("near.patched.bin", near, 0x10010);
    fixups("near", "android", 0x10000, 0x4000, 0, 0);
    char path[256];
    snprintf(path, sizeof path, "%s/near.fixups.tsv", dir);
    CHECK(s2a_module_layout(path, &l, err, sizeof err) == 0 && l.patch_off == 0x10000 && l.key_idx[S2A_KEY_KGATE] == 3);
    CHECK(s2a_module_map(dir, "near", slots, &m, err, sizeof err) == 0);
    if (m.base) {
        CHECK(!memcmp(m.base, near, 0x1000) && !memcmp(m.base + 0x10000, near + 0x10000, 14));
        CHECK(m.patch_size == 0x4000);
        check_key_page(&m);
        perms(m.base, p); CHECK(!strcmp(p, "r-xp"));
        perms(m.base + 0x4000, p); CHECK(!strcmp(p, "r--p"));
        perms(m.base + 0x10000, p); CHECK(!strcmp(p, "r-xp"));
        s2a_module_unmap(&m);
    }

    // Far layout: file = 0x8000-byte image, then a patch area mapped 0x20000 before the base.
    uint8_t *far = calloc(1, 0x8000 + 0x20);
    memset(far, 0xaa, 0x1000);
    memcpy(far + 0x8000, "far-patch", 9);
    write_file("far.patched.bin", far, 0x8000 + 0x20);
    fixups("far", "android", -0x20000, 0xc000, 0x10000, 0x8000);
    CHECK(s2a_module_map(dir, "far", slots, &m, err, sizeof err) == 0);
    if (m.base) {
        CHECK(m.base == m.map + 0x20000 && !memcmp(m.base, far, 0x1000) && !memcmp(m.map, "far-patch", 9));
        CHECK(m.patch_size == 0x4000);
        check_key_page(&m);
        perms(m.map, p); CHECK(!strcmp(p, "r-xp"));
        perms(m.map + 0x4000, p); CHECK(!strcmp(p, "---p"));
        perms(m.base, p); CHECK(!strcmp(p, "r-xp"));
        perms(m.base + 0x8000, p); CHECK(!strcmp(p, "rw-s"));   // bss stays writable
        perms(m.base + 0xc000, p); CHECK(!strcmp(p, "r--p"));
        s2a_module_unmap(&m);
    }

    // Exact image path (A0 validated module list): split <dir>/<name> without scanning a directory.
    snprintf(path, sizeof path, "%s/near.patched.bin", dir);
    CHECK(s2a_module_map_path(path, slots, &m, err, sizeof err) == 0);
    if (m.base) { check_key_page(&m); s2a_module_unmap(&m); }
    snprintf(path, sizeof path, "%s/near.bin", dir);
    CHECK(s2a_module_map_path(path, slots, &m, err, sizeof err) == EINVAL && !m.base);
    // From memory (APK assets): the same bytes give the same mapping; a header from elsewhere is refused.
    char text[1024];
    snprintf(path, sizeof path, "%s/near.fixups.tsv", dir);
    FILE *f = fopen(path, "rb");
    size_t text_len = f ? fread(text, 1, sizeof text, f) : 0;
    if (f) fclose(f);
    CHECK(s2a_module_map_mem("asset near", text, text_len, near, 0x10010, slots, &m, err, sizeof err) == 0);
    if (m.base) {
        CHECK(!memcmp(m.base, near, 0x1000) && !memcmp(m.base + 0x10000, near + 0x10000, 14));
        CHECK(m.patch_size == 0x4000);
        check_key_page(&m);
        perms(m.base, p); CHECK(!strcmp(p, "r-xp"));
        perms(m.base + 0x4000, p); CHECK(!strcmp(p, "r--p"));
        s2a_module_unmap(&m);
    }
    // 模块区：module_test arena-map|arena-unmap|arena-none 只跑这一项（run_snap_pin.py 逐项起进程、负对照用）；不带参数三项都跑
    g_arena = mmap(NULL, ARENA_LEN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    CHECK(g_arena != MAP_FAILED);
    if (g_arena == MAP_FAILED) g_arena = NULL;
    else {
        static const char *const arena_cases[] = {"arena-map", "arena-unmap", "arena-none"};
        unsigned hit = 0;
        for (unsigned i = 0; i < 3; i++)
            if (argc != 2 || !strcmp(argv[1], arena_cases[i])) { arena_case(arena_cases[i], text, text_len, near); hit++; }
        if (!hit) { fprintf(stderr, "FAIL 未知用例 %s\n", argv[1]); failures++; }   // 用例名写错不能当通过
    }
    if (argc == 2) return finish();
    const char *apple_text = "# BUILD_ID\t00\n# PATCH_OFF\t0x10000\n";
    CHECK(s2a_module_map_mem("asset apple", apple_text, strlen(apple_text), near, 0x10010, slots, &m, err, sizeof err) == ENOEXEC
          && strstr(err, "asset apple") && !m.base);
    CHECK(s2a_module_map_mem("asset empty", text, text_len, near, 0, slots, &m, err, sizeof err) == EINVAL);
    // 当前改写合同只能有一份精确目标与 ABI；不能忽略尾部、NUL 或越界 FAR 映像。
    char bad[2048];
    snprintf(bad, sizeof bad, "%.*s# LOAD_BIAS\t1000\n", (int)text_len, text);   // 键页 0x4000 + 偏置 0x1000 不在宿主页网格上
    CHECK(s2a_module_layout_mem(bad, strlen(bad), "misaligned bias", &l, err, sizeof err) == EINVAL);
    snprintf(bad, sizeof bad, "%.*s# LOAD_BIAS\t800\n", (int)text_len, text);
    CHECK(s2a_module_layout_mem(bad, strlen(bad), "sub-page bias", &l, err, sizeof err) == EINVAL);
    snprintf(bad, sizeof bad, "%.*s# LOAD_BIAS\t0\n", (int)text_len, text);
    CHECK(s2a_module_layout_mem(bad, strlen(bad), "zero bias", &l, err, sizeof err) == 0);
    snprintf(bad, sizeof bad, "%.*s# REWRITE_ABI\tandroid-sp-safe-v1\n", (int)text_len, text);
    CHECK(s2a_module_layout_mem(bad, strlen(bad), "duplicate ABI", &l, err, sizeof err) == ENOEXEC);
    snprintf(bad, sizeof bad, "%.*s# TARGET\tandroid\n", (int)text_len, text);
    CHECK(s2a_module_layout_mem(bad, strlen(bad), "duplicate target", &l, err, sizeof err) == ENOEXEC);
    memcpy(bad, text, text_len); bad[3] = 0;
    CHECK(s2a_module_layout_mem(bad, text_len, "embedded NUL", &l, err, sizeof err) == EINVAL);
    snprintf(bad, sizeof bad, "%.*s0x100\tx18\n", (int)text_len, text);
    CHECK(s2a_module_layout_mem(bad, strlen(bad), "old table rows", &l, err, sizeof err) == EINVAL);
    // 改写器每个兜底点写一行 # TRAP、每条远跳写一行 # FAR（多列、键重复）：表行跳过，不当单值表头解析（#2862）
    snprintf(bad, sizeof bad, "%.*s# TRAP_SITES\t2\n# TRAP\t0x100\tx18\t3\t0xd503201f\n# TRAP\t0x104\tx18\t4\t0xd503201f\n"
             "# FAR_JUMPS\t1\n# FAR\t0x200\t-0x20000\tE\n", (int)text_len, text);
    CHECK(s2a_module_layout_mem(bad, strlen(bad), "trap and far rows", &l, err, sizeof err) == 0);
    snprintf(bad, sizeof bad, "%.*s# KEY_K18_IDX\t4294967296\n", (int)text_len, text);
    CHECK(s2a_module_layout_mem(bad, strlen(bad), "huge key", &l, err, sizeof err) == EINVAL);
    snprintf(bad, sizeof bad, "%.*s# PATCH_OFF\t-8000000000000000\n", (int)text_len, text);
    CHECK(s2a_module_layout_mem(bad, strlen(bad), "min signed offset", &l, err, sizeof err) == EINVAL);
    snprintf(bad, sizeof bad, "%.*s# PATCH_OFF\t-20000\n# IMAGE_SIZE\t10000\n# FILE_IMAGE_LEN\t18000\n", (int)text_len, text);
    CHECK(s2a_module_map_mem("FAR image overflow", bad, strlen(bad), near, 0x10010, slots, &m, err, sizeof err) == EINVAL && !m.base);


    // 数据与代码段末页共页（D-7WE4：小模块代码段只到 0x3000，数据从 0x3000 起）。改写器给 LOAD_BIAS 0x1000：映射从 base − 0x1000 起，
    //   base + 0x3000 落在宿主页边界（16 KB 宿主即 16 KB 边界；4 KB 宿主 mmap 只保证 4 KB 对齐），代码页只读可执行、数据页可写（起局重定位、游戏写全局都写这一页）
    uint8_t *img = calloc(1, 0x10010);
    memset(img, 0xd5, 0x3000);
    memcpy(img + 0x3000, "shared-data", 11);
    memcpy(img + 0xf000, "\x1f\x20\x03\xd5patch-area", 14);
    write_file("shared.patched.bin", img, 0xf010);
    const char *hdr = "# BUILD_ID\t000102\n# TARGET\tandroid\n# REWRITE_ABI\tandroid-sp-safe-v1\n# PATCH_OFF\t%s\n# KEY_PAGE_OFF\t%s\n"
                      "# KEY_PAGE_SIZE\t0x4000\n%s# TEXT_END\t0x3000\n# RO_OFF\t0x3000\n# DATA_OFF\t0x3000\n"
                      "# KEY_K18_IDX\t0\n# KEY_KTLS_IDX\t1\n# KEY_KTLR_IDX\t2\n# KEY_KGATE_IDX\t3\n";
    snprintf(text, sizeof text, hdr, "0xf000", "0x7000", "# LOAD_BIAS\t0x1000\n");
    write_file("shared.fixups.tsv", text, strlen(text));
    CHECK(s2a_module_map(dir, "shared", slots, &m, err, sizeof err) == 0);
    if (m.base) {
        CHECK(m.l.load_bias == 0x1000 && m.map == m.base - 0x1000 && ((uintptr_t)(m.base + 0x3000) & ((uintptr_t)sysconf(_SC_PAGESIZE) - 1)) == 0);
        CHECK(!memcmp(m.base, img, 0x3000) && !memcmp(m.base + 0x3000, "shared-data", 11) && !memcmp(m.base + 0xf000, img + 0xf000, 14));
        check_key_page(&m);
        perms(m.base, p); CHECK(!strcmp(p, "r-xp"));
        perms(m.base + 0x2ffc, p); CHECK(!strcmp(p, "r-xp"));
        perms(m.base + 0x3000, p); CHECK(!strcmp(p, "rw-s"));
        perms(m.base + 0x7000, p); CHECK(!strcmp(p, "r--p"));
        perms(m.base + 0xb000, p); CHECK(!strcmp(p, "rw-s"));
        perms(m.base + 0xf000, p); CHECK(!strcmp(p, "r-xp"));
        *(volatile uint64_t *)(m.base + 0x3000) = 0x1234;   // 重定位写数据页
        CHECK(*(volatile uint64_t *)(m.base + 0x3000) == 0x1234);
        // 卸了再装：数据页按文件内容复原，同一偏置网格
        CHECK(s2a_module_reset_writable("shared", text, strlen(text), img, 0xf010, m.base, err, sizeof err) == 0);
        CHECK(!memcmp(m.base + 0x3000, "shared-data", 11));
        s2a_module_unmap(&m);
    }
    // 负对照：同一布局去掉偏置（旧安卓改写器的输出），数据页被一起封成只读可执行，写它必收 SIGSEGV
    write_file("nobias.patched.bin", img, 0x10010);
    snprintf(text, sizeof text, hdr, "0x10000", "0x8000", "");
    write_file("nobias.fixups.tsv", text, strlen(text));
    CHECK(s2a_module_map(dir, "nobias", slots, &m, err, sizeof err) == 0);
    if (m.base) {
        perms(m.base + 0x3000, p); CHECK(!strcmp(p, "r-xp"));
        fflush(NULL);
        pid_t child = fork();
        if (!child) { *(volatile uint64_t *)(m.base + 0x3000) = 0x1234; _exit(0); }
        int st = 0;
        CHECK(child > 0 && waitpid(child, &st, 0) == child && WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);
        s2a_module_unmap(&m);
    }
    free(img);

    // Refusals: Apple output (no TARGET line), another target, a zero slot, a missing key.
    fixups("apple", NULL, 0x10000, 0x4000, 0, 0);
    write_file("apple.patched.bin", near, 0x10010);
    CHECK(s2a_module_map(dir, "apple", slots, &m, err, sizeof err) == ENOEXEC && strstr(err, "apple") && !m.base);
    fixups("ohos", "ohos", 0x10000, 0x4000, 0, 0);
    CHECK(s2a_module_map(dir, "ohos", slots, &m, err, sizeof err) == ENOEXEC && strstr(err, "ohos"));
    const uint64_t zero[S2A_KEY_N] = {0x188, 0, 0x1a8, 0x1b8};
    CHECK(s2a_module_map(dir, "near", zero, &m, err, sizeof err) == EINVAL && strstr(err, "KTLS"));
    const char *nokey = "# TARGET\tandroid\n# REWRITE_ABI\tandroid-sp-safe-v1\n# PATCH_OFF\t0x10000\n# KEY_PAGE_OFF\t0x4000\n# KEY_PAGE_SIZE\t0x4000\n# TEXT_END\t0x1000\n"
               "# KEY_K18_IDX\t0\n# KEY_KTLS_IDX\t1\n# KEY_KTLR_IDX\t2\n";
    write_file("nokey.fixups.tsv", nokey, strlen(nokey));
    snprintf(path, sizeof path, "%s/nokey.fixups.tsv", dir);
    CHECK(s2a_module_layout(path, &l, err, sizeof err) == EINVAL);
    CHECK(s2a_module_map(dir, "missing", slots, &m, err, sizeof err) == ENOENT);

    if (argc == 3) {
        CHECK(s2a_module_map(argv[1], argv[2], slots, &m, err, sizeof err) == 0);
        if (m.base) { check_key_page(&m); perms(m.base + m.l.patch_off, p); CHECK(!strcmp(p, "r-xp")); s2a_module_unmap(&m); }
        else fprintf(stderr, "%s\n", err);
    }

    free(near); free(far);
    return finish();
}
