/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The pieces a broken moby throws (crate_debris_spawn, func_L01_00451FE0).
 *
 * The game keeps the pieces it spawned in an array on its stack, one place for each bit of the
 * caller's mask, and leaves the places of the bits that are not set as they were. It hands the array
 * to the class that sets pieces on fire (burning_mobys_spawn), which stops when the first place is 0
 * and otherwise reads that moby's position. One caller asks for the fire without the first piece:
 * the flying carrier of level 1 (small_carrier_break_apart, mask 0x1FE0).
 *
 * On the console the first place is 0 then: ball_damage_pushed, which each frame of the carrier's
 * knockback calls, saved its caller's $f22 there, and nothing from the program's start (which zeroes
 * it) down to that call sets $f22. The port's calls leave other values, a coordinate for one, and the
 * game crashed reading it as a moby. The function's stack starts at 0 here, so the fire is left out as
 * on the console. A call whose mask has the first pieces sets every place that is read.
 */
#include <string.h>

#include "game_protos.h"
#include "openrac/guest.h"

/* The console's stack frame of the function (its first instruction). The C's frame has the same
 * locals without the saved registers, so it is smaller and ends at the same address: clearing the
 * console's size covers it. */
#define SPAWN_FRAME 0x190u

/* Throws the pieces, with the places of those it leaves out at 0. */
void func_L01_00451FE0(
    gaddr moby,
    int pieces,
    gaddr velocity,
    float speed_min,
    float speed_max,
    float rise_min,
    float rise_max,
    int type,
    float gravity,
    float spin,
    int life,
    int flags,
    int burn,
    int burn_chance,
    float burn_radius,
    float arc_scale,
    int arc,
    int arc_kind
) {
    memset(G(openrac_guest_sp - SPAWN_FRAME), 0, SPAWN_FRAME);
    func_L01_00451FE0__game(
        moby,
        pieces,
        velocity,
        speed_min,
        speed_max,
        rise_min,
        rise_max,
        type,
        gravity,
        spin,
        life,
        flags,
        burn,
        burn_chance,
        burn_radius,
        arc_scale,
        arc,
        arc_kind
    );
}
