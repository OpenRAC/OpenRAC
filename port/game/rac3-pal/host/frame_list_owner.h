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

#include "game/common/lib/ui_state.h"
#include "openrac/frame.h"
#include "openrac/guest.h"

/* Runs the game's void list initialization or buffer swap exactly once, then announces the list
 * root it selected, to the recorder and to the settings its draws follow (ui_state.h). `cursor` is
 * the readable game word the operation updates (the list's cursor, boot's 0x001DA050), not its old
 * value. `swapped`: it is the swap, not the initialization. The retail operations do not yield or
 * record commands between selecting a buffer and returning. */
static inline void rac3_frame_list_rebuilt(void (*rebuild)(void), gaddr cursor, int swapped) {
    rebuild();
    gaddr root;

    memcpy(&root, G(cursor), sizeof(root));
    openrac_frame_list_begin(root);
    openrac_ui_state_list(root, swapped);
}

/* ---- The maps' split screen ---- */

/* A split-screen map builds one picture in several lists: it swaps the two buffers before each
 * player's view and sends each view's list as it is done (mp_maps.c). The window draws the lists
 * together, with the one recording that belongs to the last of them, so the views have to be in
 * one recording: a recording begun at each swap left only the last player's view in the picture. */

/* The two buffers as a map last chose them, and whether a picture's views are being built. */
typedef struct rac3_map_lists {
    gaddr current; /* The root of the list being built, 0 before the first swap. */
    gaddr before;  /* The root of the list built before it, 0 until there is one. */
    int in_views; /* A picture's views, from its first one until the whole screen is laid out again. */
} rac3_map_lists;

/* Runs a map's swap or initialization once, and announces its root unless the picture's views are
 * being built: their recording goes on. `cursor` and `swapped` as rac3_frame_list_rebuilt's. */
static inline void rac3_map_list_rebuilt(
    rac3_map_lists* lists, void (*rebuild)(void), gaddr cursor, int swapped
) {
    gaddr root;

    rebuild();
    memcpy(&root, G(cursor), sizeof(root));
    lists->before = lists->current;
    lists->current = root;

    if (!lists->in_views) {
        openrac_frame_list_begin(root);
    }

    openrac_ui_state_list(root, swapped);
}

/* Starts the recording of a picture of `views` views, at its first view and before that view's
 * first command. It belongs to the list the picture ends with: the buffers alternate, so that is
 * the current one for an odd number of views and the other one for an even number. */
static inline void rac3_map_views_begin(rac3_map_lists* lists, int views) {
    const gaddr last = views % 2 != 0 ? lists->current : lists->before;

    /* Later views go on in the same recording. Without both buffers known there is no last list
     * to name, and the picture keeps the recordings its swaps start. */
    if (lists->in_views || last == 0) {
        return;
    }

    lists->in_views = views;
    openrac_frame_list_begin(last);
}

/* The whole screen is laid out again: what follows still belongs to the picture, and the next swap
 * starts the next one. */
static inline void rac3_map_views_end(rac3_map_lists* lists) {
    lists->in_views = 0;
}

#endif /* OPENRAC_RAC3_FRAME_LIST_OWNER_H */
