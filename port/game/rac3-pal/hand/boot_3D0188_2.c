/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's slot-list removal of the boot program, in C: hand-written assembly in the
 * decompilation. */
#include "common.h"

extern u32 D_001DA660;

/* Takes slot `id` out of each listed entry's four-nibble list: the later slots move down one and
 * 0xF fills the top. An entry left with no slots is marked. */
void func_003D0DC0(u16 *ids, u16 *end, s32 id) {
    u32 v = 0;

    while (ids != end) {
        u8 *entry = (u8 *)D_001DA660 + (*ids++ << 6);

        v = *(u16 *)(entry + 54);
        if ((v & 0xF) == (u32)id) {
            v = (v >> 4) | 0xF000;
        } else if ((v & 0xF0) == (u32)(id << 4)) {
            v = ((v >> 4) & 0xFF0) | ((v & 0xF) | 0xF000);
        } else if ((v & 0xF00) == (u32)(id << 8)) {
            v = ((v >> 4) & 0xF00) | ((v & 0xFF) | 0xF000);
        } else if ((v & 0xF000) == (u32)(id << 12)) {
            v = v | 0xF000;
        } else {
            continue;
        }
        *(u16 *)(entry + 54) = v;
        if (v == 0xFFFF) {
            entry[53] = 1;
        }
    }
}
