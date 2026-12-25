/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The letterbox bars rac1 and rac2 draw with the same packet, as 2D quads: 128 bytes with a DMA
 * tag, two GIF tags, PRIM and RGBAQ, and one strip of eight vertices, two bars over the picture's
 * whole width. The quads draw with the GS state the list has set, as the packet does, so nothing
 * has to be known of the caller. What follows sets its own PRIM and RGBAQ.
 */
#pragma once

#include <stdint.h>
#include <string.h>

#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "ui_quad.h"

/* The bar whose four vertices start at `vertices` as an opaque quad of `rgba` at the list's
 * cursor, `size` times as tall from the picture's edge. */
static inline void openrac_record_bar(gaddr vertices, uint32_t rgba, gaddr cursor, float size) {
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));
    q.rgba = rgba;
    q.z = GREF(uint32_t, vertices + 4u) & 0xFFFFFFu;
    q.flags = 8u | 128u; /* no texture, not blended */

    /* The strip's corners: x in the low half of a vertex's first word, y in the high one. */
    for (int i = 0; i < 4; ++i) {
        const uint32_t xy = GREF(uint32_t, vertices + (gaddr)i * 8u);

        q.x[i] = xy & 0xFFFFu;
        q.y[i] = xy >> 16;

        /* Each side's first vertex is on the picture's edge, its second one inside. */
        if ((i & 1) != 0) {
            q.y[i] = q.y[i - 1] + (int)((float)((int)q.y[i] - (int)q.y[i - 1]) * size);
        }
    }

    openrac_ui_record(&q, cursor);
}

/* Records the bars of the packet the list ends with, begun where its cursor (the word at `cursor`)
 * was `before`, `size` times as tall as the game's: 0 records none. Nothing for any other end of
 * the list. */
static inline void openrac_record_letterbox(gaddr cursor, gaddr before, float size) {
    enum {
        PACKET = 0x80,   /* the packet's bytes */
        PRIM = 0x104,    /* an untextured strip, not blended */
        VERTICES = 0x40, /* where the first bar's vertices are */
        BAR = 0x20       /* the bytes of a bar's vertices */
    };

    const gaddr after = GREF(gaddr, cursor);
    const gaddr packet = openrac_frame_ram_cursor(before);

    /* No bars this frame, or not their packet. */
    if (size <= 0.0f || packet == UINT32_MAX || after != before + PACKET
        || GREF(uint32_t, packet) != 0x10000007u || GREF(uint32_t, packet + 12u) != 0x50000007u
        || GREF(uint64_t, packet + 32u) != PRIM) {
        return;
    }

    const uint32_t rgba = GREF(uint32_t, packet + 40u);

    openrac_record_bar(packet + VERTICES, rgba, cursor, size);
    openrac_record_bar(packet + VERTICES + BAR, rgba, cursor, size);
}
