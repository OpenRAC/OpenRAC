/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A helper of func_L39_00537B28 (its own file's) with the 60 Hz number of tables/pal60.tsv. The function's other
 * numbers are in its literals (pal60_c.tsv), which has no row for a helper. */
#include "common.h"

/* Lets go of what the object holds: its effect ends, it stops falling, and h34 counts 120 frames (100 at 50 Hz)
 * from there. */
static __inline__ void detach_00537B28(MineShotMobyMp* moby, MineShotVarsMp* vars) {
    moby->b20 = 1;
    if (vars->i68 != -1) {
        u8* effect = D_001FE020 + vars->i68 * 128;

        if (*(MineShotMobyMp**)(effect + 0xDC) == moby && effect[0xD0] != 0) {
            func_L39_005F3088(vars->i68);
        }
    }
    vars->i68 = -1;
    vars->h34 = 120;
    vars->vel.z = 0.0f;
}
