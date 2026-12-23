/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Read-only multiplayer observations. All calls run on the game thread. */
#ifndef OPENRAC_RAC3_MP_FAIRPLAY_H
#define OPENRAC_RAC3_MP_FAIRPLAY_H

#include <stdint.h>

#define EXT_FAIRPLAY 0x400
#define FAIR_GENERATION 4
#define FAIR_CLAIM 5
#define FAIR_ACTIVITY 6

/* Retire every observation on a change of server generation. */
void mp_fairplay_start(uint32_t generation);
/* Append one target's most recent minute to a manual report. */
void mp_fairplay_evidence(int32_t session);
/* Save and test the remote placement bit across the game's net update. */
int mp_fairplay_placement(uint32_t player);
void mp_fairplay_remote(int map, uint32_t player, int pending);
/* Observe successful remote triggers and damage actually applied to a local victim. */
void mp_fairplay_fire(uint32_t player, int weapon, uint32_t stamp);
void mp_fairplay_hit(uint32_t player, float before);
/* Summarize the local player's post-simulation input as one activity bit. */
void mp_fairplay_local(uint32_t player);

#endif
