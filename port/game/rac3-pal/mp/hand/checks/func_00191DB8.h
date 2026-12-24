// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* func_00191DB8: a key event with any modifiers, one in three a repeat, and a small key map with some
 * characters missing. When the search is not run, what it returns: a character, none or no entry. */
static void seed_(uint32_t* a) {
    W8(a[0] + 4, rnd(24));
    W16(a[0] + 8, rnd(4));
    W16(a[0] + 10, rnd(256));
    W16(a[0] + 12, 1 + rnd(3));
    a[2] = 1 + rnd(8);
    for (uint32_t i = 0; i < a[2]; ++i) {
        W16(a[1] + 10 * i, (3 * i + rnd(3)) << 8 | rnd(256));
        for (uint32_t k = 1; k < 5; ++k) {
            W16(a[1] + 10 * i + 2 * k, rnd(3) ? rnd(0x10000) : 0);
        }
    }
}

#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (rnd(3) ? rnd(0x10000) : rnd(2) ? 0u : 0x80000000u | rnd(256))
