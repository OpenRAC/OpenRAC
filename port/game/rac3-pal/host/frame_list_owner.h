/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * rac3's list-build edge: retain the real reset/swap operation and announce the cursor it selected,
 * as rac1/host/frame_list_owner.h does. Every program of the game has its own copy of the two
 * routines (boot, frontbin, the single-player levels, the multiplayer core, level 39 and the maps),
 * each with its own cursor word; all of them go through rac3_frame_list_rebuilt.
 */
#ifndef OPENRAC_RAC3_FRAME_LIST_OWNER_H
#define OPENRAC_RAC3_FRAME_LIST_OWNER_H

#include <stdint.h>
#include <string.h>

#include "openrac/frame.h"
#include "openrac/guest.h"

/* Runs the game's void list initialization or buffer swap exactly once, then announces the list
 * root it selected. `cursor` is the readable game word the operation updates (the list's cursor,
 * boot's 0x001DA050), not its old value. The retail operations do not yield or record commands
 * between selecting a buffer and returning. */
static inline void rac3_frame_list_rebuilt(void (*rebuild)(void), gaddr cursor) {
    rebuild();
    gaddr root;

    memcpy(&root, G(cursor), sizeof(root));
    openrac_frame_list_begin(root);
}

#endif /* OPENRAC_RAC3_FRAME_LIST_OWNER_H */
