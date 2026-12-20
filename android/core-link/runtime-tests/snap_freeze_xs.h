// snap_freeze_test.c 与 snap_freeze_xs.c 共用的切栈槽替身（字段同 runtime/src/xstack.c / fault.c 的 xs_slot）
#pragma once
#include <pthread.h>
#include <stdint.h>
struct fix_xs_slot { uint64_t cur, top, bottom, gtop; };
extern pthread_key_t g_fix_xs_key;
