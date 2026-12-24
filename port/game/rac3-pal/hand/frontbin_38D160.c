/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's two-argument arctangent of frontbin (hand-written FPU and VU0 assembly in
 * src/frontbin/38D160.c), in C, written from what the instructions do, operation for operation;
 * handdiff.py checks it against hostgen's translation of the retail routine. */
#include "common.h"
#include "vu0.h"

#define SERIES_LOW 0x001D7260   /* the series' coefficients for x, x^3, x^5, x^7 */
#define SERIES_HIGH 0x001D7270  /* and for x^9 .. x^15 */
#define QUADRANTS 0x001D7280    /* a (factor, offset) pair per octant */

/* The angle of (x, y): pi/4 plus an odd series in (small - big) / (small + big), then mirrored
 * into the octant; 0 for (0, 0). VU0 keeps leftovers, which no caller reads. */
f32 func_0038D160(f32 x, f32 y) {
    const f32 *low = (const f32 *)SERIES_LOW;
    const f32 *high = (const f32 *)SERIES_HIGH;
    const f32 *octant;
    f32 small = fabs_asm(x);
    f32 big = fabs_asm(y);
    f32 diff = small - big;
    u32 swapped = *(u32 *)&diff >> 31;
    f32 t;
    f32 sum;
    f32 t2, t3, t4, t8, t5, t7;
    f32 p0, p1, p2, p3, q0, q1, q2, q3;
    f32 acc;
    f32 angle;

    /* small is the smaller magnitude; the sign of |x| - |y| says which it is. */
    if (!swapped) {
        small = fabs_asm(y);
        big = fabs_asm(x);
    }

    if (big <= 0.0f) {
        return 0.0f;
    }

    diff = small - big;
    sum = small + big;
    t = diff / sum;
    octant = (const f32 *)(QUADRANTS + (swapped << 3) + ((*(u32 *)&y >> 31) << 4) + ((*(u32 *)&x >> 31) << 5));

    t2 = t * t;
    t3 = (0.0f + t) * t2;
    t4 = t2 * t2;
    t8 = t4 * t4;
    t5 = (0.0f + t) * t4;
    t7 = (1.0f * t) * t4;
    t7 = t7 * t2;

    p0 = t * t8;
    p1 = t3 * t8;
    p2 = t5 * t8;
    p3 = t7 * t8;
    q0 = t * low[0];
    q1 = t3 * low[1];
    q2 = t5 * low[2];
    q3 = t7 * low[3];
    p0 = p0 * high[0];
    p1 = p1 * high[1];
    p2 = p2 * high[2];
    p3 = p3 * high[3];

    acc = q0 + q1;
    acc = acc + 1.0f * q2;
    acc = acc + 1.0f * q3;
    acc = acc + 1.0f * p0;
    acc = acc + 1.0f * p1;
    acc = acc + 1.0f * p2;
    acc = acc + 1.0f * p3;

    angle = 0.7853981852531433f + acc;
    return angle * octant[0] + octant[1];
}
