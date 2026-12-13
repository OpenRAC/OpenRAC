/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The mods' texts (openrac_api.text_table, interface 1.43) where the game shows text without
 * asking msg_string (host/options.c asks the mods' table there):
 *
 * - The help messages. The help window takes its text from the table of help messages in use
 *   (help_msgs: 16-byte entries, +0 the text's address, +4 its id) at the entry it shows
 *   (g_help_state +0x20, of +0x2C entries): link_localized_display_text measures it as the window
 *   opens, Help_Update prints it each frame. Before each, the entry shown is pointed at the mods'
 *   text of its id. The table is the game's copy of the disc's, read again at each level load and
 *   by the pause menu's help, so pointing at the shown entry when it is read needs no watch of
 *   those loads; the game reads the text through the pointer only.
 * - The subtitles of the travel scenes (draw_subtitles: render_sequence +0x34 the time, +0x4C the
 *   list: 16-byte lines, a start and an end time, then a 16-bit offset from the list to each
 *   language's text; a negative start ends it). An offset cannot reach a text of the port's, so
 *   for the line showing, keyed by its text in the disc's first language (OPENRAC_GAME_TEXT_LINE),
 *   the game is given a list of that line alone, with the mods' text, for the time it draws.
 */
#include "rac1.h"

/* The executable's globals read here, where the port keeps them (OPENRAC_DATA): the bare
 * address is another word. */
/* The help messages in use (help_msgs, a pointer) and the help window's state (g_help_state). */
#define HELP_MSGS OPENRAC_DATA(RAC1_ADDR(0x0015F780u))
#define HELP_STATE OPENRAC_DATA(RAC1_ADDR(0x001997D0u))
/* g_help_state: the entry shown, and the entries in the table. */
#define HELP_SHOWN 0x20u
#define HELP_COUNT 0x2Cu
/* An entry: its text's address, its id. */
#define HELP_ENTRY_SIZE 16u
#define HELP_TEXT 0x0u
#define HELP_ID 0x4u

/* The scene playing (render_sequence): its time and its subtitles' list. */
#define SEQUENCE OPENRAC_DATA(RAC1_ADDR(0x0018CC20u))
#define SEQUENCE_TIME 0x34u
#define SEQUENCE_SUBS 0x4Cu
/* A subtitle's line: its start and end times, then the offset of each language's text. */
#define SUB_SIZE 16u
#define SUB_START 0x0u
#define SUB_END 0x2u
#define SUB_TEXTS 0x4u
#define SUB_LANGUAGES 6
/* The most bytes of a mod's text, with its 0 (openrac_api.text_table). */
#define TEXT_MAX 1024u

/* Points the help entry shown at the mods' text of its id, where a mod has one. */
static void point_help_shown(void) {
    const gaddr table = GREF(uint32_t, HELP_MSGS);
    const int32_t count = GREF(int32_t, HELP_STATE + HELP_COUNT);
    const int32_t shown = GREF(int32_t, HELP_STATE + HELP_SHOWN);

    /* No help list, or no entry shown: nothing to point. */
    if (table == 0 || shown < 0 || shown >= count) {
        return;
    }

    const gaddr entry = table + (uint32_t)shown * HELP_ENTRY_SIZE;
    const gaddr text = openrac_game_mod_text(OPENRAC_GAME_TEXT_ID, GREF(uint32_t, entry + HELP_ID));

    /* No mod has a text of this id: the game's stays. */
    if (text != 0) {
        GREF(uint32_t, entry + HELP_TEXT) = text;
    }
}

/* link_localized_display_text (func_001FE588): opens the help window, measured to its text. */
void func_001FE588(void) {
    point_help_shown();
    func_001FE588__game();
}

/* Help_Update (func_001FE6C0): the help window's state, and its text printed while it is open. */
void func_001FE6C0(void) {
    point_help_shown();
    func_001FE6C0__game();
}

/* The line of `subs` showing at `time`, as draw_subtitles finds it: 0 for none. */
static gaddr subtitle_showing(gaddr subs, int32_t time) {
    /* Each line up to the list's end, a start below 0. */
    for (gaddr line = subs; GREF(int16_t, line + SUB_START) >= 0; line += SUB_SIZE) {
        /* The line whose time span holds `time`. */
        if (GREF(int16_t, line + SUB_START) <= time && time <= GREF(int16_t, line + SUB_END)) {
            return line;
        }
    }

    return 0;
}

/* draw_subtitles (func_001F4F90): the line showing in the travel scene, in its frame. */
void func_001F4F90(void) {
    /* The one-line list the game is given: the line, the end of the list, the text. */
    static gaddr own = 0;
    const gaddr subs = GREF(uint32_t, SEQUENCE + SEQUENCE_SUBS);

    const gaddr line =
        subs != 0 ? subtitle_showing(subs, GREF(int32_t, SEQUENCE + SEQUENCE_TIME)) : 0;
    const gaddr text = line != 0
                           ? openrac_game_mod_text(
                                 OPENRAC_GAME_TEXT_LINE,
                                 openrac_game_text_hash(subs + GREF(int16_t, line + SUB_TEXTS))
                             )
                           : 0;

    /* No line showing, or no mod's text for it: the game draws its own. */
    if (text == 0) {
        func_001F4F90__game();
        return;
    }

    /* The list's room in game memory, made at the first mod's line. */
    if (own == 0) {
        own = openrac_guest_static(2u * SUB_SIZE + TEXT_MAX);
    }

    /* Every language's offset leads to the mods' text, after the line and the list's end. */
    memcpy(G(own), G(line), SUB_SIZE);

    /* Each language's text offset. */
    for (int i = 0; i < SUB_LANGUAGES; i++) {
        GREF(int16_t, own + SUB_TEXTS + 2u * (uint32_t)i) = (int16_t)(2u * SUB_SIZE);
    }

    GREF(int16_t, own + SUB_SIZE + SUB_START) = -1;
    strncpy((char*)G(own + 2u * SUB_SIZE), (const char*)G(text), TEXT_MAX - 1u);
    GREF(char, own + 2u * SUB_SIZE + TEXT_MAX - 1u) = 0;

    GREF(uint32_t, SEQUENCE + SEQUENCE_SUBS) = own;
    func_001F4F90__game();
    GREF(uint32_t, SEQUENCE + SEQUENCE_SUBS) = subs;
}
