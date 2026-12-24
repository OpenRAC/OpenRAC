/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's closest point on a segment, the front end's, in C: the decompilation has it as
 * inline VU0 assembly in a function that says nothing of its parameters
 * and result. In hostgen.json "ps2_float". */
#include "common.h"
#include "vu0.h"

/* Writes the point of the segment from start to end that is closest to point, with start's w, and
 * returns how far along it is, before the cut to 0..1. */
f32 func_003D2D40(void *out, void *start, void *end, void *point) {
    vu0_v4 a = *(vu0_v4 *)((u32)start & ~15u);
    vu0_v4 b = *(vu0_v4 *)((u32)end & ~15u);
    vu0_v4 p = *(vu0_v4 *)((u32)point & ~15u);
    f32 one = 0.0f + 1.0f;
    f32 length;
    f32 dot;
    f32 along;
    f32 cut;

    b.x = b.x - a.x;
    b.y = b.y - a.y;
    b.z = b.z - a.z;
    p.x = p.x - a.x;
    p.y = p.y - a.y;
    p.z = p.z - a.z;
    length = b.x * b.x + b.y * b.y;
    length = length + one * (b.z * b.z);
    dot = b.x * p.x + b.y * p.y;
    dot = dot + one * (b.z * p.z);
    along = 0.0f + dot / length;
    cut = fmax_asm(fmin_asm(along, 1.0f), 0.0f);
    a.x = b.x * cut + a.x * 1.0f;
    a.y = b.y * cut + a.y * 1.0f;
    a.z = b.z * cut + a.z * 1.0f;
    *(vu0_v4 *)((u32)out & ~15u) = a;

    return along;
}
