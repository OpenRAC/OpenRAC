/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Recorder ownership at rac3's display list reset and swap (IDENTIFIED.tsv swap_frame_lists). The
 * pointer, buffer and allocation work stays in the game's C; the native recording learns only which
 * buffer is beginning a fresh build, so the commands recorded for the buffer's last frame are
 * retired instead of waiting for their anchors (docs/port/FRAME_RECORDER.md, list ownership).
 *
 * The single-player programs are here: the boot program's pair (0x003A94C0 resets both buffers,
 * 0x003A9508 swaps) with its cursor 0x001DA050, frontbin's copies of it (the same cursor), and the
 * levels' copies (Veldin's places and cursor 0x001E1068; each level has them at its own). The
 * multiplayer program's are in mp.c (level 39), mp_maps.c (the maps) and ui2d.c (its core).
 */
#include "frame_list_owner.h"

#include <rac3_version.h>

void func_003A94C0__game(void);
void func_003A9508__game(void);
void func_003A9108__frontbin__game(void);
void func_003A9150__frontbin__game(void);
void func_L01_004C5810__game(void);
void func_L01_004C5858__game(void);

#define BOOT_LIST_CURSOR RAC3_ADDR(0x001DA050u)
#define LEVEL_LIST_CURSOR OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001E1068u))

/* The boot program's list initialization: both buffers, the first one current. */
void func_003A94C0(void) {
    rac3_frame_list_rebuilt(func_003A94C0__game, BOOT_LIST_CURSOR, 0);
}

/* The boot program's buffer swap: the list the game builds next is the other one. */
void func_003A9508(void) {
    rac3_frame_list_rebuilt(func_003A9508__game, BOOT_LIST_CURSOR, 1);
}

/* Frontbin's copy of the initialization (the boot program's globals). */
void func_003A9108__frontbin(void) {
    rac3_frame_list_rebuilt(func_003A9108__frontbin__game, BOOT_LIST_CURSOR, 0);
}

/* Frontbin's copy of the swap. */
void func_003A9150__frontbin(void) {
    rac3_frame_list_rebuilt(func_003A9150__frontbin__game, BOOT_LIST_CURSOR, 1);
}

/* The levels' copy of the initialization (the catalogue's frontbin row func_003A9108). */
void func_L01_004C5810(void) {
    rac3_frame_list_rebuilt(func_L01_004C5810__game, LEVEL_LIST_CURSOR, 0);
}

/* The levels' copy of the swap (the catalogue's frontbin row func_003A9150). */
void func_L01_004C5858(void) {
    rac3_frame_list_rebuilt(func_L01_004C5858__game, LEVEL_LIST_CURSOR, 1);
}
