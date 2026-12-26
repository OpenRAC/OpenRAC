/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Local play in the front end: the disc's Local Create Game, its players' room and its results run
 * unseen under the same screens as online play. mp_front_state.c shows it, mp_front_drive.c passes
 * its commands here. Everything runs on the game's thread. */
#ifndef OPENRAC_RAC3_MP_FRONT_LOCAL_H
#define OPENRAC_RAC3_MP_FRONT_LOCAL_H

#include "mpui/front/contract.h"
#include "openrac/guest.h"

/* Returns where local play is (OPENRAC_FRONT_STAGE_*), by the disc's own screen; STAGE_NONE outside
 * it. Between two screens it stays. Call it once a frame, before the state is filled. */
int rac3_front_local_stage(void);

/* Returns 1 while that is not STAGE_NONE. */
int rac3_front_local(void);

/* Fills the game, and in the room who plays, with their teams, skins and profiles. */
void rac3_front_fill_local(openrac_front_state* state);

/* Carries out `command`. Returns 0 for one that is not local play's. */
int rac3_front_local_command(const openrac_front_command* command);

/* Returns 1 while the keyboard is the second player's, who has joined: its keys are no menu presses
 * then. */
int rac3_front_local_keys_taken(void);

/* Before and after the disc's room reads the pads (func_L39_006AE3D8): the first player's belongs to
 * the front end while that is up. `screen` is the room's object. */
void rac3_front_local_pads_take(gaddr screen);
void rac3_front_local_pads_give(void);

#endif
