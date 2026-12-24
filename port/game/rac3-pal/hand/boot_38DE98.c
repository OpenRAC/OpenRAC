/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's angle helpers of the boot program, in C: hand-written FPU assembly in the
 * decompilation (ASM_FUNC in src/boot_elf/text/38DE98.c). Each was written from what the routine's
 * instructions do, operation for operation, so that hostgen.json "ps2_float" gives the EE FPU's
 * rounding. */
#include "common.h"

#define PI 3.1415927f

/* Brings a sum of two angles back by one turn (two half turns) when it left [-pi, pi). Both tests
 * are made on the value before either correction. */
static inline f32 wrap_once(f32 angle) {
    s32 high = !(angle < PI);
    s32 low = angle < -PI;

    if (high) {
        angle = angle - PI;
        angle = angle - PI;
    }
    if (low) {
        angle = angle + PI;
        angle = angle + PI;
    }
    return angle;
}

/* a + b, for two angles in radians. */
f32 func_0038DE98(f32 a, f32 b) {
    return wrap_once(a + b);
}

/* a - b, for two angles in radians. */
f32 func_0038DEE0(f32 a, f32 b) {
    return wrap_once(a - b);
}

/* Any angle brought into [-pi, pi): counts the whole turns in angle / 2pi + 0.5, rounded down. */
f32 func_0038DF28(f32 angle) {
    union {
        f32 f;
        s32 i;
    } t;
    f32 turns = angle * 0.15915494f;
    s32 whole;

    turns = turns + 0.5f;

    /* Truncate, then take one more off a negative value: its floor. */
    t.f = turns;
    whole = (t.i >> 31) + (s32)turns;

    return (turns - (f32)whole - 0.5f) * 6.2831855f;
}
