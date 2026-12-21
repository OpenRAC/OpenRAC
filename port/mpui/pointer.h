/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Window fractions to the same centred picture used by point_at_picture. The
 * viewport is in drawable pixels, independent of SDL's mouse point density. */
#pragma once

#include <math.h>

typedef struct {
    float x, y;
} mpui_point;

/* Keep positions outside the picture for captured drags. Reject bars for new presses. */
static inline mpui_point mpui_picture(
    float x, float y, int width, int height, int left, int top, int w, int h
) {
    const float tv = fminf((float)w, (float)h * (4.0f / 3.0f));
    mpui_point point = {-1, -1};
    if (tv > 0 && width > 0 && height > 0) {
        point.x = (x * (float)width - (float)left - ((float)w - tv) * 0.5f) / tv;
        point.y = (y * (float)height - (float)top) / (float)h;
    }
    return point;
}

/* A list widget's visible line, excluding the empty tail of its last page. */
static inline int mpui_list_hit(float fraction, int first, int shown, int count) {
    if (!(fraction >= 0 && fraction < 1) || first < 0 || shown <= 0 || shown > 256 || count > 256
        || first >= count) {
        return -1;
    }
    const int row = first + (int)(fraction * (float)shown);
    return row < count ? row : -1;
}

/* Backspace belongs to the editor while typing. Secondary click always
 * goes to the topmost screen's cancel action. */
static inline int mpui_back(int editing, int backspace, int secondary) {
    return secondary || (backspace && !editing);
}
