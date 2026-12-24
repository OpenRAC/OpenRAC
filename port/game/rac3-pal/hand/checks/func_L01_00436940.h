// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// quadword-aligned copies into the arena, short
static void seed_(uint32_t* a) {
    a[0] = arena();
    a[1] = rnd(8) == 0 ? 0 : rnd(64);
    a[2] = rnd(0x400) * 16;
}

#define SEED(a) seed_(a)
