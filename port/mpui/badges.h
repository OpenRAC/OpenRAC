/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * One set of marks for the match, tables and settings. The first two rows come from
 * the front end's sheet, the third holds the eight team silhouettes. */
#pragma once

#include <stdint.h>

enum mpui_badge {
    MPUI_COMPUTER,
    MPUI_PHONE,
    MPUI_OTHER,
    MPUI_HIDDEN,
    MPUI_PAD,
    MPUI_KEYS,
    MPUI_TOUCH,
    MPUI_TALKING,
    MPUI_SOUND,
    MPUI_QUIET,
    MPUI_MIC_OFF,
    MPUI_WARNING,
    MPUI_SELF,
    MPUI_MIC,
    MPUI_HOST,
    MPUI_CHAT,
    MPUI_TEAM,
    MPUI_ACCENT = MPUI_TEAM + 8,
    MPUI_BADGES = MPUI_ACCENT + 8,
    MPUI_NONE = -1,
    MPUI_CELL = 32,
    MPUI_ACROSS = 8,
    MPUI_SHEET = MPUI_CELL * MPUI_ACROSS
};

/* Only public cards may show a platform, an input or a short label. */
typedef struct {
    int platform, input;
    const char* label;
} mpui_card_marks;

/* Keep hidden and missing distinct even when an old card is still in memory. */
static inline mpui_card_marks mpui_marks(
    int visibility, int platform, int input, const char* other
) {
    mpui_card_marks marks = {visibility == 1 ? MPUI_HIDDEN : MPUI_OTHER, MPUI_NONE, ""};
    if (visibility != 2 || (unsigned)platform > 4 || (unsigned)input > 5) {
        return marks;
    }
    if (platform < 3) {
        marks.platform = MPUI_COMPUTER;
    } else if (platform == 3) {
        marks.platform = MPUI_PHONE;
    } else if (other) {
        marks.label = other;
    }
    marks.input = input < 4 ? MPUI_PAD : input == 4 ? MPUI_KEYS : MPUI_TOUCH;
    return marks;
}

/* The game's eight packed RGB entries. The native colour range ends at 128 alpha. */
static inline uint32_t mpui_team_ink(int team) {
    static const uint32_t colours[] =
        {0x80C02020u,
         0x802020C0u,
         0x8020C020u,
         0x802080C0u,
         0x8020C0B0u,
         0x80C02080u,
         0x80B07040u,
         0x807030C0u};
    return (unsigned)team < 8 ? colours[team] : 0;
}

/* Four bars below 60 ms, then three, two and one. No sample leaves an empty scale. */
static inline int mpui_signal(int ms) {
    return ms < 0 ? 0 : ms < 60 ? 4 : ms < 110 ? 3 : ms < 180 ? 2 : 1;
}

/* Inside a 32 pixel cell. Keep a border around each shape for font filtering. */
static inline int mpui_team_pixel(int team, int x, int y) {
    if ((unsigned)team >= 8 || (unsigned)x >= MPUI_CELL || (unsigned)y >= MPUI_CELL) {
        return 0;
    }
    const int dx = x < 16 ? 15 - x : x - 16;
    const int dy = y < 16 ? 15 - y : y - 16;
    const int radius = dx * dx + dy * dy;
    /* The triangle's centre of mass sits below the centre of its bounding box. */
    const int hole_y = (team & 3) == 2 ? y - 19 : y - 16;
    if (team >= 4 && dx * dx + hole_y * hole_y < 25) {
        return 0;
    }
    switch (team & 3) {
        case 0:
            return radius < 144;
        case 1:
            return dx < 11 && dy < 11;
        case 2:
            return y <= 27 && 2 * dx <= y - 3;
        default:
            return dx + dy < 14;
    }
}
