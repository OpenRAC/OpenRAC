/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's record, rankings and online options. Call on the game thread. */
#ifndef OPENRAC_RAC3_MP_FRONT_PARTS_H
#define OPENRAC_RAC3_MP_FRONT_PARTS_H

#include <stdint.h>

#include "mpui/front/contract.h"

#ifdef __cplusplus
extern "C" {
#endif

/* DO_RANKS.id selects a ladder. Add a screen 35 stat number to either STAT base for
 * the other sorts. The verified index has its own nine columns and no clan or mode pages. */
enum rac3_front_ladder {
    RAC3_RANK_OVERALL,
    RAC3_RANK_SIEGE,
    RAC3_RANK_CTF,
    RAC3_RANK_DEATHMATCH,
    RAC3_RANK_CLANS,
    RAC3_RANK_PLAYER_STAT = 100,
    RAC3_RANK_CLAN_STAT = 200
};

/* Returns the game's code of each Latin-1 character, 0 for one its fonts do not have. A code past
 * 255 is a two-byte letter. Only while the lobby is loaded. */
const uint16_t* rac3_front_letters(void);

/* Publish this account's cached facts, overall standing and selected ladder. */
void rac3_front_fill_records(openrac_front_state* state);

/* Open or refresh STATS, or fetch DO_RANKS.value, the next one-based row of a ladder. */
void rac3_front_records_command(const openrac_front_command* command);

/* Publish the online settings shared with the in-game Multiplayer tab. */
void rac3_front_fill_settings(openrac_front_state* state);

/* Apply a setting. Return 1 for its commands, including a disabled row's. */
int rac3_front_settings_command(const openrac_front_command* command);

#ifdef __cplusplus
}
#endif

#endif
