/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Put a map at the end of the original image, before the online menu's first panel. */
#include <math.h>
#include <stdlib.h>

#include "mp_backdrop.h"
#include "mp_front.h"
#include "openrac/frame.h"
#include "openrac/host_env.h"
#include "ui2d.h"

/* The optional test photograph. Bad or incomplete pins leave the ordinary tour alone. */
static void photograph(int* level, float* seconds) {
    const char* value = openrac_env_string("OPENRAC_RAC3_BACKDROP");

    /* The normal menu has no pin. */
    if (!value) {
        return;
    }

    char* split;
    const long number = strtol(value, &split, 10);

    /* Only online maps have a flight. */
    if (*split != ':' || number < RAC3_BACKDROP_FIRST || number > RAC3_BACKDROP_LAST) {
        return;
    }

    char* end;
    const float at = strtof(split + 1, &end);

    /* Zero is a valid first frame. */
    if (end != split + 1 && !*end && isfinite(at) && at >= 0) {
        *level = (int)number;
        *seconds = at;
    }
}

void rac3_backdrop_draw(int map_level) {
    static int pin;
    static float seconds = -1;
    static int checked;

    /* The first call can still be installing the screen and its 2D adapter. */
    if (!rac3_front_shown()) {
        return;
    }

    /* Read a test's choice just once, outside the camera loop. */
    if (!checked) {
        photograph(&pin, &seconds);
        checked = 1;
    }

    int level = pin;
    const int screen = openrac_front_screen();

    /* A room keeps its host's choice even while a popup covers the panel. */
    if (!pin) {
        level = -1;

        /* Everywhere else the window is free to rotate through the maps. */
        if (screen == OPENRAC_FRONT_CREATE || screen == OPENRAC_FRONT_STAGING) {
            level = map_level;
        }
    }

    openrac_frame_anchor_at(rac3_ui2d_mp_level().cursor);
    openrac_frame_backdrop(RAC3_BACKDROP_FIRST, RAC3_BACKDROP_LAST, level, seconds);
    openrac_frame_anchor(0);
}
