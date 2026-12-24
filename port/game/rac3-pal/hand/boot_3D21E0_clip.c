/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's segment clipper of the boot program, in C: hand-written VU0 assembly in the
 * decompilation.
 *
 * The arithmetic is written operation for operation (a multiply-add is the multiply, then the add). */
#include "common.h"

extern u32 D_001DA6F0;

/* Clips each segment of the scratchpad's list (pairs of points from 0x70000000, D_001DA6F0 of
 * them): each end moves along the segment by its distance to plane's side, less the offset in the
 * fourth lane of `offsets` for the first end and of the plane for the second. */
void func_003D21E0(void *offsets, void *plane) {
    f32 *a = (f32 *)((u32)offsets & ~15u);
    f32 *b = (f32 *)((u32)plane & ~15u);
    f32 first = a[3];
    f32 n[4];
    f32 *p = (f32 *)0x70000000;
    u32 count = D_001DA6F0;
    f32 ny, nz;
    s32 i;

    for (i = 0; i < 4; i++) {
        n[i] = b[i];
    }
    ny = 0.0f + n[1];
    nz = 0.0f + n[2];

    do {
        f32 p1[4], p2[4], d[3], near1[3], near2[3];
        f32 at1, along, at2, q;

        for (i = 0; i < 4; i++) {
            p1[i] = p[i];
        }
        count--;
        for (i = 0; i < 4; i++) {
            p2[i] = p[4 + i];
        }

        for (i = 0; i < 3; i++) {
            d[i] = p2[i] - p1[i];
        }
        at1 = n[0] * p1[0];
        at1 = at1 + ny * p1[1];
        at1 = at1 + nz * p1[2];
        along = n[0] * d[0];
        along = along + ny * d[1];
        along = along + nz * d[2];
        at2 = n[0] * p2[0];
        at2 = at2 + ny * p2[1];
        at2 = at2 + nz * p2[2];
        q = 1.0f / along;

        for (i = 0; i < 3; i++) {
            f32 acc1 = d[i] * first;
            f32 acc2 = d[i] * n[3];

            near1[i] = acc1 + d[i] * at1;
            near2[i] = acc2 + d[i] * at2;
        }
        for (i = 0; i < 3; i++) {
            f32 base = p1[i] + 0.0f;

            p1[i] = base - near1[i] * q;
        }
        for (i = 0; i < 3; i++) {
            f32 base = p2[i] + 0.0f;

            p2[i] = base - near2[i] * q;
        }

        for (i = 0; i < 4; i++) {
            p[i] = p1[i];
        }
        for (i = 0; i < 4; i++) {
            p[4 + i] = p2[i];
        }
        p += 8;
    } while (count != 0);

}
