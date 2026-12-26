/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Going Commando's bolt totals past 9,999,999. The HUD's counter panel has room for seven digits
 * and the Load page clamps the total it lists; a mod that pays out more would overflow the one
 * and read as capped on the other. The HUD shows the full total in a smaller font; the Load page
 * shows it in millions, to a tenth: "12.3M". Below 10,000,000 nothing changes. */
#ifndef OPENRAC_RAC2_BOLT_TOTALS_H
#define OPENRAC_RAC2_BOLT_TOTALS_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* The largest total the stock HUD counter and Load page show as it is. */
#define RAC2_BOLTS_STOCK_MAX 9999999

/* The longest text: "2147.4M" and its terminator. */
#define RAC2_BOLTS_COMPACT_SIZE 8

/* Writes the compact form of `bolts` and returns 1 when it is past what the stock display holds,
 * else writes nothing and returns 0. Truncates to the tenth, as a counter would. */
static inline int rac2_bolts_compact(char* out, size_t size, int32_t bolts) {
    /* A total the stock display holds keeps its text, and a buffer too small for any is left alone. */
    if (bolts <= RAC2_BOLTS_STOCK_MAX || size < RAC2_BOLTS_COMPACT_SIZE) {
        return 0;
    }

    const int32_t tenths = bolts / 100000;

    snprintf(out, size, "%d.%dM", (int)(tenths / 10), (int)(tenths % 10));

    return 1;
}

/* Returns how many characters the total in `text` has, a minus sign included, or 0 when it holds
 * anything but a whole number. A total past INT32_MAX wraps below zero, as on the PS2. */
static inline int rac2_bolts_text_length(const char* text) {
    const int sign = text[0] == '-';
    int length = sign;

    /* The count stops at the first character that is not a digit. */
    while (text[length] >= '0' && text[length] <= '9') {
        length++;
    }

    /* Text with anything after its digits, or with no digits, is not a plain total. */
    return text[length] == '\0' && length > sign ? length : 0;
}

/* How many digits the HUD's counter panel holds at the text's full size (measured). */
#define RAC2_BOLTS_PANEL_DIGITS 7

/* The HUD counter's text scale for a total of `length` characters: full while the panel holds
 * them, then the largest at which the text is as wide as the panel's seven digits. The font's digits
 * are all the same width (measured), and a minus sign counts as one. */
static inline float rac2_bolts_scale(int length) {
    /* The game's own size is never made larger. */
    if (length <= RAC2_BOLTS_PANEL_DIGITS) {
        return 1.0f;
    }

    return (float)RAC2_BOLTS_PANEL_DIGITS / (float)length;
}

#endif
