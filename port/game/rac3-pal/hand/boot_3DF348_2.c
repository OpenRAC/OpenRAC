/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's slot-list removal of the boot program, in C: hand-written assembly in the
 * decompilation. */
#include "common.h"

extern u32 D_001DA748;

/* Takes slot `id` out of each listed entry's four-nibble list: the later slots move down one and
 * 0xF fills the top. An entry left with no slots is marked. */
void func_003E15F0(u16 *ids, u16 *end, s32 id) {
    u32 v = 0;

    while (ids != end) {
        u8 *entry = (u8 *)D_001DA748 + (*ids++ << 5);

        v = *(u16 *)(entry + 30);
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
        *(u16 *)(entry + 30) = v;
        if (v == 0xFFFF) {
            entry[27] = 1;
        }
    }
}

/* The routines below that call flush() are VU0 code: written operation for operation and checked
 * with handdiff.py outside "ps2_float", as hostgen's translation uses the host's arithmetic. */
extern u32 D_001DA74C;

/* What a VU0 multiply-add leaves: a zero of the value's sign when its exponent is zero. */
static f32 flush(f32 x) {
    union {
        f32 f;
        u32 u;
    } v;

    v.f = x;
    if ((v.u & 0x7F800000) == 0) {
        v.u &= 0x80000000;
        return v.f;
    }
    return x;
}

/* Finds the table's entries whose sphere overlaps `sphere` and puts `id` in the first free nibble
 * (0xF) of each one's slot list; the entries' indices go to out, at most up to outEnd. Returns
 * the end of what was written. */
u32 func_003E1478(u16 *out, u16 *outEnd, s32 id, void *sphere) {
    f32 *s = (f32 *)((u32)sphere & ~15u);
    u8 *entry = (u8 *)D_001DA748 - 0x20;
    u8 *end = (u8 *)D_001DA74C;
    f32 centre[4];
    f32 one = flush(0.0f + 1.0f);
    s32 index = -1;
    s32 i;

    for (i = 0; i < 4; i++) {
        centre[i] = s[i];
    }

    for (;;) {
        f32 *e = (f32 *)((u32)(entry + 0x20) & ~15u);
        f32 d[3];
        f32 other[4];
        f32 radius, sum;
        u32 list;
        union {
            f32 f;
            s32 i;
        } test;

        for (i = 0; i < 4; i++) {
            other[i] = e[i];
        }
        entry += 0x20;
        if (entry == end) {
            break;
        }

        for (i = 0; i < 3; i++) {
            d[i] = flush(centre[i] - other[i]);
        }
        index++;
        radius = flush(centre[3] + other[3]);
        for (i = 0; i < 3; i++) {
            d[i] = flush(d[i] * d[i]);
        }
        radius = flush(radius * radius);
        sum = flush(d[1] + d[0]);
        sum = flush(sum + one * d[2]);
        test.f = flush(sum - one * radius);

        /* Apart unless the distance squared less the radii squared is negative. */
        if (test.i >= 0) {
            continue;
        }

        list = *(u16 *)(entry + 30);
        if ((list & 0xFFFF) == 0xFFFF) {
            list = (list & 0xFFF0) | id;
        } else if ((list & 0xFFF0) == 0xFFF0) {
            list = (list & 0xFF0F) | (id << 4);
        } else if ((list & 0xFF00) == 0xFF00) {
            list = (list & 0xF0FF) | (id << 8);
        } else if ((list & 0xF000) == 0xF000) {
            list = (list & 0x0FFF) | (id << 12);
        } else {
            continue;
        }
        *out++ = index;
        *(u16 *)(entry + 30) = list;
        if (out == outEnd) {
            break;
        }
    }

    return (u32)out;
}
