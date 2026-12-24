/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's quaternion about one axis, of the boot program: hand-written VU0 assembly, in C.
 * In hostgen.json "ps2_float". */
#include "common.h"
#include "vu0.h"

extern f32 func_0038D478(f32 angle); /* cosine */
extern f32 func_0038D490(f32 angle); /* sine */

/* Writes the quaternion of the turn by -angle about axis 0 (x), 1 (y) or any other (z). The half
 * angle's sine and cosine come from the whole angle's; which of them is taken from the root
 * depends on the cosine's sign, to keep the divisor away from zero. */
void func_0038DB30(void *out, s32 axis, f32 angle) {
    f32 sine = -func_0038D490(angle);
    f32 cosine = func_0038D478(angle);
    f32 twice = cosine + cosine;
    f32 root = __builtin_sqrtf(__builtin_fabsf(__builtin_fabsf(twice) + 2.0f));
    f32 half = 0.0f + 0.5f;
    f32 divisor = 0.0f + root;
    f32 part;
    vu0_v4 q = {0.0f, 0.0f, 0.0f, 0.0f};
    union {
        f32 f;
        s32 i;
    } sign;

    sign.f = twice;

    if (sign.i >= 0) {
        q.w = half * root;
        part = 0.0f + sine / divisor;
    } else {
        part = half * root;
        q.w = 0.0f + sine / divisor;
    }

    if (axis == 0) {
        q.x = part;
    } else if (axis == 1) {
        q.y = part;
    } else {
        q.z = part;
    }

    *(vu0_v4 *)((u32)out & ~15u) = q;
}
