/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The front end's component-wise absolute value, in C: the decompilation has it as matching C
 * made of VU0 inline assembly, which the host does not run, so this is an override. */
#include "common.h"

/* Writes |src| to dst, all four lanes (quadword addresses, the low bits dropped). */
void func_0038CDE8(void *dst, void *src) {
    f32 *s = (f32 *)((u32)src & ~15u);
    f32 *d = (f32 *)((u32)dst & ~15u);
    f32 v[4];
    s32 i;

    for (i = 0; i < 4; i++) {
        v[i] = __builtin_fabsf(s[i]);
    }
    for (i = 0; i < 4; i++) {
        d[i] = v[i];
    }
}
