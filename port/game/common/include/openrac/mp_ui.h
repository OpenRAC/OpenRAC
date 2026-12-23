/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What a server tells its players in its description (port/mpui/description.h), and the touch, the
 * clipboard and the window's input the multiplayer menus share, as the games' C uses them. The
 * description's pages are the online menus' (openrac_front_describe). Implemented in
 * lib/mp_ui.cpp. The binding owns its context (openrac_mp_ui_create); the game's thread alone calls
 * it. */
#ifndef OPENRAC_MP_UI_H
#define OPENRAC_MP_UI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What the server described. */
typedef struct openrac_mp_ui openrac_mp_ui;

/* Frontend input snapshot for disc builds, or NULL in a headless binding. */
struct openrac_input;
/* The window can supply shared menu input when a seat assignment hides it
 * from the first player's mod API. Returning NULL uses the usual snapshot. */
typedef const struct openrac_input* (*openrac_mp_ui_input_source)(void);
void openrac_mp_ui_set_input_source(openrac_mp_ui_input_source source);
const struct openrac_input* openrac_mp_ui_input(void);

/* One topmost game screen owns a finger until release. The frontend feeds real
 * finger events in picture fractions. A tap commits on release, a swipe never
 * commits. Scroll is positive for a finger moving up. */
enum {
    OPENRAC_MP_UI_DOWN_TOUCH,
    OPENRAC_MP_UI_MOVE_TOUCH,
    OPENRAC_MP_UI_UP_TOUCH,
    OPENRAC_MP_UI_CANCEL_TOUCH
};

typedef struct {
    float x, y, start_x, start_y;
    int pressed, held, tap, rows, back;
} openrac_mp_ui_contact;

/* Change of screen, overlay, editor or context cancels outstanding input. */
void openrac_mp_ui_bind(openrac_mp_ui* ui, int overlay, uint32_t owner, int editing);
int openrac_mp_ui_touch(int overlay, uint64_t finger, int phase, float x, float y);
int openrac_mp_ui_contact_read(openrac_mp_ui* ui, uint32_t owner, openrac_mp_ui_contact* out);
void openrac_mp_ui_blur(void);

/* Paste is opt-in on a local editor only. The clipboard never enters a description. */
int openrac_mp_ui_editing(int overlay);
void openrac_mp_ui_paste(int overlay, const char* utf8);
int openrac_mp_ui_take_paste(openrac_mp_ui* ui, uint32_t owner, char* text, int size);

/* Makes a context with no description, or NULL without memory. */
openrac_mp_ui* openrac_mp_ui_create(void);
/* Frees a context made by openrac_mp_ui_create (NULL does nothing). */
void openrac_mp_ui_destroy(openrac_mp_ui* ui);

/* Takes a server's description in place of the last. Returns 0 for one that is refused, which
 * leaves the last. */
int openrac_mp_ui_describe(openrac_mp_ui* ui, const char* json, size_t size);
/* The description's lobby texts: 0 its message of the day ("" when it has none), then its
 * announcements in order; NULL past the last. Valid until the next description. */
const char* openrac_mp_ui_text(openrac_mp_ui* ui, int n);
/* The players a room holds by the description, or `fallback` when it says nothing. */
int openrac_mp_ui_max_players(openrac_mp_ui* ui, int fallback);

#ifdef __cplusplus
}
#endif

#endif
