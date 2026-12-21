/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Byte offsets in single-line edits. The disc uses one or two bytes per
 * glyph. Map chat keeps the original UTF-8 until the HUD prints it. */
#pragma once

#include <stdint.h>
#include <string.h>

typedef struct {
    char* text;
    int limit; /* Excludes the terminator. */
    int* caret;
    int* anchor;
    int disc;
} mpui_edit;

enum {
    MPUI_LEFT,
    MPUI_RIGHT,
    MPUI_HOME,
    MPUI_END,
    MPUI_ALL,
    MPUI_BACKSPACE,
    MPUI_DELETE
};

static inline int mpui_next(const char* text, int at, int disc) {
    if (!text[at]) {
        return at;
    }
    if (disc) {
        return at + (((unsigned char)text[at] >= 0x80 && text[at + 1]) ? 2 : 1);
    }
    do {
        ++at;
    } while (((unsigned char)text[at] & 0xC0) == 0x80);
    return at;
}

static inline int mpui_previous(mpui_edit e, int at) {
    int p = 0;
    while (p < at && e.text[p]) {
        const int next = mpui_next(e.text, p, e.disc);
        if (next >= at) {
            break;
        }
        p = next;
    }
    return p;
}

static inline void mpui_move(mpui_edit e, int at, int extend) {
    *e.caret = at;
    if (!extend) {
        *e.anchor = at;
    }
}

/* Insert one complete character, leaving a selection intact if it can't fit. */
static inline int mpui_replace(mpui_edit e, const char* bytes, int size) {
    const int a = *e.anchor, b = *e.caret;
    const int lo = a < b ? a : b, hi = a < b ? b : a;
    const int n = (int)strlen(e.text);
    if (lo < 0 || hi > n || size < 0 || size > e.limit - n + hi - lo) {
        return 0;
    }
    memmove(e.text + lo + size, e.text + hi, (size_t)(n - hi + 1));
    if (size) {
        memcpy(e.text + lo, bytes, (size_t)size);
    }
    mpui_move(e, lo + size, 0);
    return 1;
}

static inline void mpui_edit_key(mpui_edit e, int key, int extend) {
    const int a = *e.anchor, b = *e.caret;
    const int collapse = !extend && a != b;
    switch (key) {
        case MPUI_LEFT:
            mpui_move(e, collapse ? (a < b ? a : b) : mpui_previous(e, b), extend);
            break;
        case MPUI_RIGHT:
            mpui_move(e, collapse ? (a < b ? b : a) : mpui_next(e.text, b, e.disc), extend);
            break;
        case MPUI_HOME:
            mpui_move(e, 0, extend);
            break;
        case MPUI_ALL:
            *e.anchor = 0;
            mpui_move(e, (int)strlen(e.text), 1);
            break;
        case MPUI_END:
            mpui_move(e, (int)strlen(e.text), extend);
            break;
        case MPUI_BACKSPACE:
        case MPUI_DELETE:
            if (a == b) {
                *e.anchor =
                    key == MPUI_BACKSPACE ? mpui_previous(e, b) : mpui_next(e.text, b, e.disc);
            }
            mpui_replace(e, NULL, 0);
            break;
    }
}

/* Decode one SDL character. Ignore truncated sequences, overlong forms and
 * controls, including pasted Return, Escape and the game's button tokens. */
static inline int mpui_character(const char* p, uint32_t* code) {
    const unsigned char first = (unsigned char)*p;
    const int n = first < 0x80   ? 1
                  : first < 0xC2 ? 0
                  : first < 0xE0 ? 2
                  : first < 0xF0 ? 3
                  : first < 0xF5 ? 4
                                 : 0;
    if (!n) {
        return 0;
    }
    uint32_t value = n == 1 ? first : first & (0x7Fu >> n);
    for (int i = 1; i < n; ++i) {
        const unsigned char c = (unsigned char)p[i];
        if ((c & 0xC0) != 0x80) {
            return 0;
        }
        value = (value << 6) | (c & 0x3Fu);
    }
    if (value < 32 || (value >= 127 && value < 160) || (n == 3 && value < 0x800)
        || (n == 4 && value < 0x10000) || (value >= 0xD800 && value <= 0xDFFF) || value > 0x10FFFF
        || value == 0x2028 || value == 0x2029) {
        return 0;
    }
    *code = value;
    return n;
}

static inline int mpui_insert_utf8(mpui_edit e, const char* text) {
    while (*text) {
        uint32_t code;
        const int n = mpui_character(text, &code);
        if (n && !mpui_replace(e, text, n)) {
            return 0;
        }
        text += n ? n : 1;
    }
    return 1;
}
