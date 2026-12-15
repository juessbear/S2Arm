#pragma once
#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>

// 老内核（< 4.17）不认 MAP_FIXED_NOREPLACE、把它当提示；头文件缺定义时补内核值。
// 测试用：定义 S2A_TEST_NO_NOREPLACE 让该标志取 0，模拟老内核。
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#ifdef S2A_TEST_NO_NOREPLACE
#undef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Android-local primitives until the shared platform/plat.h migration lands.
// Returns errno values; never overwrites an existing mapping with MAP_FIXED.
int s2a_android_reserve(size_t size, size_t alignment, uint64_t limit, void **out);
// 只占地址（PROT_NONE），绝不覆盖已有映射。
// reserve_at：在 at 原址占 size。成功回 0 且 *out == at；参数非法回 EINVAL；任何一段被占回 EEXIST
//   （含老内核把映射放到别处，此时先放掉）；其余回 mmap 的 errno。失败时 *out = NULL、不留映射。
int s2a_android_reserve_at(uint64_t at, size_t size, void **out);
// reserve_ladder：对 i = 1..7 逐档在 (limit / 8) * i 调 reserve_at，跳过不对齐 alignment 与超出 limit 的档；
//   第一档成功回 0 且 *rung = i，全都不成回 ENOMEM。参数检查同 s2a_android_reserve。
int s2a_android_reserve_ladder(size_t size, size_t alignment, uint64_t limit, void **out, unsigned *rung);
int s2a_android_check_alias(int fd, size_t size);

#ifdef __cplusplus
}
#endif

