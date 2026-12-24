/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Typing into level 39's on-screen keyboard (screen 19, func_L39_006A9160 and func_L39_006AAA08):
 * the names of profiles, clans and games, the chat and the passwords the lobby asks for. The disc
 * reads a USB keyboard there, but adds and deletes at the end alone. This gives it the window's
 * keyboard, a caret that moves, a marked part, the clipboard, and a mouse or a finger to place the
 * caret, all on the game's own text and line. mp_keyboard.c mends its delete key. */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "mp/game_protos.h"
#include "mp_front.h"
#include "mp_ui_parts.h"
#include "mpui/edit.h"
#include "openrac/frame.h"
#include "openrac/ui.h"
#include "ui2d.h"
#include "ui_adapter.h"

/* The font the menus' elements print in. */
#ifdef RAC3_PAL
#define ELEMENT_FONT 0x0024CD5Cu
#else
#define ELEMENT_FONT 0x0024CE5Cu
#endif

/* The USB keyboard's keys of this frame: their count, then up to five codes. The disc's keyboard
 * poll (L39_0067EC30) clears them, and screen 19 types each: a Latin-1 character, 8 Backspace, 10
 * done, 0x1B cancel. */
#ifdef RAC3_PAL
#define KEYBOARD_KEYS 0x0024D158u
#else
#define KEYBOARD_KEYS 0x0024D258u
#endif
#define KEYBOARD_KEYS_MAX 5

/* The keyboard's text, its length in bytes and the most it may have (seen in game code:
 * func_L39_006AB7E0). */
#define EDIT_TEXT 0x2C8u
#define EDIT_LENGTH 0x390u
#define EDIT_LIMIT 0x394u
#define EDIT_BYTES 200

/* The keyboard's widgets: the line edited, its keys, its space and its delete. */
#define LINE_WIDGET 1
#define KEY_FIRST 2
#define KEY_LAST 46
#define SPACE_WIDGET 49
#define DELETE_WIDGET 51
#define WIDGET_TEXT 0x14u

/* A text widget's functions: its value's setter and its measure. */
#define METHOD_SET_VALUE 0xB8u
#define METHOD_MEASURE 0x58u

/* The line on the picture, in shares of it. */
#define LINE_LEFT 0.20f
#define LINE_WIDTH 0.60f
#define LINE_Y 0.555f
#define LINE_HEIGHT 0.04f

/* The five tables of keys, by language and page (L39_006AAA08's). */
#define KEY_TABLES RAC3_MADDR(0x004B0A98u)

/* The keyboard that is edited (0 none), the caret and the other end of the marked part, as places
 * in the text, and the places on the picture where a caret can stand. The places are measured only
 * when the text or the caret has changed. */
static struct {
    gaddr owner;
    int caret, anchor;
    int selecting; /* 1 while the pointer marks text */
    int follow;    /* 1 when the pad typed: the caret goes to the end */
    char measured[EDIT_BYTES];
    int measured_at;
    int first, last; /* the part of the text that is shown */
    float x[EDIT_BYTES];
    float y, height;
} g_edit;

/* Ends the editing. */
static void end_edit(void) {
    if (g_edit.owner) {
        memset(&g_edit, 0, sizeof g_edit);
        openrac_game_text_input(0);
    }
}

void mp_ui_keyboard_keep(gaddr screen) {
    if (screen == 0 || screen != g_edit.owner) {
        end_edit();
    }
}

void mp_ui_keyboard_release(void) {
    g_edit.selecting = 0;
}

/* Returns the text of the keyboard `screen` with its caret, for mpui/edit.h. */
static mpui_edit edit_of(gaddr screen) {
    const int limit = GREF(int32_t, screen + EDIT_LIMIT);
    const mpui_edit e =
        {G(screen + EDIT_TEXT),
         limit < 0             ? 0
         : limit >= EDIT_BYTES ? EDIT_BYTES - 1
                               : limit,
         &g_edit.caret,
         &g_edit.anchor,
         1};

    return e;
}

/* Types `glyph`, one byte or two of the disc's, in place of the marked part. func_L39_006AB7E0 adds
 * at the end, minds leading spaces and lets go of Shift, so what follows the caret is taken off for
 * it and put back. Returns 0 when it did not fit. */
static int insert_glyph(gaddr screen, unsigned glyph) {
    mpui_edit e = edit_of(screen);
    const int hi = (int)(glyph >> 8) & 0xFF;
    const int lo = (int)glyph & 0xFF;
    const int first = g_edit.caret < g_edit.anchor ? g_edit.caret : g_edit.anchor;
    const int last = g_edit.caret > g_edit.anchor ? g_edit.caret : g_edit.anchor;
    int32_t* length = G(screen + EDIT_LENGTH);

    /* A two-byte glyph goes in whole or not at all. */
    if (!lo || first < 0 || last > *length || *length >= EDIT_BYTES
        || *length - last + first + 1 + ((hi & 0x80) != 0) > e.limit) {
        return 0;
    }

    char saved[EDIT_BYTES];
    const int n = *length;

    memcpy(saved, e.text, (size_t)n + 1);
    e.text[first] = 0;
    *length = first;
#ifdef RAC3_PAL
    if (hi & 0x80) {
        mp_func_L39_006AB7E0(screen, hi);
    }

    mp_func_L39_006AB7E0(screen, lo);
#else
    /* The NTSC-U program declares this function, and the ones cast below, with no parameters. Their
     * names are PAL's here too: the NTSC-U build puts its own in their place, and would take an
     * NTSC-U name that PAL has as well for PAL's function of that name. */
    if (hi & 0x80) {
        ((int (*)(int, unsigned))mp_func_L39_006AB7E0)((int)screen, hi);
    }

    ((int (*)(int, unsigned))mp_func_L39_006AB7E0)((int)screen, lo);
#endif

    /* The game took nothing: the text is as it was. */
    if (*length == first) {
        memcpy(e.text, saved, (size_t)n + 1);
        *length = n;
        return 0;
    }

    mpui_move(e, *length, 0);
    memcpy(e.text + *length, saved + last, (size_t)(n - last + 1));
    *length += n - last;

    return 1;
}

/* Types the character `code`, if the disc has it: the USB path of func_L39_006AAA08 asks the same
 * two functions. */
static void type_character(gaddr screen, uint32_t code) {
    if (code < 32 || code > 255 || (code >= 127 && code < 160)) {
        return;
    }
#ifdef RAC3_PAL
    if (code == 32 || mp_func_L39_006A90F0((int)code)) {
        insert_glyph(screen, (unsigned)mp_func_L39_006A8FB0((short)code));
    }
#else
    if (code == 32 || ((int (*)(int))mp_func_L39_006A90F0)((int)code)) {
        insert_glyph(screen, (unsigned)((int (*)(int))mp_func_L39_006A8FB0)((int)code));
    }
#endif
}

/* Moves the caret or deletes, by the MPUI_* key `key`; `extend` marks what the caret passes. */
static void edit_key(gaddr screen, int key, int extend) {
    mpui_edit e = edit_of(screen);

    mpui_edit_key(e, key, extend);
    GREF(int32_t, screen + EDIT_LENGTH) = (int32_t)strlen(e.text);
}

/* At the end of the text the game types by itself, as it does Shift, Caps, Done and Cancel. */
int mp_ui_keyboard_pad(gaddr screen, int event) {
    if (!event || screen != g_edit.owner) {
        return event;
    }
    if (g_edit.caret == GREF(int32_t, screen + EDIT_LENGTH) && g_edit.caret == g_edit.anchor) {
        g_edit.follow = 1;
        return event;
    }

    const int n = event == GAME_CROSS ? GREF(int32_t, screen + SCREEN_FOCUS) : -1;

    if (n == DELETE_WIDGET || event == GAME_SQUARE) {
        edit_key(screen, MPUI_BACKSPACE, 0);
        mp_func_L39_00688340(SOUND_DENIED, 0, 0);
    } else if (n == SPACE_WIDGET || event == GAME_R1) {
        insert_glyph(screen, 32);
        mp_func_L39_00688340(SOUND_MOVE, 0, 0);
    } else if (n >= KEY_FIRST && n <= KEY_LAST) {
        const uint8_t* p = G(mp_ui_widget(screen, n) + WIDGET_TEXT);

        insert_glyph(screen, p[0] & 0x80 ? (unsigned)p[0] * 256 + p[1] : p[0]);
        mp_func_L39_00688340(SOUND_SELECT, 0, 0);
    } else {
        return event;
    }

    return 0;
}

/* Returns the width of `length` bytes at `text` in the font in use. */
static int text_width(gaddr text, int length) {
    return mp_func_L39_00591F98((int)text, length, 1.0f);
}

/* Finds the part of the text `e`, `n` bytes long, that fits the line with the caret in it. */
static void fit_line(gaddr screen, mpui_edit e, int n) {
    const gaddr text = screen + EDIT_TEXT;
    const int room = (int)(LINE_WIDTH * PICTURE_W);
    int start = 0;

    memcpy(g_edit.measured, e.text, (size_t)n + 1);
    g_edit.measured_at = g_edit.caret;
    g_edit.x[0] = LINE_LEFT;
    g_edit.y = LINE_Y;
    g_edit.height = LINE_HEIGHT;
    mp_func_L39_00591BA0(GREF(int32_t, ELEMENT_FONT));

    while (start < g_edit.caret && text_width(text + (gaddr)start, g_edit.caret - start) > room) {
        start = mpui_next(e.text, start, 1);
    }
    for (int i = 0; i <= start; ++i) {
        g_edit.x[i] = LINE_LEFT;
    }

    int end = start;

    while (end < n) {
        const int next = mpui_next(e.text, end, 1);

        if (next <= end
            || (next > g_edit.caret && text_width(text + (gaddr)start, next - start) > room)) {
            break;
        }

        end = next;
    }

    g_edit.first = start;
    g_edit.last = end;
}

/* The game draws its line with the caret at the end (func_L39_006AB8F8). With the caret elsewhere,
 * the blinking element is placed after the text before it (func_L39_006ABA80), then the line gets
 * the whole visible part again. */
void mp_ui_keyboard_layout(gaddr screen) {
    if (screen != g_edit.owner || !screen) {
        return;
    }

    const int n = GREF(int32_t, screen + EDIT_LENGTH);

    if (n < 0 || n >= EDIT_BYTES || (int)strnlen(G(screen + EDIT_TEXT), EDIT_BYTES) != n) {
        end_edit();
        return;
    }
    if (g_edit.follow || g_edit.caret > n || g_edit.anchor > n) {
        mpui_move(edit_of(screen), n, 0);
        g_edit.follow = 0;
    }

    const gaddr line = mp_ui_widget(screen, LINE_WIDGET);

    if (!line) {
        return;
    }

    const gaddr table = GREF(gaddr, line + WIDGET_TABLE);
    const gaddr setter = GREF(gaddr, table + METHOD_SET_VALUE);
    const gaddr measure = GREF(gaddr, table + METHOD_MEASURE);
    const mpui_edit e = edit_of(screen);
    const int changed =
        !g_edit.height || g_edit.measured_at != g_edit.caret || strcmp(e.text, g_edit.measured);

    if (changed) {
        fit_line(screen, e, n);
    }
    if (!changed && g_edit.caret == n) {
        return;
    }

    GFRAME(buffer, EDIT_BYTES + 16);
    const gaddr bounds = buffer + EDIT_BYTES;
    const int start = g_edit.first, end = g_edit.last;

    memcpy(G(buffer), e.text + start, (size_t)(end - start));
    GREF(uint8_t, buffer + (gaddr)(end - start)) = 0;

    if (g_edit.caret != n) {
        const gaddr at = buffer + (gaddr)(g_edit.caret - start);
        const uint8_t save = GREF(uint8_t, at);

        GREF(uint8_t, at) = 0;
        GFN(void (*)(int, int), setter)((int)line, (int)buffer);
        GREF(int32_t, screen + EDIT_LENGTH) = g_edit.caret;
#ifdef RAC3_PAL
        mp_func_L39_006ABA80(screen);
#else
        ((int (*)(int))mp_func_L39_006ABA80)((int)screen);
#endif
        GREF(int32_t, screen + EDIT_LENGTH) = n;
        GREF(uint8_t, at) = save;
        GFN(void (*)(int, int), setter)((int)line, (int)buffer);
    }
    if (!changed) {
        return;
    }

    const float* r = G(bounds);

    if (end > start && GFN(int (*)(int, int), measure)((int)line, (int)bounds)) {
        const int width = text_width(buffer, end - start);
        const float scale = width > 0 ? (r[2] - r[0]) / (float)width : 0;

        g_edit.y = (r[1] + r[3]) * 0.5f;
        g_edit.x[start] = r[0];

        for (int i = start; i < end;) {
            i = mpui_next(e.text, i, 1);
            g_edit.x[i] = r[0] + scale * (float)text_width(buffer, i - start);
        }
    }

    for (int i = end + 1; i <= n; ++i) {
        g_edit.x[i] = g_edit.x[end];
    }
}

/* Puts the caret beside the letter at `x`. */
static void place_caret(gaddr screen, float x, int extend) {
    const mpui_edit e = edit_of(screen);
    int i = 0;

    while (e.text[i]) {
        const int next = mpui_next(e.text, i, 1);

        if (x < (g_edit.x[i] + g_edit.x[next]) * 0.5f) {
            break;
        }

        i = next;
    }

    mpui_move(e, i, extend);
}

int mp_ui_keyboard_point(
    gaddr screen, float x, float y, int pressed, int held, int click, int extend
) {
    if (screen != g_edit.owner) {
        return 0;
    }
    if (pressed) {
        g_edit.selecting = x >= 0.18f && x <= 0.82f && fabsf(y - g_edit.y) < g_edit.height * 0.5f;
    }
    if (!g_edit.selecting) {
        return 0;
    }
    if (pressed || held || click) {
        place_caret(screen, x, !pressed || extend);
    }

    g_edit.selecting = held;

    return 1;
}

/* Types what was pasted into the keyboard `screen`. */
static void type_paste(gaddr screen) {
    openrac_mp_ui* ui = mp_ui_context();
    char paste[801];

    if (ui == NULL || !openrac_mp_ui_take_paste(ui, screen, paste, sizeof paste)) {
        return;
    }

    for (const char* p = paste; *p;) {
        uint32_t code;
        const int n = mpui_character(p, &code);

        if (n) {
            type_character(screen, code);
        }

        p += n ? n : 1;
    }
}

/* Does what the keys that move the caret, mark or delete ask for. */
static void type_edit_keys(gaddr screen, const openrac_input* in) {
    static const struct {
        int usage, key, marks;
    } KEYS[] =
        {{0x50, MPUI_LEFT, 1},
         {0x4F, MPUI_RIGHT, 1},
         {0x4A, MPUI_HOME, 1},
         {0x4D, MPUI_END, 1},
         {0x4C, MPUI_DELETE, 0}};

    const int command =
        (in->keys[0xE0] | in->keys[0xE4] | in->keys[0xE3] | in->keys[0xE7]) & OPENRAC_KEY_HELD;

    /* Ctrl or Cmd with A. */
    if (command && mp_ui_key_edge(in, 0x04)) {
        edit_key(screen, MPUI_ALL, 0);
    }

    for (size_t n = 0; n < sizeof KEYS / sizeof KEYS[0]; n++) {
        if (mp_ui_key_edge(in, KEYS[n].usage)) {
            edit_key(screen, KEYS[n].key, KEYS[n].marks && mp_ui_shift_held(in));
        }
    }
}

/* Return and Escape stay the game's, through its own USB keys: func_L39_006AAA08 closes the
 * keyboard on them. While the online menus are up the letters are theirs: the lobby may hold its
 * keyboard open underneath. */
void mp_ui_keyboard_type(gaddr mgr) {
    static uint32_t last_tick;
    gaddr screen = 0;
    const openrac_input* in = openrac_mp_ui_input();

    if (rac3_front_shown() || mp_ui_top_screen(mgr, &screen) != SCREEN_KEYBOARD
        || !mp_ui_input_active(in)) {
        end_edit();
        return;
    }

    const mpui_edit e = edit_of(screen);
    const int length = GREF(int32_t, screen + EDIT_LENGTH);

    if (length < 0 || length >= EDIT_BYTES || (int)strnlen(e.text, EDIT_BYTES) != length) {
        end_edit();
        return;
    }

    openrac_game_text_input(1);

    if (g_edit.owner != screen || g_edit.caret > length || g_edit.anchor > length) {
        g_edit.owner = screen;
        g_edit.height = 0;
        g_edit.selecting = 0;
        mpui_move(e, length, 0);
    }
    /* The window's keys are good for one update. */
    if (last_tick == in->tick) {
        return;
    }

    last_tick = in->tick;
    type_edit_keys(screen, in);
    type_paste(screen);
    memset(G(KEYBOARD_KEYS), 0, 4 * (KEYBOARD_KEYS_MAX + 1));

    for (int i = 0; i < KEYBOARD_KEYS_MAX; ++i) {
        uint32_t code;

        if (openrac_game_text_take(&code, 1) != 1) {
            break;
        }
        if (code == 10 || code == 27) {
            GREF(int32_t, KEYBOARD_KEYS) = 1;
            GREF(uint32_t, KEYBOARD_KEYS + 4u) = code;
            break;
        }
        if (code == 8) {
            edit_key(screen, MPUI_BACKSPACE, 0);
        } else if (code != 9) {
            /* Tab moves the focus instead. */
            type_character(screen, code);
        }
    }
}

/* The keyboard draws the letters and the blinking caret itself. */
void mp_ui_keyboard_draw(gaddr mgr) {
    gaddr top;

    if (!g_edit.owner || g_edit.anchor == g_edit.caret
        || mp_ui_top_screen(mgr, &top) != SCREEN_KEYBOARD || top != g_edit.owner) {
        return;
    }

    const float a = g_edit.x[g_edit.anchor], b = g_edit.x[g_edit.caret];
    const float x = fminf(a, b) * PICTURE_W, y = (g_edit.y - 0.017f) * PICTURE_H;
    const float rect[4] = {x, y, x + fabsf(a - b) * PICTURE_W, y + 0.034f * PICTURE_H};
    const uint32_t gold = 0x332299DEu;
    const uint32_t colours[4] = {gold, gold, gold, gold};
    const gaddr at = GREF(gaddr, rac3_ui2d_mp_level().cursor);

    rac3_ui_adapter_install();
    openrac_frame_anchor(at < 0x02000000u ? at : 0);
    openrac_ui_draw_rect(NULL, rect, NULL, colours, OPENRAC_UI_FLAT);
}

/* Goes through the same alphabet as the game's own chat line (func_L39_006DA090). */
void mp_ui_keyboard_share(void) {
    /* The keys in the order of the port's own keyboard, as places in the disc's table. */
    static const uint8_t ORDER[] = {26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 43, 44, 16, 22, 4,
                                    17, 19, 24, 20, 8,  14, 15, 41, 42, 0,  18, 3,  5,  6,  7,
                                    9,  10, 11, 39, 40, 25, 23, 2,  21, 1,  13, 12, 36, 37, 38};
    /* The table of each language: the disc has Spanish and German the other way round, and uses
     * English for a language it does not know. */
    static const uint8_t TABLES[] = {0, 0, 1, 3, 2, 4};
    /* How many pages each table has. NTSC-U's English one has no accented letters. */
#ifdef RAC3_NTSC
    static const uint8_t PAGES[] = {2, 3, 3, 3, 4};
#else
    static const uint8_t PAGES[] = {4, 3, 3, 3, 4};
#endif
    struct openrac_match_hud* hud = &openrac_online.hud;
    const unsigned language = (unsigned)openrac_game_language;
    const int table = language < sizeof TABLES ? TABLES[language] : 0;

    mp_func_L39_00595020();

    for (int c = 0xA1; c < 256; c++) {
        const int code = mp_func_L39_00595430(c);

        hud->glyphs[c] = code > 32 && (code < 127 || (code & 0x8000)) ? (uint16_t)code : 0;
    }

    GFRAME(buf, 32);
    hud->pages = PAGES[table];

    for (int page = 0; page < hud->pages; page++) {
        for (int key = 0; key < 45; key++) {
            const gaddr at = KEY_TABLES + 520u * table + 10u * ORDER[key] + 2u * page;
            const unsigned c = GREF(uint16_t, at);
            const unsigned glyph = c < 127 ? c : c < 256 ? hud->glyphs[c] : 0;
            char* out = hud->keys[page][key];

            memset(out, 0, 4);

            if (glyph > 32) {
                GREF(uint8_t, buf) = glyph > 255 ? (uint8_t)(glyph >> 8) : (uint8_t)glyph;
                GREF(uint8_t, buf + 1) = glyph > 255 ? (uint8_t)glyph : 0;
                GREF(uint8_t, buf + 2) = 0;
                mp_func_L39_005958A0((int)buf + 8, (int)buf, 2);
                memcpy(out, G(buf + 8), 3);
            }
        }
    }
}
