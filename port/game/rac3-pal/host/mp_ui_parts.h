/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What the files that work on level 39's own screens share (mp_ui.c and mp_ui_*.c): how a screen
 * and its widgets lie in memory, and what each file offers the others. Call on the game thread. */
#ifndef OPENRAC_RAC3_MP_UI_PARTS_H
#define OPENRAC_RAC3_MP_UI_PARTS_H

#include <stddef.h>
#include <stdint.h>

#include "mp_menus.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/mp_ui.h"
#include "openrac/openrac_mod.h"

/* A screen object: how many widgets it has, their addresses and the number of the focused one. */
#define SCREEN_WIDGET_COUNT 0x10Cu
#define SCREEN_WIDGETS 0x110u
#define SCREEN_FOCUS 0x290u
#define SCREEN_BYTES 0x8768u /* the largest object, the city's (L39_00686810) */

/* A widget: its mode, its place (centre x, centre y, width, height, shares of the picture) and its
 * table of functions. */
#define WIDGET_MODE 0x4u
#define WIDGET_RECT 0x50u
#define WIDGET_TABLE 0x60u

/* A widget's modes. A text from MODE_PICKED on can have the cursor. */
#define MODE_HIDDEN 0
#define MODE_SHOWN 1
#define MODE_DISABLED 2
#define MODE_PICKED 3

/* The menus' sounds (func_L39_00688340). */
#define SOUND_MOVE 3
#define SOUND_SELECT 4
#define SOUND_DENIED 5

/* The picture the menus are laid out in. */
#define PICTURE_W 512.0f
#ifdef RAC3_PAL
#define PICTURE_H 448.0f
#else
#define PICTURE_H 416.0f
#endif

/* Returns the address of widget `n` of `screen`. */
static inline gaddr mp_ui_widget(gaddr screen, int n) {
    return GREF(gaddr, screen + SCREEN_WIDGETS + 4u * (gaddr)n);
}

/* Returns whether the window's input is the menus': it has the focus and nothing lies over it. */
static inline int mp_ui_input_active(const openrac_input* in) {
    return in && in->focused && !in->captured && !in->overlay;
}

/* Returns whether the key with the USB number `usage` went down in this frame. */
static inline int mp_ui_key_edge(const openrac_input* in, int usage) {
    return (in->keys[usage] & OPENRAC_KEY_PRESSED) != 0;
}

/* Returns whether a Shift key is held. */
static inline int mp_ui_shift_held(const openrac_input* in) {
    return (in->keys[0xE1] | in->keys[0xE5]) & OPENRAC_KEY_HELD;
}

/* mp_ui.c */

/* Returns the id of the screen that takes the input, the top popup or the current screen, and its
 * object in `screen`. Returns -1 when there is none. */
int mp_ui_top_screen(gaddr mgr, gaddr* screen);

/* Returns whether the current screen has the input, with no popup over it. */
int mp_ui_interactive(gaddr mgr);

/* Returns whether the current screen is the staging room of an online game. */
int mp_ui_in_room(void);

/* Returns whether that room takes the input and its match has not started. */
int mp_ui_room_open(gaddr mgr);

/* Forgets the current screen and what the last server's session answered. */
void mp_ui_forget(void);

/* mp_ui_notices.c */

/* Shows the next notice that waits, once the lobby can show one. */
void mp_ui_show_notices(gaddr mgr);

/* Returns whether a box is open over the staging room. */
int mp_ui_room_notice(void);

/* Drops what a lost session's server still had to say. */
void mp_ui_drop_notices(void);

/* Tells the game that the room refused what the player asked for, once its lobby is up. */
void mp_ui_deliver_refusal(gaddr mgr);

/* mp_ui_server.c */

/* Returns what holds the server's texts, the touch on the picture and the clipboard. It is made at
 * the first call of a session. NULL without memory. */
openrac_mp_ui* mp_ui_context(void);

/* Starts anew when the session is another than at the last call. */
void mp_ui_sync(void);

/* Copies `text`, a server's UTF-8, to `out` in what the game's font prints. */
void mp_ui_printable(const char* text, char* out, size_t size);

/* mp_ui_keyboard.c */

/* Before the manager's update: types the keys and what was pasted into the on-screen keyboard. */
void mp_ui_keyboard_type(gaddr mgr);

/* Gives the on-screen keyboard `screen` the pad's `event`. Returns the event the game still sees. */
int mp_ui_keyboard_pad(gaddr screen, int event);

/* Puts the caret and the part of the text around it where the player edits. */
void mp_ui_keyboard_layout(gaddr screen);

/* Marks text with the pointer at `x`, `y` (shares of the picture). Returns 1 while it does. */
int mp_ui_keyboard_point(
    gaddr screen, float x, float y, int pressed, int held, int click, int extend
);

/* Stops marking text. */
void mp_ui_keyboard_release(void);

/* Draws the marked text's strip, over the keyboard. */
void mp_ui_keyboard_draw(gaddr mgr);

/* Ends the editing unless `screen` is the keyboard being edited. */
void mp_ui_keyboard_keep(gaddr screen);

/* Keeps the disc's keys and letters for the chat in a match, where they are not loaded. */
void mp_ui_keyboard_share(void);

/* mp_ui_pointer.c */

/* Returns whether the menus' next event for `screen` comes from the pad record `pad`. */
int mp_ui_owns_input(gaddr mgr, gaddr pad, int id, gaddr screen);

/* Tells the pointer that the manager's next update begins. */
void mp_ui_input_begin(void);

/* Adds the mouse, the touch and the keyboard to the pad's `event`. Returns the event the game
 * sees. */
int mp_ui_pointer_event(gaddr mgr, gaddr screen, int id, int event);

/* mp_ui_backdrop.c */

/* Draw the menus' backdrop alone, or with every element the game placed, over the whole window. */
int mp_ui_draw_backdrop(int a0);
int mp_ui_draw_elements(int a0);

#endif
