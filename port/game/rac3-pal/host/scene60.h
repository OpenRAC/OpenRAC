/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* Up Your Arsenal (PAL): the in-game scenes' 50 Hz blocks played at 60 Hz (scene60.c). */
#ifndef RAC3_SCENE60_H
#define RAC3_SCENE60_H

#include "openrac/guest.h"

/* Which of the game's three copies of a routine runs: the boot program's, the front end's, a level's. */
typedef enum {
    RAC3_SCENE60_BOOT,
    RAC3_SCENE60_FRONTBIN,
    RAC3_SCENE60_LEVEL
} Rac3Scene60Copy;

/* Gives a moby of the playing scene its pose for this tick, before its matrices are made. */
void rac3_scene60_pose(gaddr moby, Rac3Scene60Copy copy);

#endif
