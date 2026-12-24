// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// The copy of the text (func_0011BB58 is not run) with "%d" and "%1x", and ten numbers or fewer.
inline void text_of_numbers(const uint32_t* a) {
    // func_L03_0044DB30 is not run: the digits it leaves on the stack.
    const uint32_t digits = rnd(4) ? 0x00313233 : rnd(2) ? 0x34353637 : 0;

    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        W32(p, digits);
    }

    const uint32_t count = 1 + rnd(12);
    uint32_t at = 0x70000000, next = 0;

    for (uint32_t i = 0; i <= count; ++i) {
        W32(a[2] + 8 * i, i < count ? rnd(1000) : ~0u);
        W32(a[2] + 8 * i + 4, 0);
    }

    for (uint32_t i = rnd(20); i > 0; --i) {
        const uint32_t kind = rnd(4);

        if (kind == 0 && next < count && next < 10) {
            W8(at++, '%');
            W8(at++, 'd');
            ++next;
        } else if (kind == 1) {
            W8(at++, '%');
            W8(at++, '0' + rnd(count < 10 ? count : 10));
            W8(at++, 'd');
        } else {
            W8(at++, 'a' + rnd(26));
        }
    }

    W8(at, 0);
}

#define SEED(a) text_of_numbers(a)
