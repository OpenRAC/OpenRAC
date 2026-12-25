/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors */
#include "ui_glints.h"

#include <string.h>

#include "ui_quad.h"
#include "ui_state.h"

/* Where the parts of a glint's packet are, in bytes from its start. */
enum {
    SETTING_BYTES = 0x30, /* a setting sent through the list */
    GLINT_BYTES = 0xA0,
    TEXTURE = 0x28,
    COLOUR = 0x38,
    CORNERS = 0x40,    /* a corner's texel, then its place */
    CORNER_BYTES = 24, /* the colour stands between two corners */
};

/* openrac_game_ui_rect::flags: the quad sets the texture's wrap; and that wrap, clamped. */
#define SETS_WRAP 16u
#define CLAMPED 5u

/* Returns the glint whose packet is at `packet`. */
static openrac_game_ui_rect glint(gaddr packet) {
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    /* Each corner's texel, and its place on the screen. */
    for (int i = 0; i < 4; ++i) {
        const gaddr at = packet + CORNERS + CORNER_BYTES * (gaddr)i;
        const uint32_t texel = GREF(uint32_t, at);
        const uint32_t place = GREF(uint32_t, at + 8u);

        q.u[i] = texel & 0x3FFFu;
        q.v[i] = (texel >> 16) & 0x3FFFu;
        q.x[i] = place & 0xFFFFu;
        q.y[i] = place >> 16;
    }

    q.z = GREF(uint32_t, packet + CORNERS + 12u) & 0xFFFFFFu;
    q.rgba = GREF(uint32_t, packet + COLOUR);
    q.tex0 = GREF(uint64_t, packet + TEXTURE);
    q.flags = SETS_WRAP;
    q.clamp = CLAMPED;

    return q;
}

void openrac_ui_glints_record(gaddr before, gaddr cursor) {
    const gaddr first = before + SETTING_BYTES;
    const gaddr last = GREF(gaddr, cursor) - SETTING_BYTES;

    openrac_ui_state_sent(before, first);

    /* Every glint between the two settings. */
    for (gaddr packet = first; packet + GLINT_BYTES <= last; packet += GLINT_BYTES) {
        const openrac_game_ui_rect q = glint(packet);

        openrac_ui_record(&q, cursor);
    }

    openrac_ui_state_sent(last, last + SETTING_BYTES);
}
