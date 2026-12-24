/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's vector scale of frontbin (the front end's program), in C: VU0
 * macro-mode assembly in the decompilation (src/frontbin/38CDB8.c). Written from what the routine's
 * instructions do; vectors are whole quadwords (the low four address bits are ignored). */
#include "common.h"
#include "vu0.h"

/* Writes `v` with x, y and z scaled by `scale` to `out`; w is copied. */
void func_0038CE20(void* out, void* v, f32 scale) {
    vu0_v4 r = *(vu0_v4*)((u32)v & ~15u);

    r.x = r.x * scale;
    r.y = r.y * scale;
    r.z = r.z * scale;
    *(vu0_v4*)((u32)out & ~15u) = r;
}
