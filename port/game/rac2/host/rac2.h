/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Going Commando's host C, one copy for every disc (USA v1.01, PAL, USA v2.00; port/game/rac2/README.md).
 *
 * The files here are compiled into each release's program (hostgen.json, "host_shared") with that
 * release's translation and its tables (port/game/rac2-<release>/host). They are written with v1.01's
 * names for the game's functions (func_0027F538, func_L05_0041DF58, func_0027F640__game), which another
 * release's build writes as its own before compiling (rac2_names.tsv, trespasser/translator/match/release_host.py),
 * and its addresses and constants inside RAC2_ADDR(), RAC2_LADDR() and RAC2_K(), which rac2_version.h
 * turns into the release's: a fix written here holds for every disc.
 */
#ifndef OPENRAC_RAC2_H
#define OPENRAC_RAC2_H

/* A release's addresses, constants and layout. */
#include "rac2_version.h"

#if !defined(RAC2_ADDR) || !defined(RAC2_LADDR) || !defined(RAC2_K) || !defined(RAC2_LEVEL_BASE)
#error "rac2_version.h must define RAC2_ADDR, RAC2_LADDR and the release's layout"
#endif

/* A function's name in this release, as a string (for logs and tables that name functions). */
#define RAC2_NAME_(f) #f
#define RAC2_NAME(f) RAC2_NAME_(f)

#include <stdint.h>

/* A row's box (openrac/game_host.h). */
struct openrac_menu_row_box;

/* The display list's write pointer (g_dma_packet_cursor; the loaded program's copy): where the game's
 * next packet goes, and so the frame recorder's place for what host C hands the window next
 * (openrac/frame.h, openrac_frame_anchor_at). Nothing is written into the list. */
#define RAC2_LIST_CURSOR OPENRAC_DATA(RAC2_ADDR(0x001B22A8u))
/* Marks the list's place for what host C hands the window next. */
#define rac2_anchor() openrac_frame_anchor_at(RAC2_LIST_CURSOR)

/* The levels, by the game's own numbers (tools.c's names; NULL for a number with no program). */
#define RAC2_LEVELS 31
extern const char* const rac2_level_names[RAC2_LEVELS];
/* A level started as the developer tools start one (tools.c): from the title a new game's save
 * first when `new_game`, the level held as the destination until its program is in; from a level,
 * RequestLevelExit to it. */
void rac2_start_level(int level, int new_game);
/* The programs loaded since the start: each level's and the title's (level.c, ParseBin). */
uint32_t rac2_program_loads(void);
/* Each tick before the follow camera at `camera` reads the stick (camera_latch.c): its NaN or
 * infinite numbers put back from the last good tick (camera_guard.c). */
void rac2_camera_guard(uint32_t camera);
/* Once a frame, before the mods' tick (tools.c's on_frame): what the play calls follow over time
 * (play.c). */
void rac2_play_frame(void);
/* The play calls' table installed (play.c, from rac2_install_tools). */
void rac2_install_play(void);
/* The mods' pages in the title's main menu (mod_pages.c): the table installed (from
 * rac2_install_tools); the label of a text id of theirs, or 0; whether one of them is drawn by the
 * 16:9 page's object now (its update then only moves the panel), and its draw, the page's title put
 * in `title` (options.c's wraps). */
void rac2_install_mod_pages(void);
/* Returns the label of a mods' page text id `id`, or 0 when the id is not theirs. */
uint32_t rac2_mod_pages_text(int id);
/* Runs the page object's update while a mods' page is drawn: 1 when one is (only the panel
 * moves). */
int rac2_mod_pages_tick(void);

/* Cutscenes in 16:9 (cutscene_wide.c), each frame (tools.c's on_frame): tells the frame whether to
 * zoom the game's view to the picture's width, from the game's bar flag. */
void rac2_cutscene_widescreen_frame(void);

/* The flight between planets drawn now, by its lump's number, or -1 when there is none (tools.c). */
int rac2_flight(void);
/* Draws the mods' page shown, its title put in `title` (`title_bytes` long): 1 when one is
 * drawn. */
int rac2_mod_pages_draw(char* title, unsigned title_bytes);
/* The two hint lines (0: Cross's, 1: Triangle's) a mod's page shows in the panel's hint box. */
uint32_t rac2_mod_pages_hint(int which);
/* The pause menu's (options.c's Options list, after Video): the mods' items shown (at most
 * OPENRAC_UI_PAUSE_ITEMS_MAX), item `index`'s label's and description's text ids, its page (a copy
 * of the Camera page's description) made known, and the text a pause page's title is drawn from. */
int rac2_mod_pause_items(void);
/* Returns the text id of mod item `index`'s label. */
int rac2_mod_pause_label_text(int index);
/* Returns the text id of mod item `index`'s description. */
int rac2_mod_pause_help_text(int index);
/* Makes `page`, a copy of the Camera page's description, known as mod item `index`'s page. */
void rac2_mod_pause_page(int index, uint32_t page);
/* Returns the text a pause page's title is drawn from. */
uint32_t rac2_mod_pause_title(void);
/* The pause menu's Specials list's (options.c, its last row): whether the mods' row is shown (one
 * for all their items: with several it opens a list of them), its label's and description's text
 * ids, its page (a copy of the Camera page's description) made known, and the row chosen: the page
 * shown is then the Specials page, which Triangle on the item's page goes back to. */
int rac2_mod_specials_items(void);
int rac2_mod_specials_label_text(void);
int rac2_mod_specials_help_text(void);
void rac2_mod_specials_page(uint32_t page);
void rac2_mod_specials_chosen(void);

/* A box of flat colour in the game's screen (512 by 416, fractions kept), ABGR with 0x80 opaque
 * (ui2d.c). */
void rac2_ui_box(float left, float top, float right, float bottom, uint32_t colour);
/* Whether the pause menu's mod item `index` is the built-in keyboard and mouse's (its list row
 * shows a keyboard; mod_pages.c). */
int rac2_mod_pause_is_keyboard(int index);

/* The medium font centred on x, drawn smaller when wider than `max_width` (font.c). */
void rac2_print_fit(int x, int y, uint32_t colour, uint32_t text, int max_width);

/* The port's pages in the game's option panels (page_rows.c): rows drawn as the Camera page draws
 * its own, its colours, and at most RAC2_PAGE_SHOWN at a time. */
#define RAC2_PAGE_SHOWN 7
#define RAC2_PAGE_ROW_CHOSEN 0x80D0D0D0ull /* the cursor's row (func_0033C738's) */
#define RAC2_PAGE_ROW_OTHER 0x70808080ull  /* the other rows */
#define RAC2_PAGE_ROW_DIM 0x40505050ull    /* a row that cannot be chosen (assumed) */
#define RAC2_PAGE_ROW_TEXT 0x70B0B0A0ull   /* the rows' text */
/* How many of `rows` show now, the first shown in `*top`, moved so that the cursor's row shows. */
int rac2_page_rows_window(int rows, int cursor, int* top);
/* The box of each of the `shown` rows, for the mods (openrac_menu_rows_options). */
void rac2_page_row_boxes(int shown, struct openrac_menu_row_box* boxes);
/* Row `slot` of the `shown` rows. */
void rac2_page_row_draw(int slot, int shown, unsigned long long colour, const char* text);
/* Row `slot` of the `shown` rows of a list (OPENRAC_UI_LIST): `left` from the left of the row's
 * room, `right` to its right, each drawn smaller when they do not fit together. */
void rac2_page_pair_draw(
    int slot, int shown, unsigned long long colour, const char* left, const char* right
);
/* The marks that say rows are hidden above or below the window. */
void rac2_page_marks_draw(int top, int shown, int rows);
/* A text in place of the rows (a question), broken into lines that fit the panel. */
void rac2_page_text_draw(const char* text, unsigned long long colour);

/* The level's collision triangles in a box (collision_triangles.c, openrac_api.collision_triangles). */
int rac2_collision_triangles(const float lo[3], const float hi[3], void* out, int max);

#endif /* OPENRAC_RAC2_H */
