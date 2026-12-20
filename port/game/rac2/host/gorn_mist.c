/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: Gorn's mist (backdrop_draw_fade_layers, func_L15_00438518). The game writes it
 * each tick as four grey world quads 0.5 units in front of the camera, so on the console they
 * cover the whole picture. A frame between ticks moves the camera part way to the next tick, and
 * quads without ids stayed at the last tick's place: the mist showed as a smaller rectangle with
 * hard edges, smaller the faster the ship flew. Ids move them with the camera, as the
 * cockpit glass's (ship_glass.c).
 *
 * The quads are 0.35 units to each side of the middle (seen in game code: backdrop_draw_fade_layers),
 * as wide as a 4:3 picture at that distance. A wider picture, or a wider Field of View, showed the
 * mist's sides as two seams. With fix_wide_gorn_mist on they are drawn wider and taller by as much
 * as the picture opens past the game's view, their texture spread with them, so the mist reaches
 * the picture's sides at the console's grain. Off draws the console's 4:3 quads.
 */
#include "draw_owner.h"
#include "game_protos.h"
#include "openrac/game_host.h"

/* Draws Gorn's mist for the moby at `a0` as the game does, with its four quads given ids. */
void func_L15_00438518(gaddr a0) {
    static const unsigned char* wide_fix;

    /* The setting is looked up once and read each tick. */
    if (!wide_fix) {
        wide_fix = openrac_game_fix("fix_wide_gorn_mist");
    }

    const uint32_t outer = rac2_effect_quad_id;
    const float opened = *wide_fix ? openrac_game_view_opened() : 1.0f;

    rac2_effect_quad_id = a0 + 1; /* a moby is 0x100-aligned: its four quads count up from here */
    rac2_effect_quad_wider = *wide_fix ? openrac_game_picture_wider() * opened : 1.0f;
    rac2_effect_quad_taller = opened;
    func_L15_00438518__game(a0);
    rac2_effect_quad_id = outer;
    rac2_effect_quad_wider = 1.0f;
    rac2_effect_quad_taller = 1.0f;
}
