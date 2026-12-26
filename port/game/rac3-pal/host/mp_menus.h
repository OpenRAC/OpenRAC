/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The multiplayer menus of Up Your Arsenal in the game's memory: what the port's part in its own
 * screens (mp_ui.c and mp_ui_*.c) and the online front end (mp_front_*.c) read and write. PAL's
 * addresses were seen in game code (level 39, L39_* in rac3-decomp). rac3_mp_pairs.py pairs only
 * the executable's code, so NTSC-U's come from the same instructions of level 39's functions on
 * both discs. */
#ifndef OPENRAC_RAC3_MP_MENUS_H
#define OPENRAC_RAC3_MP_MENUS_H

#include <rac3_version.h>

#include "openrac/guest.h"

/* The program of the menus, by its level number (seen in game code: the overlay loader). */
#define MENU_PROGRAM 39

/* The screen manager (0 before the lobby is up), the pad record the menus read, tNW_GameSettings
 * (0 outside a room; the options of the next game follow it) and the Medius lobby's context. */
#ifdef RAC3_PAL
#define SCREEN_MANAGER 0x00247914u
#define ACTIVE_PAD 0x00241164u
#define GAME_SETTINGS 0x00241640u
#define LOBBY_CONTEXT 0x0024D760u
#define LOCAL_PLAYERS 0x00241120u /* points at how many play on this console */
#else
#define SCREEN_MANAGER 0x00247A74u
#define ACTIVE_PAD 0x002412E4u
#define GAME_SETTINGS 0x002417C0u
#define LOBBY_CONTEXT 0x0024D860u
#define LOCAL_PLAYERS 0x002412A0u
#endif

/* The lobby context: the first error since it was last read, and the parts the menus call with. */
#define CONTEXT_ERROR 0x10u
#define CONTEXT_FIRST_ERROR 0x14u
#define CONTEXT_GAME 0x3Cu

/* The manager's fields: the stack of screen objects and their ids, the current screen's index, the
 * top popup's (-1 none; popups sit above the current screen) and the screen to open next. */
#define MGR_SCREENS 0x110u
#define MGR_IDS 0x1C0u
#define MGR_CURRENT 0x270u
#define MGR_POPUP 0x274u
#define MGR_REQUESTS 0x284u
#define MGR_NO_REQUEST 0x2D
#define MGR_BACK 0x2C

/* The screens' ids (docs/port/MULTIPLAYER_LOBBY.md lists them all). */
#define SCREEN_CREATE 0x0C
#define SCREEN_FIND 0x0F
#define SCREEN_INFO 0x10
#define SCREEN_RESULTS 0x12
#define SCREEN_KEYBOARD 0x13      /* the on-screen keyboard popup (L39_006A9160, L39_006AAA08) */
#define SCREEN_LOCAL_CREATE 0x15  /* Local Play's CREATE GAME */
#define SCREEN_LOCAL_STAGING 0x17 /* and its players' room */
#define SCREEN_HUB 0x19
#define SCREEN_DETAILS 0x1B
#define SCREEN_CITY 0x1F
#define SCREEN_CLAN_LOBBY 0x20
#define SCREEN_STAGING 0x21
#define SCREEN_STATS 0x23
#define SCREEN_CITIES 0x24

/* The game's menu events (L39_00686138). */
enum {
    GAME_UP = 1,
    GAME_DOWN,
    GAME_LEFT,
    GAME_RIGHT,
    GAME_TRIANGLE,
    GAME_CIRCLE,
    GAME_CROSS,
    GAME_SQUARE,
    GAME_SELECT,
    GAME_START,
    GAME_L1,
    GAME_L2,
    GAME_L3,
    GAME_R1
};

/* The buttons of the game's message box (func_L39_006872E8), one bit each: its answer is the bit
 * of the one pressed. The last closes the box when the connection goes. */
enum {
    BOX_YES = 1,
    BOX_NO = 2,
    BOX_OK = 4,
    BOX_CANCEL = 8,
    BOX_RETRY = 16,
    BOX_DISCONNECT = 32,
    BOX_LINK = 64
};

/* mp_ui.c */

/* Returns the id of the menus' current screen, and its object in `object`; -1 before the lobby is
 * up and between two screens. */
int32_t rac3_mp_ui_screen(gaddr* object);

/* Gives the lobby `event` at its next look at the pad, as if a player had pressed it. */
void rac3_mp_ui_press(int event);

/* The host's START, from the front end. Returns 0 when the room refuses it. */
int rac3_mp_ui_start(void);

/* Returns 0 while this console plays online with two players and the second has nothing to play
 * with yet, 1 otherwise. */
int rac3_mp_ui_pads_ready(void);

/* mp_maps.c: says how many players share the screen this frame. */
void rac3_local_players_want(int count);

/* mp_maps.c: tells the window how many share it. Called before the first pad is read. */
void rac3_local_players_say(void);

/* Returns whether a message waits to be shown (mp_ui_notices.c). */
int rac3_mp_ui_message_waits(void);

/* Returns the text number of a skin's name, 0 past the last, and whether the local player `local`
 * may wear it. */
int rac3_mp_ui_skin_text(int skin);
int rac3_mp_ui_skin_allowed(int skin, int local);

/* Returns how many teams a player may choose from, 0 outside a team mode. */
int rac3_mp_ui_teams(void);
/* The game's settings object (mode at +0x180: 0 Siege, 1 CTF, 2 Deathmatch), 0 for none. */
gaddr rac3_mp_ui_settings(void);

/* mp_front_drive.c */

/* Once a manager update: carries out what the players chose in the front end. */
void rac3_front_update(gaddr mgr);

/* Returns 1 while the front end shows a message or carries something out, so nothing else may. */
int rac3_front_busy(void);

/* Asks for the password of a server that is locked. */
void rac3_front_unlock(gaddr mgr);

#endif
