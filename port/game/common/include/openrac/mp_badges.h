/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The online HUD's port picture. One glyph per badge goes into the same frame as the text.
 * Coordinates include the origin of a split view. */
#pragma once

#include "mpui/badges.h"
#include "openrac/ui.h"

/* Port picture ids below OPENRAC_FRAME_TARGETS are available to the games. */
#define OPENRAC_BADGE_PICTURE 0x4D50u

/* Draw a centred mark in game pixels. Unknown or absent marks take no space. */
static inline void openrac_mp_badge(int icon, float x, float y, float size, uint32_t ink) {
    if ((unsigned)icon >= MPUI_BADGES || size <= 0 || !(ink >> 24)) {
        return;
    }
    const float u = (float)(icon % MPUI_ACROSS * MPUI_CELL);
    const float v = (float)(icon / MPUI_ACROSS * MPUI_CELL);
    const float half = size * 0.5f;
    const openrac_ui_glyph glyph =
        {{OPENRAC_BADGE_PICTURE, 0, MPUI_SHEET, MPUI_SHEET, 0, 0, {0, 0}},
         {u, v, u + (float)MPUI_CELL, v + (float)MPUI_CELL},
         {x - half, y - half, x + half, y + half},
         {ink, ink, ink, ink}};
    openrac_ui_draw_glyph(&glyph);
}
