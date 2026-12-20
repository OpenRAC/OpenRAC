/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Ratchet & Clank: the ship's shadow on its landing and take-off, a flat quad that draw_light_flare
 * (func_0022F258; US FUN_0022df40) puts on the ground under the ship. In game mode 6 it finds the
 * ground with probe_ground_height, a line query straight down from the ship.
 *
 * On Pokitaru that ray runs along an edge of the parked ship's hull. With the port's model of the
 * console's adder (collision.c) the triangle test passes on one tick of the descent and the shadow
 * jumps 3.4 units up; in PCSX2 it never passes. The probe only places the quad, so it rounds as
 * PCSX2 does.
 */
#include "rac1.h"

/* draw_light_flare: the game's C, with its ground probe rounding as PCSX2 does. */
void func_0022F258(gaddr object) {
    rac1_coll_pcsx2_rounding = 1;
    func_0022F258__game(object);
    rac1_coll_pcsx2_rounding = 0;
}
