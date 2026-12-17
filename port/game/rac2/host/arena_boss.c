/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: Maktar's arena lets go of its boss when a challenge is lost.
 *
 * The arena controller (UpdateArenaController) keeps the boss of a round in its data (+0xD0) and
 * in the active camera block (+0x284). The challenge HUD draws that boss's health bar, and the
 * arena camera turns to it. A won round lets go of both. Of the lost challenges only the
 * Gauntlet's loss lets go of them (seen in game code: UpdateArenaController, challenge 12).
 * Every other loss keeps them, so after a lost boss round in which Ratchet lived (Wrench
 * Expert), the next attempt's first round shows the old boss's bar and the camera turns to it
 * until that round is won. A loss in which Ratchet dies reloads the level, which lets go of
 * both.
 *
 * With fix_arena_boss_release on, the controller lets go of its boss as the Gauntlet's loss does
 * whenever an attempt is lost (it goes into state 10). Off keeps the console's behaviour.
 */
#include <stdint.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "rac2.h"

/* The active camera block (g_active_camera, g_hero_effect_state in the arena's code). */
#define ACTIVE_CAMERA OPENRAC_DATA(RAC2_ADDR(0x001B5200u))
/* The boss the camera turns to, in the camera block. */
#define CAMERA_BOSS 0x284u

/* A moby's state byte and its data pointer. */
#define MOBY_STATE 0x20u
#define MOBY_DATA 0x68u
/* The controller's boss, in its data. */
#define ARENA_BOSS 0xD0u
/* The controller's state after a lost attempt. */
#define ARENA_LOST 10u

/* The fix's setting, looked up on first use. */
static const unsigned char* release_fix;

/* UpdateArenaController: one tick of Maktar's arena controller `actor` (level 2). */
void func_L02_003F9C10(gaddr actor) {
    const uint8_t before = GREF(uint8_t, actor + MOBY_STATE);

    func_L02_003F9C10__game(actor);

    /* The setting is looked up once and read each tick. */
    if (!release_fix) {
        release_fix = openrac_game_fix("fix_arena_boss_release");
    }

    /* Only the tick an attempt is lost lets go of the boss. */
    if (!*release_fix || before == ARENA_LOST || GREF(uint8_t, actor + MOBY_STATE) != ARENA_LOST) {
        return;
    }

    const gaddr data = GREF(gaddr, actor + MOBY_DATA);

    /* A controller without data has no boss to let go of. */
    if (data == 0) {
        return;
    }

    /* As the Gauntlet's loss: the camera's boss when it is the controller's, then the controller's. */
    const gaddr boss = GREF(gaddr, data + ARENA_BOSS);

    if (GREF(gaddr, ACTIVE_CAMERA + CAMERA_BOSS) == boss) {
        GREF(gaddr, ACTIVE_CAMERA + CAMERA_BOSS) = 0;
    }

    GREF(gaddr, data + ARENA_BOSS) = 0;
}
