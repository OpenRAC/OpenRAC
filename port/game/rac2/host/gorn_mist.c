/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: Gorn's mist (backdrop_draw_fade_layers, func_L15_00438518). The game writes it
 * each tick as four grey world quads 0.5 units in front of the camera, so on the console they
 * cover the whole picture. A frame between ticks moves the camera part way to the next tick, and
 * quads without ids stayed at the last tick's place: the mist showed as a smaller rectangle with
 * hard edges, smaller the faster the ship flew. Ids move them with the camera, as the
 * cockpit glass's (ship_glass.c).
 */
#include "draw_owner.h"
#include "game_protos.h"

/* Draws Gorn's mist for the moby at `a0` as the game does, with its four quads given ids. */
void func_L15_00438518(gaddr a0) {
    const uint32_t outer = rac2_effect_quad_id;

    rac2_effect_quad_id = a0 + 1; /* a moby is 0x100-aligned: its four quads count up from here */
    func_L15_00438518__game(a0);
    rac2_effect_quad_id = outer;
}
