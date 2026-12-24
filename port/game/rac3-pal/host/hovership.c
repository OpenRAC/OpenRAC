/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The Hovership's steering (levels 18, 20, 26 and 29).
 *
 * The game's step (func_L18_00352350) puts the stick's push in a vector on its stack, turns it with
 * the ship and adds it to the ship's speed. The turn also adds the vector's w times the matrix's
 * fourth row, and the step sets neither: the push takes in what earlier calls left on the stack.
 * The port's calls leave other values there than the console's, and the ship was thrown back at
 * full speed. The step's stack starts at 0 here, so only the stick pushes the ship.
 */
#include <string.h>

#include "game_protos.h"
#include "openrac/guest.h"

/* The console's stack frame of the step (its first instruction). The C's frame has the same locals
 * without the saved registers, so it is smaller and ends at the same address: clearing the
 * console's size covers the step whether it runs from C or from the disc's code. */
#define STEP_FRAME 0x150u

/* The steering step, with the numbers it reads but never sets at 0. */
int func_L18_00352350(gaddr ship) {
    memset(G(openrac_guest_sp - STEP_FRAME), 0, STEP_FRAME);
    return func_L18_00352350__game(ship);
}
