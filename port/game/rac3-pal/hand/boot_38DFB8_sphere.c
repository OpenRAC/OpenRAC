/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's sphere visibility test of the boot program, in C: hand-written VU0 assembly in
 * the decompilation (ASM_FUNC in src/boot_elf/text/38DFB8.c). Written from what the routine's
 * instructions do, operation for operation; handdiff.py checks it against hostgen's translation
 * of the retail routine. */
#include "common.h"
#include "vu0.h"

/* [0..2]: the view's axes (the columns of its rotation), [3]: its position, with the world's scale
 * in w, [4..6]: the clipping factors, [7]: the far (x) and near (y) depths. */
extern vu0_v4 D_00225B80[8];

static u32 negative(f32 v) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.f = v;
    return bits.u >> 31;
}

/* Tests the sphere `sphere` (centre, radius in w) with the far limit `limit` against the view:
 * -1 when it is outside, 0 when it crosses the clipping planes, 1 when it is wholly inside. */
s32 func_0038E000(vu0_v4* sphere, f32 limit) {
    vu0_v4 s = *(vu0_v4*)((u32)sphere & ~15u);
    vu0_v4 view = D_00225B80[3];
    vu0_v4 row0 = D_00225B80[0];
    vu0_v4 row1 = D_00225B80[1];
    vu0_v4 row2 = D_00225B80[2];
    vu0_v4 size = D_00225B80[4];
    vu0_v4 side = D_00225B80[5];
    vu0_v4 spread = D_00225B80[6];
    vu0_v4 near = D_00225B80[7];
    f32 dx, dy, dz, x, y, z, zero, scaled_limit;
    f32 top, bottom, depth_top, depth_bottom, rx, ry, sx, sy, ex, ey, ox, oy;
    f32 outer_x, outer_y, inner_x, inner_y, in_near_x, in_near_y;

    zero = 0.0f + 0.0f;
    s.x = s.x * view.w;
    s.y = s.y * view.w;
    s.z = s.z * view.w;
    s.w = s.w * view.w;

    dx = s.x - view.x;
    dy = s.y - view.y;
    dz = s.z - view.z;
    depth_top = 0.0f + s.w;
    depth_bottom = 0.0f - s.w;

    x = row0.x * dx + row1.x * dy + row2.x * dz;
    y = row0.y * dx + row1.y * dy + row2.y * dz;
    z = row0.z * dx + row1.z * dy + row2.z * dz;

    scaled_limit = limit * view.w;
    rx = spread.x * s.w;
    ry = spread.y * s.w;
    top = depth_top + z;
    bottom = depth_bottom + z;
    sx = size.x * z;
    sy = size.y * z;
    x = fabs_asm(x);
    y = fabs_asm(y);
    ex = rx * spread.z;
    ey = ry * spread.z;

    /* Behind the eye or past the limit. */
    depth_top = zero - top;
    depth_bottom = scaled_limit - bottom;

    ox = sx * side.x;
    oy = sy * side.y;
    inner_x = x - rx;
    inner_y = y - ry;
    outer_x = x + ex;
    outer_y = y + ey;
    in_near_x = top - near.x;
    in_near_y = bottom - near.y;

    if (negative(depth_bottom) || !negative(depth_top)) {
        return -1;
    }

    inner_x = sx - inner_x;
    inner_y = sy - inner_y;
    outer_x = ox - outer_x;
    outer_y = oy - outer_y;

    if (negative(inner_y) || negative(inner_x)) {
        return -1;
    }
    if (negative(outer_y) || negative(in_near_y)) {
        return 0;
    }
    if (negative(outer_x) || !negative(in_near_x)) {
        return 0;
    }
    return 1;
}
