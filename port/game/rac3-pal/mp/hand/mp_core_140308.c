/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The movie decoder's store of a block without a prediction in the multiplayer program (hand-written
 * assembly), in C. */
#include "common.h"

/* Writes a macroblock's six blocks of 64 samples as bytes, each held to 0 to 255. */
void func_00140308(u8* dst, const s16* samples) {
    s32 i;

    for (i = 0; i < 6 * 64; i++) {
        s32 sample = samples[i];

        dst[i] = sample < 0 ? 0 : sample > 255 ? 255 : sample;
    }
}
