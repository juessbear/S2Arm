// snap_freeze_test.c 的切栈槽替身：thread.c 里 sw_xstack_pause_key / sw_xstack_slot_on_guest 是弱缺省（同一单元里不能再定义），
//   这里单独编一个单元给强定义，判据同 runtime/src/xstack.c sw_xstack_slot_on_guest（有客体栈 gtop，且没有切过栈的宿主调用 cur == top）
#include <pthread.h>
#include <stdint.h>
#include "snap_freeze_xs.h"

pthread_key_t g_fix_xs_key;
uint64_t sw_xstack_pause_key(void) { return (uint64_t)g_fix_xs_key; }
int sw_xstack_slot_on_guest(uint64_t slotp) { const struct fix_xs_slot *s = (const struct fix_xs_slot *)(uintptr_t)slotp; return s && s->gtop && s->cur == s->top; }
