/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The PAL disc's Mega Turret, which never fires (T-143), fixed when the player keeps the game fix
 * fix_pal_megaturret on (differences.json: pal-megaturret).
 *
 * A thrown turret unfolds (its state 2) until its animation reaches 6.5, then targets (state 3)
 * and fires. PAL's own copy of its update (func_00307CE8, src/pal/game/weapons/megaturret_update.c) steps
 * the animation 1.2 frames a tick for the 50 Hz picture, so the unfold goes 9.6, 10.8 and back
 * to 0 and never meets that frame: on the PS2 too the turret bobs on its stalk and never fires.
 * PCSX2 patches the 6.5 to 1.0 for this disc (its GameIndex.yaml, SCES-51607); with the fix on,
 * the port does the same: after the game's update, a turret still unfolding past 1.0 targets.
 * USA v1.01 and v2.00 step 1.0 a tick and reach the frame: their RAC2_K(MEGATURRET_PAL) is 0.
 */
#include <stdint.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "rac2.h"

#if RAC2_K(MEGATURRET_PAL, 0, func_00307CE8)

/* A moby's state byte and the turret's two states it moves between (seen in game code:
 * func_00307CE8). */
#define MOBY_STATE 0x20u
#define UNFOLDING 2
#define TARGETING 3

/* Runs the Mega Turret's update on PAL: the game's, then the move to targeting once the turret
 * unfolds past 1.0. */
void func_00307CE8(gaddr self) {
    static const unsigned char* fix; /* The fix's switch, looked up on the first call. */

    func_00307CE8__game(self);

    /* The fix's switch is looked up once; the byte it points at follows the setting. */
    if (!fix) {
        fix = openrac_game_fix("fix_pal_megaturret");
    }

    /* As the game's own state 2 does at 6.5: the targeting animation, then the state. */
    if (*fix && GREF(uint8_t, self + MOBY_STATE) == UNFOLDING && func_0029FEF0(self) >= 1.0f) {
        func_002A7FF8(self, 2, 0, 0, 0);
        GREF(uint8_t, self + MOBY_STATE) = TARGETING;
    }
}

#endif
