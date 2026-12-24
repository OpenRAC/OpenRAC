// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The subtitles of a scene: a few rows of start, end and five texts, around the scene's time. A text starts
   with one star (a line of its own), two (a title) or none (the subtitle, shown where they are on). For the
   boot program's function, the front end's and level 39's copy, which have their globals elsewhere. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const bool menu = ENTRY == 0x58A8B0;
    const uint32_t scene = menu ? 0x25CEC0 : 0x225700, options = menu ? 0x1A5810 : 0x143950, height = menu ? 0x240304 : 0x1D4BC4;
    const uint32_t rows = 0x01810000u, n = 1 + mixed_(6), time = 100 + mixed_(900), texts = n * 18;
    const uint32_t size = mixed_(700) | mixed_(500) << 16;
    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        W32(p, size);
    }
    W32(scene + 0x4C, mixed_(12) ? rows : 0), W32(scene + 0x34, time), W32(height, 448 + 64 * mixed_(2));
    W8(options + 0xB7, mixed_(8)), W8(options + 6, mixed_(3) != 0), W8(options + 0xAD, mixed_(2));
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t at = rows + 18 * i, near = mixed_(6);
        W16(at, time + (near ? 0 - mixed_(near < 3 ? 22 : 90) : mixed_(50))), W16(at + 2, time + (mixed_(8) ? mixed_(near == 2 ? 22 : 90) : 0u - mixed_(9)));
        for (uint32_t k = 0; k < 7; k++) {
            const uint32_t text = texts + 8 * (7 * i + k), stars = mixed_(3);
            if (4 + 2 * k < 18) {
                W16(at + 4 + 2 * k, text);
            }
            W8(rows + text, stars > 0 ? '*' : 'a'), W8(rows + text + 1, stars > 1 ? '*' : 'b'), W8(rows + text + 2, 0);
        }
    }
    (void)a;
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) mixed_(300)
