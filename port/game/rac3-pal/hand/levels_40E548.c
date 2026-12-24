/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's sphere tests of the levels' shared unit L01_0040E548 (ASM_FUNC, VU0 macro
 * mode), in C. A sphere is a point with its radius in w. Each is written operation for operation,
 * in hostgen.json "ps2_float"; handdiff.py checks each against hostgen's translation of the retail
 * routine. */
#include "common.h"
#include "vu0.h"

typedef union {
    float f;
    s32 i;
} FloatBits;

/* 1 when the point is inside the sphere or on it. */
s32 func_L01_0040E590(void *point, void *sphere) {
    vu0_v4 p = *(vu0_v4 *)((u32)point & ~15);
    vu0_v4 s = *(vu0_v4 *)((u32)sphere & ~15);
    float x = p.x - s.x;
    float y = p.y - s.y;
    float z = p.z - s.z;
    float radius2 = s.w * s.w;
    float sum;
    FloatBits d;

    x = x * x;
    y = y * y;
    z = z * z;
    sum = x + y;
    d.f = sum + 1.0f * z;
    d.f = d.f - radius2;

    return d.i <= 0;
}

/* 1 when the two spheres overlap. */
s32 func_L01_0040E5D8(void *a, s32 b) {
    vu0_v4 p = *(vu0_v4 *)((u32)a & ~15);
    vu0_v4 q = *(vu0_v4 *)((u32)b & ~15);
    float x = p.x - q.x;
    float y = p.y - q.y;
    float z = p.z - q.z;
    float reach = p.w + q.w;
    float sum;
    FloatBits d;

    x = x * x;
    y = y * y;
    z = z * z;
    reach = reach * reach;
    sum = y + x;
    sum = sum + 1.0f * z;
    d.f = sum - 1.0f * reach;

    return d.i < 0;
}
