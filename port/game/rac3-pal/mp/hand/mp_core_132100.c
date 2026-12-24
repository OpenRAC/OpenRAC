/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* libgcc's float to unsigned int (__fixunssfsi) in the multiplayer program, in C: its units are not
 * translated (hostgen.json "skip"). It takes the number apart as IEEE 754 has it. */
#include "common.h"

/* x without its fraction: 0 for what is below 1 or no number, the highest one from 2^32 on. */
u32 func_00132100(f32 x) {
    union {
        f32 value;
        u32 bits;
    } number;

    s32 exponent;
    u32 fraction;

    number.value = x;
    exponent = (s32)(number.bits >> 23 & 0xFF) - 127;
    fraction = number.bits & 0x7FFFFF;

    if ((number.bits >> 31) != 0 || exponent < 0 || (exponent == 128 && fraction != 0)) {
        return 0;
    }
    if (exponent > 31) {
        return 0xFFFFFFFF;
    }
    fraction |= 0x800000; /* the 1 before the point, which is not written */
    return exponent < 23 ? fraction >> (23 - exponent) : fraction << (exponent - 23);
}
