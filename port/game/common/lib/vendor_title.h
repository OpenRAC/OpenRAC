/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The scale that fits the title in Ratchet & Clank's vendor monitor: the width of the quads
 * FontPrint would draw for a string, measured from the font's glyph metrics, against the
 * monitor's width.
 */
#ifndef OPENRAC_VENDOR_TITLE_H
#define OPENRAC_VENDOR_TITLE_H
#include <stdint.h>

/* Match FontPrint's visible quads, including palette controls and accents. `metrics` is the
 * font's table of four bytes per character, the fourth its advance (assumed).
 * Returns 1 when the string fits, or the factor that shrinks it to 116 pixels. */
static inline float openrac_vendor_title_scale(
    const uint8_t* text, int limit, const int8_t* metrics
) {
    int pen = 0, right = 0, count = 0;

    /* The string ends at its NUL or after `limit` characters, as FontPrint's does. */
    while (*text && count != limit) {
        unsigned c = *text++;

        ++count;

        /* Codes 8 to 15 switch the palette and draw nothing (assumed). */
        if (c >= 8 && c < 16) {
            continue;
        }

        int advance = metrics[c * 4 + 3];

        /* A character with no advance draws nothing and moves the pen nowhere. */
        if (!advance) {
            continue;
        }

        /* An accented letter also draws its accent, the glyph 0x40 codes on (assumed). */
        if (c >= 0x80 && c < 0xA8) {
            int edge = pen + metrics[(c + 0x40) * 4 + 3] + 16;

            /* The accent's quad reaches past every quad measured so far. */
            if (edge > right) {
                right = edge;
            }
        }

        /* A control glyph's quad is 24 pixels wide, a letter's 16, a space none (assumed). */
        int edge = pen + (c < 0x20 ? 24 : c > 0x20 ? 16 : 0);

        /* This quad reaches past every quad measured so far. */
        if (edge > right) {
            right = edge;
        }

        pen += advance;
    }

    /* Only a title wider than the monitor's 116 pixels is shrunk. */
    return right > 116 ? 116.0f / right : 1.0f;
}
#endif
