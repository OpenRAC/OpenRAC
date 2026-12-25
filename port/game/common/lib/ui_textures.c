/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The 2D layer's textures (ui_textures.h).
 */
#include "ui_textures.h"

#include "openrac/frame.h"

/* An entry of the game's list (register_8bit_texture). */
enum {
    ENTRY_BYTES = 16,
    ENTRY_PALETTE = 0,       /* the 256 colours' address */
    ENTRY_PALETTE_BLOCK = 6, /* their place in texture memory */
    ENTRY_TEXELS = 8,        /* the picture's address */
    ENTRY_WIDTH = 12,        /* its sides, as powers of two */
    ENTRY_HEIGHT = 13,
    ENTRY_TEXEL_BLOCK = 14, /* its place */
    MOST_ENTRIES = 64
};

/* The list followed (0: none yet), and how many of its entries are recorded. */
static gaddr s_count, s_entries;
static int s_recorded;

void openrac_ui_textures_start(gaddr count, gaddr entries) {
    s_count = count;
    s_entries = entries;
    s_recorded = 0;
}

void openrac_ui_textures_record(gaddr cursor) {
    const int listed = s_count != 0 ? GREF(int, s_count) : 0;

    /* The game lists no more than it has room for. */
    for (; s_recorded < listed && s_recorded < MOST_ENTRIES; ++s_recorded) {
        const gaddr entry = s_entries + ENTRY_BYTES * (gaddr)s_recorded;
        const openrac_frame_texture_desc texture = {
            .texels = GREF(uint32_t, entry + ENTRY_TEXELS),
            .palette = GREF(uint32_t, entry + ENTRY_PALETTE),
            .texel_block = GREF(uint16_t, entry + ENTRY_TEXEL_BLOCK),
            .palette_block = GREF(uint16_t, entry + ENTRY_PALETTE_BLOCK),
            .width_log2 = GREF(uint8_t, entry + ENTRY_WIDTH),
            .height_log2 = GREF(uint8_t, entry + ENTRY_HEIGHT),
        };

        openrac_frame_anchor_at(cursor);
        openrac_frame_texture(&texture);
    }
}
