/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The ship's glass (classes 0x212 to 0x215) is not in the ship's model: a draw callback writes it
 * as world quads at the tick's place. A frame between ticks draws the hull part way from the last
 * tick, so the quads need ids to move with it; without them the glass flew ahead of the ship. */
#include "rac1.h"

/* The id of the next effect quad, counting up; 0 for none (rac1/host/effect_quad.c owns it). */
extern uint32_t rac1_effect_quad_id;

/* The moby whose quads these are; 0 for none (rac1/host/effect_quad.c owns it). */
extern uint32_t rac1_effect_quad_owner;

/* The game's draw callback for the ship's glass, with the quad ids set from its moby `a0`. */
void func_00233AB8(gaddr a0) {
    rac1_effect_quad_id = a0 + 1; /* a moby is 0x100-aligned: its quads count up from here */
    rac1_effect_quad_owner = a0;
    func_00233AB8__game(a0);
    rac1_effect_quad_id = 0;
    rac1_effect_quad_owner = 0;
}
