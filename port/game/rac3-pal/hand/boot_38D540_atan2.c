/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's two-argument arctangent of the boot program, in C: hand-written FPU and VU0
 * assembly in the decompilation (ASM_FUNC in src/boot_elf/text/38D540.c). A polynomial in
 * (min - max) / (min + max) of the two magnitudes, then a sign and an offset for the octant.
 * Written from what the routine's instructions do, operation for operation; handdiff.py checks it
 * against hostgen's translation of the retail routine. */
#include "common.h"
#include "vu0.h"

/* A sign and an offset for each octant. */
typedef struct {
    f32 sign, offset;
} Octant;

extern vu0_v4 D_001D7260[2]; /* the coefficients of x, x^3, ..., x^15 */
extern Octant D_001D7280[8];

#define QUARTER_PI 0.785398185253143310546875f /* 0x3F490FDB */

static u32 sign_of(f32 v) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.f = v;
    return bits.u >> 31;
}

/* The arctangent of the two arguments by octant, 0 when both are zero. */
f32 func_0038D540(f32 a, f32 b) {
    vu0_v4 low = D_001D7260[0];
    vu0_v4 high = D_001D7260[1];
    f32 x, y, z, w, x2, y2, z2, w2, x4, y4, z4, w4;
    f32 y3, z5, w7, x9, x11, x13, x15, sum, one;
    f32 min, max, diff;
    const Octant* octant;

    min = fabs_asm(a);
    max = fabs_asm(b);
    diff = min - max;
    if (!sign_of(diff)) {
        min = fabs_asm(b);
        max = fabs_asm(a);
    }
    if (max <= 0.0f) {
        return 0.0f;
    }

    octant = &D_001D7280[sign_of(diff) + sign_of(b) * 2 + sign_of(a) * 4];

    /* The four lanes of the vector unit, each building one power of x. */
    x = (min - max) / (min + max);
    y = 0.0f + x;
    z = 0.0f + x;
    w = 1.0f * x;
    x2 = x * x;
    y2 = y * y;
    z2 = z * z;
    w2 = w * w;
    x4 = x2 * x2;
    y4 = y2 * y2;
    z4 = z2 * z2;
    w4 = w2 * w2;
    y3 = y * y2;
    z5 = z * z4;
    w7 = w * w4;
    w7 = w7 * w2;
    x9 = x * (x4 * x4);
    x11 = y3 * (y4 * y4);
    x13 = z5 * (z4 * z4);
    x15 = w7 * (w4 * w4);

    one = 0.0f + 1.0f;
    sum = x * low.x + y3 * low.y;
    sum = sum + one * (z5 * low.z);
    sum = sum + one * (w7 * low.w);
    sum = sum + one * (x9 * high.x);
    sum = sum + one * (x11 * high.y);
    sum = sum + one * (x13 * high.z);
    sum = sum + one * (x15 * high.w);

    return (QUARTER_PI + sum) * octant->sign + octant->offset;
}
