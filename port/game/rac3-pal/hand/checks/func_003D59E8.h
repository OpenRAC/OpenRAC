// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// the state word: any five low bits, sometimes negative
static void seed_(uint32_t*) {
    W32(0x22765C, rnd(2) ? rnd(64) : (rnd(2) ? 0x1F : 0x80000000u | rnd(64)));
}

#define SEED(a) seed_(a)
