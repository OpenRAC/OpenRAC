/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

#include "render_panel.h"

#include <stdint.h>
#include <stdio.h>

#include "openrac/frame.h"
#include "openrac/host_env.h"

/* A panel's port id: this base and the page its memory starts at (tbp >> 13). */
#define PANEL_BASE 0x52330000u
/* The 256-byte blocks of a page of frame memory. */
#define PAGE_BLOCKS 32u
/* The largest side of a panel, as a log2 (1024 texels). */
#define LARGEST_SIDE 10
/* Black that covers what is behind it (the game's alpha 0x80). */
#define OPAQUE 0x80000000u
/* How many panels OPENRAC_UI_LOG logs, to keep the log short. */
#define LOGGED_PANELS 8

static int s_open; /* 1 while a panel is open. */

/* Records a clear of the whole target at the list's place: its depth to the farthest, and the colour
 * channels `writes` names (OPENRAC_WRITE_*) to `rgba`. */
static void clear(uint32_t rgba, unsigned writes) {
    openrac_frame_fill_depth(
        NULL,
        rgba,
        OPENRAC_BLEND_OPAQUE | OPENRAC_PICTURE_WHOLE,
        0,
        24,
        OPENRAC_DEPTH_ALWAYS,
        writes | OPENRAC_WRITE_DEPTH
    );
}

void openrac_panel_open(gaddr cursor, int tw, int th, int tbp) {
    /* Only a window draws panels, and only of a size a texture can have. */
    if (!openrac_frame_native() || tw <= 0 || tw > LARGEST_SIDE || th <= 0 || th > LARGEST_SIDE) {
        return;
    }

    const uint32_t page = ((uint32_t)tbp >> 13) & 0xFFFFu;

    openrac_frame_anchor_at(cursor);
    openrac_frame_target_begin(PANEL_BASE | page, 1 << tw, 1 << th, page * PAGE_BLOCKS);
    s_open = 1;
    /* The game's packet ends with a sprite over the whole panel: black, see-through, depth 0. */
    clear(0, OPENRAC_WRITE_COLOUR);

    /* OPENRAC_UI_LOG logs the first panels that open. */
    if (openrac_env_string("OPENRAC_UI_LOG") != NULL) {
        static int logged;

        /* A panel opens every frame: only the first ones are logged. */
        if (logged++ < LOGGED_PANELS) {
            fprintf(stderr, "render_panel: open %dx%d tbp %#x\n", 1 << tw, 1 << th, (unsigned)tbp);
        }
    }
}

void openrac_panel_clear_depth(gaddr cursor) {
    openrac_frame_anchor_at(cursor);
    /* The game's strips keep the colour by their blend, which the alpha they carry is no part of. */
    clear(OPAQUE, OPENRAC_WRITE_ALPHA);
}

void openrac_panel_close(gaddr cursor) {
    /* The routine that puts the screen back runs at other times too. */
    if (!s_open) {
        return;
    }

    s_open = 0;
    openrac_frame_anchor_at(cursor);
    openrac_frame_target_end();
}
