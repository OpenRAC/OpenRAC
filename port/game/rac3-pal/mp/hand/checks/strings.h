// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* func_00120420 and func_001209C0: short strings at any address, and a character or a length. One
 * character in two is somewhere in its string once at most, past the first words. */
static uint32_t text_(uint32_t at, uint32_t length) {
    for (uint32_t i = 0; i < length; ++i) {
        W8(at + i, 1 + rnd(4));
    }
    W8(at + length, 0);
    return at;
}

static void seed_(uint32_t* a) {
    a[0] = text_(0x01810000u + rnd(64), rnd(3) ? rnd(70) : rnd(4));
    if (ENTRY == 0x00120420) {
        a[1] = rnd(2) ? rnd(6) : 9;
        if (a[1] == 9) {
            W8(a[0] + rnd(80), 9);
        }
        a[1] |= rnd(4) << 8;
    } else {
        a[1] = text_(0x01820000u + rnd(64), rnd(3) ? rnd(70) : rnd(4));
        a[2] = rnd(80);
    }
}

#define SEED(a) seed_(a)
