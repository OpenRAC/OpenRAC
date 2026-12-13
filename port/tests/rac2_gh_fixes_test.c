/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/*
 * Tests the Greatest Hits fixes of gh_fixes.h: the per-planet gold bolt counts and the sign of
 * the mining ship's reverse thrust. The totals are the table's (seen in game code:
 * func_US2_002B1D18).
 */
#include <stdio.h>
#include <stdlib.h>

#include "../game/rac2/host/gh_fixes.h"

/* Prints the line of a failed check and ends the test with 1. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* Checks the bolt counts, then the thrust scale's pairs. */
int main(void) {
    /* Four bolt flags for each of the 28 planets, none found yet. */
    uint8_t flags[28][4] = {{0}};
    unsigned total = 0;

    /* The 21 planets of the table add up to 40 bolts, and none is found yet. */
    for (unsigned i = 0; i <= 20; ++i) {
        total += rac2_planet_bolt_total(i);
        CHECK(rac2_planet_bolt_count(flags, i) == 0);
    }

    CHECK(total == 40);

    /* Planet 26's bolts count for planet 2; a flag is found when it is not 0. */
    flags[2][0] = 1;
    flags[26][1] = 128;
    flags[1][0] = 1;
    CHECK(rac2_planet_bolt_count(flags, 2) == 2);
    CHECK(rac2_planet_bolt_total(2) == 2);
    CHECK(rac2_planet_bolt_count(flags, 1) == 1);
    CHECK(rac2_planet_bolt_count(flags, 26) == 1);
    CHECK(rac2_planet_bolt_count(flags, UINT32_MAX) == 0);
    CHECK(rac2_planet_bolt_total(21) == 0);
    CHECK(rac2_planet_bolt_total(UINT32_MAX) == 0);

    /* The forward basis the mining update scales sits at 0x10C0. */
    rac2_mining_thrust phase = {0x10C0, 0, 0};

    /* Backward stays backward after both scales; forward stays forward. */
    for (int direction = -1; direction <= 1; direction += 2) {
        const float acceleration = direction * 0.5f;
        const float first = rac2_mining_thrust_scale(&phase, 0x7000, 0x10C0, acceleration);
        const float second = rac2_mining_thrust_scale(&phase, 0x7000, 0x7000, acceleration);

        CHECK(first * second == direction * 0.25f);
        CHECK(phase.pending == 0);
    }

    /* No phase, an unpaired scale, a pair of other addresses and another scale keep the sign. */
    CHECK(rac2_mining_thrust_scale(0, 0x7000, 0x7000, -0.5f) == -0.5f);
    CHECK(rac2_mining_thrust_scale(&phase, 0x7000, 0x7000, -0.5f) == -0.5f);
    rac2_mining_thrust_scale(&phase, 0x7000, 0x10C0, -0.5f);
    CHECK(rac2_mining_thrust_scale(&phase, 0x7100, 0x10D0, -0.5f) == -0.5f);
    CHECK(rac2_mining_thrust_scale(&phase, 0x7000, 0x7000, -0.5f) == -0.5f);
    rac2_mining_thrust_scale(&phase, 0x7000, 0x10C0, -0.5f);
    CHECK(rac2_mining_thrust_scale(&phase, 0x7000, 0x7000, -0.25f) == -0.25f);
    CHECK(phase.pending == 0);
    puts("RAC2 per-planet counts and mining reverse controls passed");

    return 0;
}
