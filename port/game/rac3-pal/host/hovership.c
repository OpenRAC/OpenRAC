/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The Hovership's steering (levels 18, 20, 26 and 29).
 *
 * The game's step (func_L18_00352350) puts the stick's push in a vector on its stack, turns it with
 * the ship and adds it to the ship's speed. The turn also adds the vector's w times the matrix's
 * fourth row, and the step sets neither: the push takes in what earlier calls left on the stack.
 * The port's calls leave other values there than the console's, and the ship was thrown back at
 * full speed. Both start at 0 here, so only the stick pushes the ship.
 */
#include "game_protos.h"
#include "openrac/guest.h"

/* The step's stack frame (its first instruction), and in it the push's w and the matrix's fourth
 * row. */
#define STEP_FRAME 0x150u
#define PUSH_W 0x6Cu
#define TURN_ROW_4 0xA0u

/* The steering step, with the numbers it reads but never sets at 0. */
void func_L18_00352350(gaddr ship) {
    const gaddr frame = openrac_guest_sp - STEP_FRAME;

    GREF(float, frame + PUSH_W) = 0.0f;

    /* The row's x, y, z and w. */
    for (unsigned i = 0; i < 4; ++i) {
        GREF(float, frame + TURN_ROW_4 + 4u * i) = 0.0f;
    }

    func_L18_00352350__game(ship);
}
