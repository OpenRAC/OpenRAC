/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: the routines that set how the next things are drawn (blending, tests, filters,
 * what a draw is cut to), as Ratchet & Clank's (rac1/host/draw_settings.c). Each runs as the game's
 * C, and what it sent is kept as the state the 2D layer's quads are recorded with
 * (common/lib/ui_state.h). The other routines that set some of it with their own work tell of it
 * where they are wrapped (render_panel.c, screen_fade.c, picture.c, strips.c).
 */
#include <stdarg.h>

#include "../../common/lib/ui_state.h"
#include "../../common/lib/ui_textures.h"
#include "game_protos.h"
#include "rac2.h"

/* PutDrawBufferSmall: the draw environment of the small buffer. */
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_00284FC0, func_00284FC0__game, (void), ())
/* VU1_addDataRef: a table of the game's own, sent by its address. */
OPENRAC_SETTINGS_ROUTINE(
    RAC2_LIST_CURSOR,
    func_002FC410,
    func_002FC410__game,
    (unsigned int data, unsigned int size),
    (data, size)
)
/* gfx_set_scissor_clamped: the columns and lines drawn. */
OPENRAC_SETTINGS_ROUTINE(
    RAC2_LIST_CURSOR,
    func_002FC620,
    func_002FC620__game,
    (int x0, int x1, int y0, int y1),
    (x0, x1, y0, y1)
)
/* gfx_append_vu1_preset_a, _b and _c: three tables of settings. */
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_002FC748, func_002FC748__game, (void), ())
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_002FC7A8, func_002FC7A8__game, (void), ())
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_002FC808, func_002FC808__game, (void), ())
/* The levels' own copies of the three tables' routines. */
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_L00_0037B6F0, func_L00_0037B6F0__game, (void), ())
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_L00_0037B750, func_L00_0037B750__game, (void), ())
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_L00_0037B7B0, func_L00_0037B7B0__game, (void), ())
/* gfx_append_gs_packet_tag_a, _b: the levels' own copies of the frame's copy (screen_fade.c). */
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_L00_002F08D0, func_L00_002F08D0__game, (void), ())
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_L00_002F0930, func_L00_002F0930__game, (void), ())

/* The most words gfx_append_vectors_to_packet takes: its registers' worth. */
#define VECTOR_WORDS 7

/* gfx_append_vectors_to_packet: `count` settings, each a name and its word (the ships' gauges). */
void func_L08_00389B68(int count, ...) {
    const gaddr before = GREF(gaddr, RAC2_LIST_CURSOR);
    uint64_t words[VECTOR_WORDS];
    va_list list;

    va_start(list, count);

    /* Every word the routine's own C reads, given or not. */
    for (int i = 0; i < VECTOR_WORDS; ++i) {
        words[i] = va_arg(list, uint64_t);
    }

    va_end(list);
    func_L08_00389B68__game(
        count, words[0], words[1], words[2], words[3], words[4], words[5], words[6]
    );
    openrac_ui_state_sent(before, GREF(gaddr, RAC2_LIST_CURSOR));
}

/* The game's texture list: its count and its entries (render.c's). */
#define TEXTURE_COUNT OPENRAC_DATA(RAC2_ADDR(0x001B15FCu))
#define TEXTURE_ENTRIES OPENRAC_DATA(RAC2_ADDR(0x001B9340u))

/* SetupGifPaging: the textures named so far go to the 2D layer, and the list starts again. */
void func_0027C540__game(int keep_entries);

void func_0027C540(int keep_entries) {
    openrac_ui_textures_record(RAC2_LIST_CURSOR);
    func_0027C540__game(keep_entries);
    openrac_ui_textures_start(TEXTURE_COUNT, TEXTURE_ENTRIES);
}
