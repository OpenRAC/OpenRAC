/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's hand-written routines of the levels' shared unit L01_0040F598 (ASM_FUNC), in C:
 * a product of two packed colours (MMI) and a side-of-plane test (VU0). handdiff.py checks each
 * against hostgen's translation of the retail routine. */
#include "common.h"
#include "vu0.h"

/* Multiplies the four bytes of a and b pairwise. Each product is limited to 0x7FFF, then shifted
 * right by 7, and its low byte is kept. */
s32 func_L01_0040F598(s32 a, s32 b) {
    u32 result = 0;
    s32 i;

    for (i = 0; i < 32; i += 8) {
        s32 product = (s32)(((u32)a >> i) & 0xFF) * (s32)(((u32)b >> i) & 0xFF);

        if (product > 0x7FFF) {
            product = 0x7FFF;
        }
        result |= (u32)((product >> 7) & 0xFF) << i;
    }

    return (s32)result;
}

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

/* 1 when (point - origin) dot normal is not negative (by its sign bit), else 0. */
s32 func_L01_0040F5B8(void *point, void *origin, void *normal) {
    vu0_v4 p = *(vu0_v4 *)((u32)point & ~15);
    vu0_v4 o = *(vu0_v4 *)((u32)origin & ~15);
    vu0_v4 n = *(vu0_v4 *)((u32)normal & ~15);
    float x = vu_result(p.x - o.x);
    float y = vu_result(p.y - o.y);
    float z = vu_result(p.z - o.z);
    float sum;
    union {
        float f;
        u32 u;
    } dot;

    x = vu_result(x * n.x);
    y = vu_result(y * n.y);
    z = vu_result(z * n.z);
    sum = vu_result(x + y);
    dot.f = vu_result(sum + 1.0f * z);

    return 1 - (s32)(dot.u >> 31);
}
