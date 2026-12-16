/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* Up Your Arsenal (PAL) at NTSC-U's 60 Hz: its mode (pal60.c) and the numbers it reads as data
 * (pal60_data.c). */
#ifndef RAC3_PAL60_DATA_H
#define RAC3_PAL60_DATA_H

#include "openrac/guest.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The multiplayer executable, among the programs rac3_pal60_program knows: the others are the
 * runtime's overlays (a level's number, 100 the front end, -1 the boot program). */
#define RAC3_PAL60_MP_BOOT (-2)

/* Where the level loads read the gameplay file from: the single-player levels' (func_L01_00428098)
 * and the multiplayer ones' (func_L39_005A12B8) (seen in game code). The C that uses them includes
 * rac3_version.h itself: from this header, NTSC-U's program would find PAL's, beside it. */
#define RAC3_PAL60_BUFFER RAC3_ADDR(0x001D4B54u)
#define RAC3_PAL60_MP_BUFFER RAC3_MADDR(0x00240294u)

/* Keeps the game in its 60 Hz mode after each frame (pal60.c). */
void rac3_pal60_install(void);

/* Sets NTSC-U's numbers in the data of `program`, which was just copied into game memory. */
void rac3_pal60_program(int program);

/* Sets NTSC-U's numbers in a level's moby settings, when the WAD stream unpacked from `source` to
 * `file` was the gameplay file the level load reads through the word at `buffer_word`. */
void rac3_pal60_settings(gaddr source, gaddr file, gaddr buffer_word);

#ifdef __cplusplus
}
#endif

#endif /* RAC3_PAL60_DATA_H */
