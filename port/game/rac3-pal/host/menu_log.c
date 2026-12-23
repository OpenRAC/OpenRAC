/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * OPENRAC_RAC3_MENU_LOG=PATH: one line a frame of what the front end showed, for the scripted menu
 * walk (port/tools/game_checks/rac3/menus.py): the window frame, the front end's state words (mode, boot
 * state, boot screen, the pad's held and pressed buttons) and every string the font printed that
 * frame (func_0038EBC8, ui2d.c), with its place. Development only: nothing reads it otherwise. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "exec.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"
#include "rac3_version.h"

/* Adds a string the font printed at (`x`, `y`) to the frame's line; a `length` below 0 runs to its
 * end. */
void rac3_menu_log_text(float x, float y, gaddr text, int length);
/* Opens the menu log when OPENRAC_RAC3_MENU_LOG names a file, and sets its frame hook. */
void rac3_menu_log_install(void);

static FILE* g_log;
static int g_checked;
static char g_texts[16384];
static size_t g_used;

/* Reads the 32-bit word at `at` in game memory. */
static uint32_t word(gaddr at) {
    uint32_t v;

    memcpy(&v, G(at), sizeof v);
    return v;
}

/* Opens the log on the first call. Returns whether it is open. */
static int open_log(void) {
    /* The setting is read once, on the first call. */
    if (!g_checked) {
        g_checked = 1;
        const char* path = openrac_env_string("OPENRAC_RAC3_MENU_LOG");

        /* Without OPENRAC_RAC3_MENU_LOG the log stays off. */
        if (path != NULL && *path != '\0') {
            g_log = fopen(path, "w");
        }
    }

    return g_log != NULL;
}

void rac3_menu_log_text(float x, float y, gaddr text, int length) {
    /* With the log off there is nothing to note. */
    if (!open_log()) {
        return;
    }

    /* A print of no characters (a wrapped notice's blank line) shows nothing. Below 0x40000000 the
     * text is in RAM or an alias of it; above, in the scratchpad or a translated function's frame. */
    if (text == 0 || length == 0) {
        return;
    }
    /* The font's own codes (button glyphs below 0x20, accented letters from 0x80) as \xNN, so the
     * line stays plain text. */
    char line[1024];
    const char* s = (const char*)G(text < 0x40000000u ? text & 0x01FFFFFFu : text);
    size_t out = 0;

    /* The copy stops at the print's length, the string's end or a full line. */
    for (size_t n = 0; (length < 0 || n < (size_t)length) && s[n] != '\0' && out + 5 < sizeof line;
         ++n) {
        const unsigned char c = (unsigned char)s[n];

        /* Codes outside printable ASCII, and the line's own separators, are written escaped. */
        if (c < 0x20u || c >= 0x7Fu || c == '|' || c == '\\') {
            out += (size_t)snprintf(line + out, sizeof line - out, "\\x%02X", c);
        } else {
            line[out++] = (char)c;
        }
    }

    line[out] = '\0';
    const int w =
        snprintf(g_texts + g_used, sizeof g_texts - g_used, "\t%d,%d|%s", (int)x, (int)y, line);

    /* A string that does not fit in the frame's buffer is dropped. */
    if (w > 0 && g_used + (size_t)w < sizeof g_texts) {
        g_used += (size_t)w;
    }
}

/* Marks the frame with the multiplayer map that runs, as the menus mark theirs with the screen
 * (mp_ui.c). The maps are the programs after the menus' 39. */
static void mark_map(void) {
    const int map = openrac_game_loaded_overlay();

    if (rac3_exec_program() != RAC3_EXEC_MULTIPLAYER || map < 40 || map > 55) {
        return;
    }

    const int w = snprintf(g_texts + g_used, sizeof g_texts - g_used, "\t-1,-1|@mp map=%d", map);

    /* A mark that does not fit in the frame's buffer is dropped. */
    if (w > 0 && g_used + (size_t)w < sizeof g_texts) {
        g_used += (size_t)w;
    }
}

/* The frame hook another part set before the log's, which runs first (loading.c's skip). */
static void (*g_previous)(unsigned frame);

/* Writes the frame's line: the front end's state words and the strings printed since the last
 * one. */
static void on_frame(unsigned frame) {
    /* The log only watches: the hook that was there keeps running. */
    if (g_previous != NULL) {
        g_previous(frame);
    }

    /* With the log off there is nothing to write. */
    if (!open_log()) {
        return;
    }

    mark_map();

    const gaddr pad = word(RAC3_ADDR(0x001D52FCu));

    fprintf(
        g_log,
        "%u\tmode=%d\tstate=%d\tboot=%d\tscreen=%d\theld=%04x\tpressed=%04x%s\n",
        frame,
        (int)word(RAC3_ADDR(0x001D5B94u)),
        (int)word(RAC3_ADDR(0x001D5458u)),
        (int)word(RAC3_ADDR(0x001D568Cu)),
        (int)word(RAC3_ADDR(0x001D5690u)),
        pad ? word(pad + 0x1A0u) & 0xFFFFu : 0u,
        pad ? word(pad + 0x1A4u) & 0xFFFFu : 0u,
        g_texts
    );
    fflush(g_log);
    g_used = 0;
    g_texts[0] = '\0';
}

void rac3_menu_log_install(void) {
    /* The frame hook is set only when the log opened. */
    if (open_log()) {
        g_previous = openrac_game_on_frame;
        openrac_game_on_frame = on_frame;
    }
}
