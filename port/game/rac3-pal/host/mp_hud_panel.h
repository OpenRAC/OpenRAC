/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The map's own in-match panels, driven from the port's match HUD (mp_chat_hud.c): the pause
 * menu's GUI frame for the Players panel, the network-error box's frame for notices and the
 * composer, the menu sounds, and the rows the game's kill and departure lines use. */
#ifndef OPENRAC_RAC3_MP_HUD_PANEL_H
#define OPENRAC_RAC3_MP_HUD_PANEL_H

#include <stdint.h>

#include "mp_ping.h"

enum {
    MP_PANEL_ROWS = 3
};

/* Borrow a local player's current GUI page for the HUD pass, or zero if unavailable. */
uint32_t mp_panel_page(int local);

/* The text colours func_L39_005E4150 gives the pause menu's entries. */
#define MP_PANEL_NORMAL 0x8066CCFFu
#define MP_PANEL_SELECTED 0x66D6EEFAu
#define MP_PANEL_DISABLED 0x80808080u

/* The Players panel as GUI elements in local player `local`'s context: the pause menu's frame,
 * the title and the three rows, `cursor`'s under the pause menu's highlight. Called each frame
 * the panel is up. Returns 0 when the map's GUI cannot be reached; the caller draws its own. */
int mp_panel_players(
    int local,
    const char* title,
    uint32_t title_colour,
    const char* const rows[MP_PANEL_ROWS],
    const uint32_t colours[MP_PANEL_ROWS],
    int cursor
);
/* Takes the panel down. Safe when it is not up. */
void mp_panel_players_hide(int local);
/* The panel's rows and title, in fractions of the view (the pause menu's places). */
float mp_panel_row_y(int row);
float mp_panel_title_y(void);
#define MP_PANEL_X 0.502f
#define MP_PANEL_W 0.45f
/* The highlight on `row`: its centre and height, in fractions of the view, for a console with
 * `views` players (func_L39_005E3F08's two sets). */
float mp_panel_highlight_y(int row, int views);
float mp_panel_highlight_h(int views);

/* The match HUD (the map's GUI slots: ammo, map, timer, scores) for player `local`: shown 0 takes
 * it off the screen while a full-screen page (the composer) is up, so nothing of it covers a key,
 * as nothing covers the online menus' own keyboard pages; called each frame it is wanted off,
 * and once with 1 to put it back as it was. */
void mp_panel_hud(int local, int shown);

/* The map decides when to show scores, including the respawn countdown. */
int mp_panel_scores(int local);

/* Once per frame of the match (mp_chat_tick): a panel the HUD stopped refreshing (the pause
 * menu, a cut-scene, the end of the match) comes down. */
void mp_panel_tick(void);

/* The network-error box's chamfered body and gold frame (func_L39_00634F80), in the game's
 * screen units. */
void mp_panel_box(const MpHud* hud, int top, int bottom, int left, int right);

/* A menu sound: 3 a cursor move, 4 a choice (func_L39_005F3548's ids in the pause menu). */
void mp_panel_sound(int id);

/* The map's kill lines (func_L39_0066FC08) and departure lines (func_L39_006702A0) up now. */
void mp_panel_feed(int* kills, int* departures);

/* Sets how many kill lines the departure lines stand above. Returns the number it replaced. */
int mp_panel_feed_raise(int lines);

/* Nonzero while the game's lost-connection box (text 0x1280) is up. */
int mp_panel_lost_connection(void);

/* The kill lines' places that keep the departure lines above that box (y 329 to 410): 15 units
 * each, up from y 390. */
#define MP_PANEL_LOST_LINES 6

#endif /* OPENRAC_RAC3_MP_HUD_PANEL_H */
