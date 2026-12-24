/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's sphere query of frontbin, in C: hand-written VU0 assembly (ASM_FUNC in
 * src/frontbin/3CFDD0.c). handdiff.py checks it against hostgen's translation of the retail
 * routine. */
#include "common.h"
#include "vu0.h"

extern u32 D_001DA660; /* the first of the 64-byte entries: a sphere, and four ids at +0x36 */
extern s32 D_001DA664; /* how many entries there are */

/* A VU0 result: a value with exponent 0 becomes a zero of the same sign. */
static float vu_result(float x) {
    union {
        float f;
        u32 u;
    } v;

    v.f = x;
    if ((v.u & 0x7F800000) == 0) {
        v.u &= 0x80000000;
    }

    return v.f;
}

/* Puts `id` in a free nibble (0xF) of each entry whose sphere overlaps `sphere`, and writes that
 * entry's index to `out`, until `out` reaches `end` or the entries run out. Returns where the next
 * index would go. */
u32 func_003D0880(u32 out, u32 end, s32 id, void *sphere) {
    u32 entry = D_001DA660;
    s32 left = D_001DA664;
    vu0_v4 s = *(vu0_v4 *)((u32)sphere & ~15);
    s32 index = -1;

    s.x = vu_result(s.x * 1024.0f);
    s.y = vu_result(s.y * 1024.0f);
    s.z = vu_result(s.z * 1024.0f);
    s.w = vu_result(s.w * 1024.0f);

    while (left > 0) {
        vu0_v4 other = *(vu0_v4 *)(entry & ~15);
        u16 *ids = (u16 *)(entry + 0x36);
        float x;
        float y;
        float z;
        float reach;
        float sum;
        union {
            float f;
            s32 i;
        } gap;
        u32 held;
        u32 mask;
        s32 shift;

        entry += 64;
        x = vu_result(s.x - other.x);
        y = vu_result(s.y - other.y);
        z = vu_result(s.z - other.z);
        index++;
        reach = vu_result(s.w + other.w);
        left--;
        x = vu_result(x * x);
        y = vu_result(y * y);
        z = vu_result(z * z);
        reach = vu_result(reach * reach);
        sum = vu_result(y + x);
        sum = vu_result(sum + 1.0f * z);
        gap.f = vu_result(sum - 1.0f * reach);

        if (gap.i >= 0) {
            continue;
        }

        held = *ids;
        if (held == 0xFFFF) {
            mask = 0xFFF0;
            shift = 0;
        } else if ((held & 0xFFF0) == 0xFFF0) {
            mask = 0xFF0F;
            shift = 4;
        } else if ((held & 0xFF00) == 0xFF00) {
            mask = 0xF0FF;
            shift = 8;
        } else if ((held & 0xF000) == 0xF000) {
            mask = 0x0FFF;
            shift = 12;
        } else {
            continue;
        }

        *(u16 *)out = (u16)index;
        out += 2;
        *ids = (u16)((held & mask) | ((u32)id << shift));
        if (out == end) {
            break;
        }
    }

    return out;
}
