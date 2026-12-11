/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/*
 * The HUD's bolt counter past 9,999,999 (bolt_totals.h; the Load page's is in save_marks.c).
 *
 * func_0034DB98 (DrawBoltCounterPanel) draws the counter's text, then a thousands mark between
 * each three digits at fixed steps from its right end. The panel has room for seven digits, so a
 * longer total is drawn smaller: the label's scale is cut for the game's draw and put back. The
 * game's marks would sit at the full-size steps, so it draws with a total of zero (no marks) and
 * the wrapper draws them at the same steps, scaled. Both are native text drawing.
 */
#include "bolt_totals.h"

#include <stdint.h>
#include <string.h>

#include "game_protos.h"
#include "openrac/guest.h"
#include "rac2.h"

/* The counter's text label in the panel (HudText; 0x248 in PAL and v2.00). */
#define PANEL_TEXT RAC2_K(BOLT_PANEL_TEXT, 0x238, func_0034DB98)
/* The player's bolt total, an int32, and the language index byte (assumed). */
#define PLAYER_BOLTS RAC2_ADDR(0x001A79F8u)
#define LANGUAGE RAC2_ADDR(0x001A7BB4u)

/* The label: pointers to its position, scale and colour, its glyphs, style and text. */
#define LABEL_POSITION 0x00
#define LABEL_SCALE 0x04
#define LABEL_COLOUR 0x0C
#define LABEL_GLYPHS 0x34
#define LABEL_STYLE 0x38
#define LABEL_TEXT 0x40

/* How far the smaller text moves down, per unit of scale it loses, to keep its middle. */
#define TEXT_HEIGHT 24.0f

/* Returns how many digits the guest string at `text` has, or 0 when it is null or holds anything
 * but digits. */
static int text_digits(gaddr text) {
    /* A label with no text yet has no digits to count. */
    if (!text) {
        return 0;
    }

    const char* s = (const char*)G(text);
    int digits = 0;

    /* The count stops at the first character that is not a digit. */
    while (s[digits] >= '0' && s[digits] <= '9') {
        digits++;
    }

    /* Text with anything after its digits is not a plain total. */
    return s[digits] == '\0' ? digits : 0;
}

/* Draws the bolt counter panel `panel` as func_0034DB98__game does, with a total of eight or more
 * digits drawn smaller and its thousands marks placed for that size. */
void func_0034DB98(gaddr panel) {
    const gaddr label = panel + PANEL_TEXT;
    const int digits = text_digits(GREF(uint32_t, label + LABEL_TEXT));
    const float f = rac2_bolts_scale(digits);

    /* Seven digits or fewer fit the panel, so the game draws it unchanged. */
    if (f == 1.0f) {
        func_0034DB98__game(panel);
        return;
    }

    float* position = (float*)G(GREF(uint32_t, label + LABEL_POSITION));
    float* scale = (float*)G(GREF(uint32_t, label + LABEL_SCALE));
    int32_t* bolts = (int32_t*)G(OPENRAC_DATA(PLAYER_BOLTS));
    const float y = position[1];
    const float size = *scale;
    const int32_t saved = *bolts;

    position[1] = y + 0.5f * TEXT_HEIGHT * size * (1.0f - f);
    *scale = size * f;
    *bolts = 0;
    func_0034DB98__game(panel);
    *bolts = saved;

    /* The marks as the game places them (x + 32 + xoffset - step * 11.6, y - 10 + yoffset), each
     * step scaled about the text's right end and top. */
    const uint8_t language = GREF(uint8_t, LANGUAGE);
    /* Languages 3 and 5 mark thousands with a full stop, the rest with an apostrophe (assumed). */
    const int apostrophe = language != 3 && language != 5;
    const float xoffset = apostrophe ? -34.0f : -29.0f;
    const float yoffset = apostrophe ? 21.0f : 10.0f;
    /* The guest string the mark is drawn from, made once and kept. */
    static gaddr mark;

    /* The string is made on the first draw that needs a mark. */
    if (!mark) {
        mark = openrac_guest_static(4);
    }

    char* mark_text = (char*)G(mark);

    mark_text[0] = apostrophe ? '\'' : '.';
    mark_text[1] = '\0';
    const uint32_t colour = GREF(uint32_t, GREF(uint32_t, label + LABEL_COLOUR));

    const unsigned long long tex0 = func_0027C878((int)GREF(int64_t, label + LABEL_STYLE));
    const gaddr glyphs = GREF(uint32_t, label + LABEL_GLYPHS);

    /* One mark between each three digits, counted from the right end. */
    for (float step = 3.0f; step < (float)digits; step += 3.0f) {
        const float from_right = 32.0f + xoffset - (float)(int)(step * 11.6f);

        func_0027F640(
            position[0] + from_right * f,
            position[1] + (yoffset - 10.0f) * f,
            colour,
            mark,
            -1,
            *scale,
            tex0,
            glyphs
        );
    }

    position[1] = y;
    *scale = size;
}
