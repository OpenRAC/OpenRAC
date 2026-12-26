/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank (NTSC-U): functions the NTSC decomp's catalogue (config/us/levels/functions.tsv)
 * lists apart where games/rac1's folds them into one, so the shared host C (port/game/rac1/host)
 * answers only the one games/rac1 names. Each answers as the function it is a copy of. Written in
 * this version's own names.
 */
#include "game_protos.h"
#include "openrac/game_host.h"

/* The levels' own copy of WadDecompress (level 0's 0x24D8D0; the executable's, FUN_0020b618, is answered in
 * port/game/rac1/host/hand.c): the same answer. */
int game_FUN_L00_0024d8d0(int src, int dst) {
    return game_FUN_0020b618(src, dst);
}

/* FUN_001f96f8 (n * a factor + 0.5, cut to an integer) is the last of three neighbours here and
 * reads 0x15ED68. This is the first, which reads 0x15ED60; PAL's name is the first's, so
 * rac1/host/variants.c has the other two. */
int func_L00_001FEEB0(int n) {
    const float half = 0.25f + 0.25f;

    return openrac_f2i(half + (float)n * GREF(float, 0x0015ED60u));
}
