/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's rotation matrix from three angles, the boot program's copy: hand-written VU0 assembly in the
 * decompilation, written from what the routine does, in hostgen.json "ps2_float". */
#include "common.h"
#include "vu0.h"

#define PI 3.141592741e+00f
#define HALF_PI 1.570796371e+00f

/* The routine's sine: the angle is first folded into [-pi/2, pi/2], then a ninth degree series. */
static f32 series_sine(f32 x) {
    f32 x2, x3, x5, x7, x9, sum;

    if (!(x < HALF_PI)) {
        x = PI - x;
    } else if (x < -HALF_PI) {
        x = -PI - x;
    }

    x2 = x * x;
    sum = x + 0.0f;
    x3 = x * x2;
    x5 = x3 * x2;
    x7 = x5 * x2;
    x9 = x7 * x2;
    sum = sum + x3 * -1.666665673e-01f;
    sum = sum + x5 * 8.333025500e-03f;
    sum = sum + x7 * -1.980741363e-04f;
    return sum + x9 * 2.601886990e-06f;
}

/* Takes each of the three rows v through the turn m: m0 v.x + m1 v.y + m2 v.z. */
static void turn(vu0_v4 *v, vu0_v4 m0, vu0_v4 m1, vu0_v4 m2) {
    s32 i;

    for (i = 0; i < 3; i++) {
        vu0_v4 r;

        r.x = m0.x * v[i].x + m1.x * v[i].y + m2.x * v[i].z;
        r.y = m0.y * v[i].x + m1.y * v[i].y + m2.y * v[i].z;
        r.z = m0.z * v[i].x + m1.z * v[i].y + m2.z * v[i].z;
        r.w = m0.w * v[i].x + m1.w * v[i].y + m2.w * v[i].z;
        v[i] = r;
    }
}

/* Writes to out the 4x4 matrix that turns about z, then y, then x, by the angles at angles (x, y,
 * z, in [-pi, pi]). An angle whose bits are all zero is left out. */
void func_0038D728(void *out, void *angles) {
    const u32 *bits = (const u32 *)angles;
    const f32 *angle = (const f32 *)angles;
    vu0_v4 row[4] = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f},
                     {0.0f, 0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    u32 d = (u32)out & ~15u;
    s32 i;

    if (bits[2] != 0) {
        f32 s = series_sine(angle[2]);
        f32 c = series_sine(angle[2] + HALF_PI);

        row[0].x = 0.0f + c;
        row[0].y = 0.0f + s;
        row[1].x = 0.0f - s;
        row[1].y = 0.0f + c;
    }

    if (bits[1] != 0) {
        f32 s = series_sine(angle[1]);
        f32 c = series_sine(angle[1] + HALF_PI);
        vu0_v4 m0 = {0.0f + c, 0.0f, 0.0f - s, 0.0f};
        vu0_v4 m1 = {0.0f, 0.0f + 1.0f, 0.0f, 0.0f};
        vu0_v4 m2 = {0.0f + s, 0.0f, 0.0f + c, 0.0f};

        turn(row, m0, m1, m2);
    }

    if (bits[0] != 0) {
        f32 s = series_sine(angle[0]);
        f32 c = series_sine(angle[0] + HALF_PI);
        vu0_v4 m0 = {0.0f + 1.0f, 0.0f, 0.0f, 0.0f};
        vu0_v4 m1 = {0.0f, 0.0f + c, 0.0f + s, 0.0f};
        vu0_v4 m2 = {0.0f, 0.0f - s, 0.0f + c, 0.0f};

        turn(row, m0, m1, m2);
    }

    for (i = 0; i < 4; i++) {
        *(vu0_v4 *)(d + i * 16) = row[i];
    }
}
