/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Coverage for the game's glyph sampler and the menu's font atlas. */
#pragma once

#include "badge_masks.h"
#include "badges.h"

/* Eight strokes for the last row, ordered like mp_text_accent. Coordinates are in a 32px cell. */
static inline int mpui_accent_pixel(int mark, int x, int y) {
    if (x < 4 || x > 27 || y < 6 || y > 25) {
        return 0;
    }
    switch (mark) {
        case 0:
            return x >= 8 && x < 24 && x + y >= 26 && x + y <= 36;
        case 1:
            return x >= 8 && x < 24 && x - y >= -5 && x - y <= 5;
        case 2:
            return x >= 10 && x < 22 && y >= 10 && y < 22;
        case 3:
            return y < 19 ? x + y >= 25 && x + y <= 33 : x >= 8 && x <= 23;
        case 4:
            return x + 2 * y >= 39 && x + 2 * y <= 54;
        case 5:
            return (x < 13 || x > 18) && y >= 11 && y < 21;
        case 6:
            return y >= 18 - (x + 2) % 12 && y < 25 - (x + 2) % 12;
        default:
            return x < 16 ? x + y >= 22 && x + y <= 31 : y - x >= -9 && y - x <= 0;
    }
}

/* Like the menu atlas, each mark is read from its own square cell. */
static inline int mpui_covered(int x, int y) {
    if ((unsigned)x >= MPUI_SHEET || (unsigned)y >= MPUI_SHEET) {
        return 0;
    }
    const int icon = y / MPUI_CELL * MPUI_ACROSS + x / MPUI_CELL;
    x %= MPUI_CELL;
    y %= MPUI_CELL;
    if (icon >= MPUI_ACCENT) {
        return mpui_accent_pixel(icon - MPUI_ACCENT, x, y);
    }
    if (icon >= MPUI_TEAM) {
        return mpui_team_pixel(icon - MPUI_TEAM, x, y);
    }
    return (mp_badge_masks[icon][y] >> x) & 1;
}
