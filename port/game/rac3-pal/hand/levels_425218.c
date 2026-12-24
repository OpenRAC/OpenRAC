/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's loading of a matrix from a command list, whose matching C names a variable by
 * its place from $gp (D_L01_GP_3650), which hostgen has no address for. It is D_L01_001DFF00. */
#include "common.h"

typedef struct {
    u32 w[4];
} __attribute__((aligned(16))) Quad_00425218;

extern Quad_00425218 D_L01_001DFEC0[];
extern u32 D_L01_001DFF00;

/* Copies the four rows at list to D_L01_001DFEC0, and leaves where the list goes on. */
void func_L01_00425218(u32 list) {
    s32 row;

    for (row = 0; row < 4; row++) {
        D_L01_001DFEC0[row] = *(Quad_00425218 *)(list & ~15u);
        list += 16;
    }

    D_L01_001DFF00 = list;
}
