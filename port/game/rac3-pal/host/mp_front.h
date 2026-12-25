/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's binding of the online front end (openrac/mp_front.h): the port draws every
 * online screen itself, and level 39's lobby runs unseen under it. mp_front.c draws and reads the
 * input, mp_front_pictures.c reads the disc's pictures, mp_front_state.c fills what is shown,
 * mp_loading.c puts it on a match's LOADING screen, mp_front_drive.c carries out what the player chooses, mp_front_demo.c makes up a server for
 * trying the screens without one. */
#ifndef OPENRAC_RAC3_MP_FRONT_H
#define OPENRAC_RAC3_MP_FRONT_H

#include "mpui/front/contract.h"
#include "openrac/guest.h"
#include "openrac/mp_front.h"
#include "openrac/ui_item.h"

/* The lobby's pictures, by the numbers a state names them with. A map's number, 0 to 9, adds to
 * the first of its kind. */
enum {
    RAC3_FRONT_COMMAND_ART = 1,
    RAC3_FRONT_MAP_PHOTO = 8,
    RAC3_FRONT_MAP_PLAN = 18,
    RAC3_FRONT_CUSTOM_PHOTO = 0xF0, /* the room's own map (mp_custom_map.h), not the disc's */
    RAC3_FRONT_CUSTOM_PLAN,
    RAC3_FRONT_TEXTURE = 0x100, /* a texture of the lobby's level */
};

/* Returns 1 while the front end is drawn in place of the lobby's screens. */
int rac3_front_shown(void);

/* Draws a frame of the front end, from the lobby's 2D pass. Returns 1 when it drew: the game's own
 * elements are not drawn then. */
int rac3_front_draw(void);

/* Returns 1 when the front end draws the LOADING screen of the match that starts: it showed the room
 * the match starts from. */
int rac3_front_loads(void);

/* Draws a frame of LOADING. The match it leads to finds the front end closed. */
void rac3_front_draw_loading(void);

/* Fills what LOADING says of the match from the game's own record of it. */
void rac3_front_fill_loading(openrac_front_state* state);

/* Lets what is drawn next past the sides of the game's 4:3 picture, or keeps it inside again. What
 * the port records belongs at the display list's write pointer from here on. */
void rac3_front_spread(int on);

/* Gives the front end the menu event the pad `pad` made (0 none); only the first player's counts.
 * Returns 1 when the front end has the input, so the lobby must see none. */
int rac3_front_event(gaddr pad, int event);

/* Fills `out` with the lobby's picture `id`, read from the disc when it is first shown. Returns 0
 * when there is none. */
int rac3_front_picture(int id, openrac_game_ui_image* out);

/* Fills `out` with the menus' own shape `id` in the pose `pose`. Returns 0 while the lobby has not
 * loaded its shapes. */
int rac3_front_shape(int id, float pose, openrac_front_shape* out);

/* Reads the shapes of a screen's frame from the copy kept of them (1), for LOADING, or from the
 * lobby again (0). */
void rac3_front_shapes_kept(int used);

/* Forgets the copy. */
void rac3_front_shapes_reset(void);

/* The address of the menus' shapes, 0 while the lobby has not made its frame
 * (mp_ui_backdrop.c). */
gaddr rac3_mp_ui_shapes(void);

/* Keeps the 8-bit image `from`, 128 pixels square at most, and sets `out` to the copy. Returns 0
 * when there is no room. */
int rac3_front_keep_image(const openrac_game_ui_image* from, openrac_game_ui_image* out);

/* Forgets the pictures read, when the game has loaded another program. */
void rac3_front_pictures_reset(void);

/* Prepares `state` for a frame of made-up players and games, and answers the commands taken since.
 * Returns 0 when OPENRAC_RAC3_FRONT_DEMO is not set. */
int rac3_front_demo(openrac_front_state* state);

/* Carries out a command in the made-up server. */
void rac3_front_demo_command(const openrac_front_command* command);

#endif
