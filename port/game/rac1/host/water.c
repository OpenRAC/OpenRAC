/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Ratchet & Clank: explosions told to the enhanced water (openrac_game_water_explosion), so the
 * surface they go off near is stirred. The game's own explosion runs as it is.
 */
#include <math.h>

#include "rac1.h"

/* SpawnExplosion's level copy: the explosion also stirs the enhanced water, then the game's
 * runs. */
void func_L00_0025F4A8(
    gaddr owner,
    gaddr unused,
    gaddr position,
    float a,
    float b,
    int burst,
    int sparks,
    int shards,
    float c,
    float d,
    float e,
    float scale,
    int sound,
    float flash,
    int shake,
    int spray,
    int reduction,
    unsigned char flag
) {
    /* The explosion's place: the one given, or its owner's, or none. */
    const gaddr centre = position ? position : owner ? owner + 0x10u : 0;

    /* A place and a sane scale make a splash in the water. */
    if (centre && isfinite(scale)) {
        float point[3];

        /* x, y and z of the place. */
        for (unsigned axis = 0; axis < 3; ++axis) {
            point[axis] = GREF(float, centre + axis * 4u);
        }

        const float radius = fminf(4.f, fmaxf(.5f, a > 0 ? a : fabsf(scale) * 1.5f));
        const float strength = fminf(2.f, fmaxf(.1f, fabsf(scale) * .8f));

        openrac_game_water_explosion(point, radius, strength);
    }

    func_L00_0025F4A8__game(
        owner,
        unused,
        position,
        a,
        b,
        burst,
        sparks,
        shards,
        c,
        d,
        e,
        scale,
        sound,
        flash,
        shake,
        spray,
        reduction,
        flag
    );
}
