/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A level routine (hand-written VU0 and MMI assembly, levels 31 and 36), in C: files a moby again
 * in the grid when the box of cells around its sphere has changed. */
#include "common.h"
#include "vu0.h"

/* The levels' copy of func_003C7958: moves a moby in the grid to the box of cells. */
extern void func_L31_00412928(u8 *moby, u32 box);

void func_L31_00412DF0(u8 *moby) {
    vu0_v4 sphere = *(vu0_v4 *)((u32)moby & ~15u);
    s32 x, y, radius, grid;
    u32 box;

    if (*(s8 *)(moby + 0x20) < 0) {
        return;
    }

    grid = *(s32 *)(moby + 0x98);
    (*(u16 *)(moby + 0xAC))++;

    if (grid == 0) {
        return;
    }

    x = (s32)sphere.x;
    y = (s32)sphere.y;
    radius = (s32)sphere.w;

    /* The low and high corners' cells, a byte each. */
    box = (((u32)x - (u32)radius) >> 14 & 0xFF) |
          ((((u32)y - (u32)radius) >> 14 & 0xFF) << 8) |
          ((((u32)x + (u32)radius) >> 14 & 0xFF) << 16) |
          ((((u32)y + (u32)radius) >> 14 & 0xFF) << 24);

    /* Retail compares the sign-extended word with the zero-extended box: one with the top bit set
     * never matches. */
    if ((s64)*(s32 *)(moby + 0xA4) == (s64)(u64)box) {
        return;
    }

    /* A low corner outside the grid. */
    if (box & 0xC0C0) {
        return;
    }

    func_L31_00412928(moby, box);
}
