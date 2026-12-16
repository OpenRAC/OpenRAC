/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's WAD decompressor (hand-written assembly, as Going Commando's 0x0029D4D0:
 * rac2/host/wad.c): the boot program's 0x003A0B60, frontbin's 0x003A0760 and each level's copy
 * (rac3-decomp's catalogue row func_003A0760, which hostgen names func_L01_00436F60 after Veldin's place). It unpacks the stream at
 * its first argument to its second, through the scratchpad by DMA. Translated from its
 * instructions it wrote another picture of the stream (the level loading screen's pack at
 * 0x006F3000 began with zeros where the stream's own table is), so the port's routine every game
 * shares does it in memory. */
#include "game/common/lib/wad_routine.h"
#include "pal60_data.h"
#include "rac3_version.h"

/* Unpacks the WAD stream at `source` to `destination` for the boot program's copy; returns the
 * bytes written. */
int func_003A0B60(int source, int destination) {
    return openrac_wad_routine(source, destination, "Up Your Arsenal");
}

/* Unpacks a WAD stream for frontbin's copy, as func_003A0B60 does. */
int func_003A0760__frontbin(int source, int destination) {
    return openrac_wad_routine(source, destination, "Up Your Arsenal");
}

/* Unpacks a WAD stream for each single-player level's copy, as func_003A0B60 does; a gameplay
 * file's 50 Hz numbers become NTSC-U's. */
int func_L01_00436F60(int source, int destination) {
    const int written = openrac_wad_routine(source, destination, "Up Your Arsenal");

    rac3_pal60_settings((gaddr)source, (gaddr)destination, RAC3_PAL60_BUFFER);

    return written;
}
