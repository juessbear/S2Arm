// vawin.c 的 Android 平台实现；保留同一 guest 窗口接口，不伪装 Mach 地址表。
// 即时存档地址（开关见 snap_pin_prop：debug.s2a.snap=1 / =0 强制开 / 关，其余看 S2A_SNAP_MODE，缺省关；snap_win_reserve）：开快照的局把窗口与其后的命令记录区、虚拟池区、模块区连成一块占在确定基址；
//   恢复局（S2A_SNAP_RESTORE）在构造期按快照清单原址占窗口与命令记录区，模块区紧接清单「命令记录区」之后占。恢复局占窗口的长度取 S2A_WIN_SIZE 而不是清单里的长度：
//   清单记的是收尾（s2a_window_trim）之后的长度，自检（selfcheck_android.inc）要求整块窗口，布局之后同样会收尾。
#include "native.h"
#include "platform/plat.h"
#include "memory.h"   // s2a_android_reserve_at / s2a_android_reserve_ladder
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

static int g_ok;
static uint64_t g_base, g_size, g_res;
static uint64_t g_ca_base, g_va_cap; static int g_ca_cut;   // 命令记录区基址 / 虚拟池区长 / 切不切（cmd_arena_cut.inc 的包含方约定）
#include "cmd_arena_cut.inc"
#define SNAP_VP_ARENA (64ull << 30)   // 同 Mac vawin.c 的 VP_ARENA
// 模块区：模块 / NRO 映像的落点（android/native/module.c 映射前向这里要）。安卓模块原先 mmap(NULL)，落点随 ASLR 变，
//   快照清单核对模块落点必然不符；开快照的局与恢复局按同一装载顺序从同一游标切，落点一致。切的段本来就是本进程的 PROT_NONE 保留。
#define SNAP_MOD_ARENA (4ull << 30)
#define MOD_ALIGN (2ull << 20)
static uint64_t g_mod_base, g_mod_used;   // 模块区基址（0 = 没有模块区）/ 已切；游标持 g_ca_mu
void *s2a_mod_arena_take(uint64_t len) {   // 回 NULL：没有模块区（调用方照旧 mmap(NULL)）或切满（这一局关存档）
    if (!g_mod_base || !len) return NULL;
    // len 大于模块区按切满算（不先取整：接近 2^64 时取整回绕成 0）
    uint64_t n = len > SNAP_MOD_ARENA ? 0 : (len + MOD_ALIGN - 1) & ~(MOD_ALIGN - 1); void *r = NULL;
    pthread_mutex_lock(&g_ca_mu);
    if (n && n <= SNAP_MOD_ARENA - g_mod_used) { r = (void *)(uintptr_t)(g_mod_base + g_mod_used); g_mod_used += n; }
    else {
        static int once; if (!once++) LOG("【红】模块区 %llu MB 切满：之后的模块落点不固定，这一局不能存档", (unsigned long long)(SNAP_MOD_ARENA >> 20));
        s2a_snap_disable(S2A_SNAP_OFF_ADDRESS);
    }
    pthread_mutex_unlock(&g_ca_mu);
    return r;
}
int s2a_mod_arena_has(const void *p, uint64_t n) { uint64_t a = (uint64_t)(uintptr_t)p; return g_mod_base && a >= g_mod_base && a + n <= g_mod_base + SNAP_MOD_ARENA; }
// 即时存档存内存时用：回 1 时 [*lo, *lo + *n) 是模块区已切的部分；没有模块区回 0
int s2a_snap_mod_range(uint64_t *lo, uint64_t *n) {
    if (!g_mod_base) return 0;
    pthread_mutex_lock(&g_ca_mu); *lo = g_mod_base; *n = g_mod_used; pthread_mutex_unlock(&g_ca_mu);
    return 1;
}
// 快照清单读取的弱缺省（没有清单）：与 vawin.c 苹果段同形；链上 snapshot.c 后由它的强定义接管（格式：「窗口」十六进制 基址+长度，「命令记录区」十进制 基址\t长度）
__attribute__((weak)) int s2a_snap_manifest_win(uint64_t *base, uint64_t *size) { (void)base; (void)size; return -1; }
__attribute__((weak)) int s2a_snap_manifest_u64(const char *key, uint64_t *a, uint64_t *b) { (void)key; (void)a; (void)b; return -1; }

// 开关：系统属性 debug.s2a.snap 为 1 强制开、为 0 强制关，其余看玩家设置 S2A_SNAP_MODE（Java 在装载原生库前写进环境，只认恰好 1 开 / 0 关），缺省关；规则在 snapsw.c。
//   宿主单测读环境变量 S2A_TEST_SNAP_PROP / S2A_SNAP_MODE；鸿蒙不接这个开关（兼容头能把 debug.s2a.* 接到环境变量 DEBUG_S2A_*，本阶段只在安卓验证），恒关，只看恢复局。
//   *why 回依据（开着时打开关来源行）
//   开关在构造期（vawin_reserve，constructor(101)）读一次就定了：装载之后才写的 S2A_SNAP_MODE 不算，与这时占不占地址一致。
int s2a_snap_prop_on(void);
int s2a_snap_switch_rule(const char *prop, const char *mode, const char **why);
static int snap_pin_prop(const char **why) {
#if defined(S2A_UNIT_TEST)
    return s2a_snap_switch_rule(getenv("S2A_TEST_SNAP_PROP"), getenv("S2A_SNAP_MODE"), why);
#elif defined(__ANDROID__)
    int on = s2a_snap_prop_on();   // runtime/src/snapsw.c（开关的唯一定义处）
    *why = s2a_snap_source();
    return on;
#else
    *why = "缺省（关）"; return 0;
#endif
}

// 构造期（101）安卓会话日志还没开（runtime 准入后才开私有文件，这时 LOG 写进进程 stderr，系统丢掉；026f024f8 U2 主机日志里一行都没有）：
//   下面这几行另记一份，会话日志开了以后由 s2a_selfcheck 调 s2a_snap_addr_report 原样补打一遍。超出缓冲的行只照常 LOG、不补打
static char g_snap_early[2048];
static size_t g_snap_early_n;
#define SNAP_LOG(...) do { LOG(__VA_ARGS__); \
    if (g_snap_early_n < sizeof g_snap_early) { int n_ = snprintf(g_snap_early + g_snap_early_n, sizeof g_snap_early - g_snap_early_n, __VA_ARGS__); \
        if (n_ > 0 && g_snap_early_n + (size_t)n_ + 1 < sizeof g_snap_early) { g_snap_early_n += (size_t)n_; g_snap_early[g_snap_early_n++] = '\n'; } \
        else g_snap_early[g_snap_early_n] = 0; } } while (0)
// 回补打了几行；只打一次（之后回 0）
int s2a_snap_addr_report(void) {
    static int done; if (done++) return 0;   // 只在起局线程上调（s2a_selfcheck）
    int n = 0;
    for (char *p = g_snap_early, *e; p < g_snap_early + g_snap_early_n && (e = memchr(p, '\n', (size_t)(g_snap_early + g_snap_early_n - p))); p = e + 1, n++)
        LOG("%.*s", (int)(e - p), p);
    return n;
}

// 即时存档地址：回窗口基址（已占 S2A_WIN_SIZE）；回 0 = 窗口照原来的占法占（vawin_reserve）。开关关且不是恢复局时什么都不做、不打行。
static uint64_t snap_win_reserve(void) {
    int restoring = s2a_snap_restoring();
    const char *why = "";
    if (!restoring) {
        if (!snap_pin_prop(&why)) return 0;
        SNAP_LOG("即时存档：开关 开（依据 %s）", why);
    }
    void *p = NULL;
    int error;
    if (restoring) {
        // 恢复局：窗口按清单「窗口」基址占；占不到退回原来的占法，恢复由清单核对拒绝。命令记录区只按清单占。
        uint64_t b = 0, n = 0, at = 0, len = 0;
        if (s2a_snap_manifest_win(&b, &n)) { SNAP_LOG("【红】即时存档恢复：快照清单里读不出窗口，按普通局占"); b = 0; }
        else if ((b & ((1ull << 30) - 1)) || b > (1ull << 39) - S2A_WIN_SIZE) {
            SNAP_LOG("【红】即时存档恢复：窗口占不到快照时的地址 %#llx（%s），按普通局占，恢复会被清单核对拒绝", (unsigned long long)b, "不在 39 位 / 没按 1 GB 对齐");
            b = 0;
        } else if ((error = s2a_android_reserve_at(b, S2A_WIN_SIZE, &p))) {
            SNAP_LOG("【红】即时存档恢复：窗口占不到快照时的地址 %#llx（%s），按普通局占，恢复会被清单核对拒绝", (unsigned long long)b, strerror(error));
            b = 0;
        } else SNAP_LOG("即时存档恢复：窗口按快照原址占 %#llx +%llu MB", (unsigned long long)b, (unsigned long long)(S2A_WIN_SIZE >> 20));
        if (!s2a_snap_manifest_u64("命令记录区", &at, &len) && at && len > CMD_ARENA) {
            if ((error = s2a_android_reserve_at(at, len, &p)))
                SNAP_LOG("【红】即时存档恢复：命令记录区占不到快照时的地址 %#llx +%llu MB（%s）", (unsigned long long)at, (unsigned long long)(len >> 20), strerror(error));
            else {
                g_ca_base = at; g_ca_cut = 1; g_va_cap = len - CMD_ARENA;
                SNAP_LOG("即时存档恢复：命令记录区按快照占在 %#llx +%llu MB（其后虚拟池区 +%llu GB）", (unsigned long long)at, (unsigned long long)(CMD_ARENA >> 20), (unsigned long long)(g_va_cap >> 30));
                // 模块区紧接其后（开快照的局块里同样的位置）；占不到时模块照旧 mmap(NULL)，恢复由清单核对模块落点拒绝
                if ((error = s2a_android_reserve_at(at + len, SNAP_MOD_ARENA, &p)))
                    SNAP_LOG("【红】即时存档恢复：模块区占不到快照时的地址 %#llx +%llu MB（%s），模块退回任意放，恢复会被清单核对拒绝", (unsigned long long)(at + len), (unsigned long long)(SNAP_MOD_ARENA >> 20), strerror(error));
                else {
                    g_mod_base = at + len;
                    SNAP_LOG("即时存档恢复：模块区按快照占在 %#llx +%llu MB", (unsigned long long)g_mod_base, (unsigned long long)(SNAP_MOD_ARENA >> 20));
                }
            }
        }
        return b;
    }
    // 开快照的普通局：窗口 + 命令记录区 + 虚拟池区 + 模块区连成一块，逐档原址试确定基址 (2^39 / 8) * i；都占不到退回任意放。
    const uint64_t blk = S2A_WIN_SIZE + CMD_ARENA + SNAP_VP_ARENA + SNAP_MOD_ARENA;
    unsigned rung = 0;
    int laddered = !s2a_android_reserve_ladder(blk, 1ull << 30, 1ull << 39, &p, &rung);
    if (!laddered && plat_vm_reserve(blk, 1ull << 30, 1ull << 39, &p)) {
        // 没有模块区，模块落点随 ASLR 变，存下的快照恢复不了：这一局关存档
        SNAP_LOG("【红】即时存档地址：放不下窗口加命令记录区、虚拟池区、模块区（%llu GB），这一局不占命令记录区、不能存档", (unsigned long long)(blk >> 30));
        s2a_snap_disable(S2A_SNAP_OFF_ADDRESS);
        return 0;
    }
    uint64_t b = (uint64_t)(uintptr_t)p;
    if (!b || (b & ((1ull << 30) - 1)) || b > (1ull << 39) - blk)
        die("Android 即时存档地址：窗口加命令记录区不符合 39 位 / 1 GB 对齐契约");
    if (laddered)
        SNAP_LOG("即时存档地址：确定基址第 %u 档 窗口 %#llx 命令记录区 %#llx +%llu MB", rung, (unsigned long long)b,
            (unsigned long long)(b + S2A_WIN_SIZE), (unsigned long long)(CMD_ARENA >> 20));
    else
        SNAP_LOG("【黄】即时存档地址：确定基址各档都占不到，退回任意放 窗口 %#llx 命令记录区 %#llx", (unsigned long long)b, (unsigned long long)(b + S2A_WIN_SIZE));
    g_ca_base = b + S2A_WIN_SIZE; g_ca_cut = 1; g_va_cap = SNAP_VP_ARENA;
    g_mod_base = g_ca_base + CMD_ARENA + SNAP_VP_ARENA;
    return b;
}

int s2a_window_ok(void) { return g_ok; }
void s2a_window_get(uint64_t *base, uint64_t *size) { *base = g_base; *size = g_size; }

typedef void (*map_reader)(uint64_t lo, uint64_t hi, const char prot[4], void *arg);

static int hex_address(const char **text, uint64_t *value) {
    const char *p = *text;
    uint64_t n = 0;
    unsigned count = 0;
    for (;;) {
        unsigned char c = (unsigned char)*p;
        unsigned d = c >= '0' && c <= '9' ? c - '0' :
            c >= 'a' && c <= 'f' ? c - 'a' + 10 : 16;
        if (d == 16) break;
        if (count++ == 16) return EOVERFLOW;
        n = (n << 4) | d;
        p++;
    }
    if (!count) return EINVAL;
    *text = p;
    *value = n;
    return 0;
}

// 只读内核 maps 的前几个字段，不分配堆内存；路径再长也不影响地址段解析。
static int read_maps(map_reader visit, void *arg) {
    int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno;
    char buf[4096], line[80];
    size_t len = 0;
    int error = 0;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { if (n < 0) error = errno; break; }
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] != '\n') {
                if (len < sizeof line - 1) line[len++] = buf[i];
                continue;
            }
            line[len] = 0;
            const char *p = line;
            uint64_t lo, hi;
            if (hex_address(&p, &lo) || *p++ != '-' || hex_address(&p, &hi) ||
                *p++ != ' ' || hi <= lo || strlen(p) < 4) { error = EIO; goto done; }
            visit(lo, hi, p, arg);
            len = 0;
        }
    }
    if (len) error = EIO;
done:
    close(fd);
    return error;
}

__attribute__((constructor(101))) static void vawin_reserve(void) {
    const char *e = getenv("S2A_VAWIN_NORESERVE");
    if (e && *e == '1') {
        LOG("Android 地址窗口：诊断禁用持有，不能启动游戏");
        return;
    }
    void *base = (void *)(uintptr_t)snap_win_reserve();   // 即时存档地址（占的是整 S2A_WIN_SIZE）；开关关且不是恢复局时回 0、不打行，下面照原来占
    // 先按最大值 75 GiB 保留（别名区上限不定 + Switch 2 大堆的款要这么多，s2a_window.h）；保留不到退回 72 GiB：
    //   只有那类款起不来（布局失败行写明窗口和需求），其余款的布局与原先相同。两次都不到就不持有窗口。
    uint64_t want = S2A_WIN_SIZE;
    int error = base ? 0 : plat_vm_reserve(want, 1ull << 30, 1ull << 39, &base);
    if (error) {
        LOG("【红】Android 地址窗口：%llu GiB 保留失败 errno=%d，退回 %llu GiB", (unsigned long long)(want >> 30), error,
            (unsigned long long)(S2A_WIN_SIZE_MIN >> 30));
        want = S2A_WIN_SIZE_MIN;
        error = plat_vm_reserve(want, 1ull << 30, 1ull << 39, &base);
    }
    if (error) {
        LOG("【红】Android 地址窗口：%llu GiB 保留失败 errno=%d，不再回退", (unsigned long long)(want >> 30), error);
        return;
    }
    uint64_t b = (uint64_t)(uintptr_t)base;
    if (!b || (b & ((1ull << 30) - 1)) || b > (1ull << 39) - want)
        die("Android plat_vm_reserve 返回不符合 39 位 / 1 GB 对齐契约的窗口");
    // 所有权留到进程退出或 layout 主动 trim。不能像能力探针那样立刻 munmap。
    g_base = b;
    g_size = g_res = want;
    g_ok = 1;
    LOG("Android 所有游戏初始窗口已持有 [%#llx, %#llx)，%llu MiB；非不定款按原布局 trim；客体地址约束 39 位（非宿主 VA 位宽）",
        (unsigned long long)b, (unsigned long long)(b + g_size), (unsigned long long)(g_size >> 20));
    BOOT_MARK("Android 动态库装载 → 持有 guest 窗口");
}

uint64_t s2a_window_spare(void) {
    // 窗口尾部 trim 还回系统的部分；窗口以上的空洞未逐段统计（main 的 vawin.c 在非 Android 路径做），
    // 这里给保守值，lowva 只会更早进入限制模式，不会越界使用。
    return g_ok ? g_res - g_size : 0;
}

void s2a_window_trim(uint64_t size) {
    if (!g_ok || size >= g_size) return;
    size_t pg = plat_page_size();
    if (!size || !pg || size % pg) die("Android 窗口收尾大小不合法");
    if (munmap((void *)(uintptr_t)(g_base + size), g_size - size))
        die("Android 窗口收尾失败 errno=%d", errno);
    LOG("Android 窗口收到前 %llu MB，尾部 %llu MB 归还系统",
        (unsigned long long)(size >> 20), (unsigned long long)((g_size - size) >> 20));
    g_size = size;
}

void s2a_window_resident(uint64_t *resident, uint64_t *paged_out) {
    unsigned char vec[4096];
    uint64_t pg = plat_page_size(), total = 0;
    *resident = *paged_out = 0;
    if (!g_ok || !pg) return;
    for (uint64_t a = g_base; a < g_base + g_size;) {
        uint64_t n = g_base + g_size - a;
        if (n > sizeof vec * pg) n = sizeof vec * pg;
        if (mincore((void *)(uintptr_t)a, n, vec)) {
            LOG("【红】Android 窗口常驻读取失败 errno=%d；本次读数无效", errno);
            return;
        }
        for (uint64_t i = 0; i < n / pg; i++) total += (vec[i] & 1) ? pg : 0;
        a += n;
    }
    *resident = total;
    // Linux mincore 只报告常驻，不能区分未提交与换出；0 不代表实测没有换出。
}

struct map_range { uint64_t lo, hi, next, total, largest; unsigned count; };

static void count_range(uint64_t lo, uint64_t hi, const char prot[4], void *arg) {
    (void)prot;
    struct map_range *r = arg;
    if (hi <= r->lo || lo >= r->hi) return;
    if (lo < r->lo) lo = r->lo;
    if (hi > r->hi) hi = r->hi;
    if (lo > r->next) {
        uint64_t hole = lo - r->next;
        r->total += hole;
        if (hole > r->largest) r->largest = hole;
    }
    if (hi > r->next) r->next = hi;
    r->count++;
}

static int range_holes(struct map_range *r) {
    r->next = r->lo;
    int error = read_maps(count_range, r);
    if (error) return error;
    if (r->next < r->hi) {
        uint64_t hole = r->hi - r->next;
        r->total += hole;
        if (hole > r->largest) r->largest = hole;
    }
    return 0;
}

void s2a_low_holes(uint64_t *total, uint64_t *largest) {
    // 沿用调用方的「窗口以下 + trim 尾部」口径，不把它谎称 Android 全进程 VA 余量。
    struct map_range r = {.lo = 1ull << 32, .hi = g_ok ? g_base : 1ull << 39};
    *total = *largest = 0;
    if (range_holes(&r)) return;
    if (g_ok && g_size < g_res) {
        struct map_range tail = {.lo = g_base + g_size, .hi = g_base + g_res};
        if (range_holes(&tail)) return;
        r.total += tail.total;
        if (tail.largest > r.largest) r.largest = tail.largest;
    }
    *total = r.total;
    *largest = r.largest;
}

void s2a_fd_usage(int *open_n, uint64_t *soft, uint64_t *hard) {
    struct rlimit limits = {0};
    getrlimit(RLIMIT_NOFILE, &limits);
    *soft = limits.rlim_cur;
    *hard = limits.rlim_max;
    int n = 0, limit = limits.rlim_cur < 4096 ? (int)limits.rlim_cur : 4096;
    for (int fd = 0; fd < limit; fd++) if (fcntl(fd, F_GETFD) != -1) n++;
    *open_n = n;
}

// 客体内存文件后备的描述符（苹果：窗口整段换成一个临时文件，偏移 = 地址 − 窗口基址）。安卓恒回 -1：窗口的后备可能拆在两个描述符上
//   （backing.c 的 backing_part：堆头部用另一个 memfd），没有一个描述符能在偏移 0 覆盖整个窗口，而 snapshot.c 对「有后备文件」的假设正是这一点。
//   回 -1 时 snapshot.c 经映射读写（存 / 取内存块两处都处理了 -1）
int s2a_guest_fd(void) { return -1; }
uint64_t s2a_va_top(void) { return 0; } // Linux 没有 TASK_VM_INFO max_address；未测，不伪造 2^39。

void s2a_window_probe(const char *when) {
    if (!g_ok) { LOG("Android 窗口探测 [%s]：没有持有窗口", when); return; }
    struct map_range r = {.lo = g_base, .hi = g_base + g_size};
    int error = range_holes(&r);
    if (error) LOG("【红】Android 窗口探测 [%s]：maps 不可读 errno=%d", when, error);
    else LOG("Android 窗口探测 [%s]：%s，%u 段，缺口 %llu 字节", when,
        r.total ? "【红】不完整" : "已持有范围完整", r.count, (unsigned long long)r.total);
}

void s2a_low_tags(char *out, size_t cap) {
    uint64_t total, largest;
    s2a_low_holes(&total, &largest);
    snprintf(out, cap, "Android maps：窗口以下及归还尾部空洞 %llu MB，最大 %llu MB；无 Mach 用途标签",
        (unsigned long long)(total >> 20), (unsigned long long)(largest >> 20));
}

static void map_total(uint64_t lo, uint64_t hi, const char prot[4], void *arg) {
    (void)prot;
    uint64_t *total = arg;
    uint64_t n = hi - lo;
    if (g_ok && hi > g_base && lo < g_base + g_size) {
        uint64_t left = lo > g_base ? lo : g_base;
        uint64_t right = hi < g_base + g_size ? hi : g_base + g_size;
        n -= right - left;
    }
    *total += n;
}
void s2a_vm_top(const char *when) {
    uint64_t total = 0;
    int error = read_maps(map_total, &total);
    if (error) LOG("Android 窗口外 maps [%s]：读数不可用 errno=%d", when, error);
    else LOG("Android 窗口外 maps [%s]：已映射 %llu MB（虚拟地址，不是 RSS；无 Mach 标签）",
        when, (unsigned long long)(total >> 20));
}
void s2a_vm_low(const char *when) {
    char text[256];
    s2a_low_tags(text, sizeof text);
    LOG("地址余量 [%s]：%s", when, text);
}
void s2a_oom_dump(const char *when) { s2a_window_probe(when); s2a_vm_low(when); s2a_vm_top(when); }

static pthread_once_t g_watch_once = PTHREAD_ONCE_INIT;
static void *va_watch(void *arg) {
    (void)arg;
    for (;;) {
        sleep(30); s2a_vm_low("Android 心跳");
        uint64_t cb, cu, vu;
        s2a_snap_arena_get(&cb, &cu, &vu);
        if (cb) LOG("即时存档地址：命令记录区已切 %llu MB、虚拟池区已切 %llu MB", (unsigned long long)(cu >> 20), (unsigned long long)(vu >> 20));
    }
    return NULL;
}
static void start_watch(void) {
    pthread_t thread;
    int error = pthread_create(&thread, NULL, va_watch, NULL);
    if (error) LOG("Android 地址巡检线程启动失败 errno=%d", error);
    else pthread_detach(thread);
}
void s2a_va_watch_start(void) { pthread_once(&g_watch_once, start_watch); }
