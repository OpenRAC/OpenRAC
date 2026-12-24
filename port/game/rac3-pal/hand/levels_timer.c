/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's two countdowns of the levels' shared code, in C: hand-written assembly in the
 * decompilation (ASM_FUNC in src/levels/shared/gameplay/fast_subtract_rotations_cf.c, one copy in each level), which no C
 * compiles to. Each function was written from what the routine's instructions do, in their order;
 * the float one is in hostgen.json "ps2_float", so that the EE FPU's compare and subtract agree.
 * handdiff.py checks each against hostgen's translation of the retail routine. */
#include "common.h"

extern f32 D_001D5324; /* the frame's time in seconds */

/* A countdown byte: 1 when it is already 0 (left as it is), else it goes down by one and the result
 * is 0 while it stays above zero and 2 when it reaches it. */
s32 func_L01_0040E020(void *counter) {
    s32 v = *(u8 *)counter;

    if (v == 0) {
        return 1;
    }
    if (v < 1) {
        v = 1;
    }
    v = v - 1;
    *(u8 *)counter = v;
    if (v > 0) {
        return 0;
    }
    return 2;
}

/* timer_tick_seconds: a float timer goes down by the frame's time. While more than that is left it
 * keeps the rest and the result is 0; otherwise it is cleared and the result is -2, or -1 when it
 * held zero or less (its bits as a word, read before the clear). */
s32 func_L01_0040E050(void *timer) {
    f32 dt = D_001D5324;
    f32 t = *(f32 *)timer;
    union {
        f32 f;
        s32 i;
    } u;

    if (t <= dt) {
        u.f = t;
        *(s32 *)timer = 0;
        return (u.i < 1) - 2;
    }
    *(f32 *)timer = t - dt;
    return 0;
}
