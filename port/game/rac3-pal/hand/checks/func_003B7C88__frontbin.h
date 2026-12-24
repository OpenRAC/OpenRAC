// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The options menu's frame: which page it is on, how it was opened, and calls that say yes or no. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    W32(0x001D8A40, mixed_(8)), W8(0x001D5BDD, mixed_(2)), W8(0x001D5BDC, mixed_(2)), W8(0x001D8AB8, mixed_(2));
    W32(0x001D4CE8, mixed_(2)), W32(0x001D5B74, mixed_(2));
    (void)a;
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) mixed_(3)
/* The disc calls func_003B5028 with the address of the switch's case still in $a0, the C with its own argument: neither it
 * nor func_003B4FD0, all it calls, reads $a0. */
#define TAKES_NOTHING(at) ((at) == 0x003B5028)
