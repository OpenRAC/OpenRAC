/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's rooms past 8 players (mp_wide.c): the room's count and the settings object's
 * second half, for mp_net.c; the slots past 8 of the settings and results, for whoever shows them. */
#ifndef OPENRAC_RAC3_MP_WIDE_H
#define OPENRAC_RAC3_MP_WIDE_H

#include <stdint.h>

#include "openrac/guest.h"

#define RAC3_WIDE_LIVE_SCORES 1

/* Discs without the complete set of table redirects retain eight slots. */
int rac3_mp_wide_available(void);
/* Four-bit creators limit PAL to sixteen. NTSC-U has eight. */
int rac3_mp_wide_limit(void);
/* Each overlay load invalidates the relocated tables, even a same-map reload. */
void rac3_mp_wide_program_reset(int overlay);
/* Live hero in the active overlay, or zero for an empty slot. */
gaddr rac3_mp_wide_player(int slot);
/* The room's active table width, at least eight. */
void rac3_mp_wide_set_slots(int slots);
/* Returns the room's count of players the tables hold. */
int rac3_mp_wide_slots(void);
/* A new session: the port's entries 8-23 cleared. */
void rac3_mp_wide_reset(void);
/* A match whose room is lost plays on offline (func_L39_005FBF18): keep the settings' slots 8
 * and up beside the game's copy before the teardown, then end the session keeping the local
 * players' tables and the room's width until another program than level 39 loads. */
void rac3_mp_wide_keep_settings(void);
void rac3_mp_wide_play_offline(void);
/* Nonzero while a match played on offline holds the room's width. */
int rac3_mp_wide_offline(void);
/* OBJECT_GAME_SETTINGS_WIDE: its size, a new one's empty slots, and where this console keeps it. */
uint32_t rac3_mp_wide_object_size(void);
/* Fills a new OBJECT_GAME_SETTINGS_WIDE's data with empty slots. */
void rac3_mp_wide_object_clear(gaddr data);
/* Sets where this console keeps OBJECT_GAME_SETTINGS_WIDE's data. */
void rac3_mp_wide_object(gaddr data);
/* Slot `slot`'s entry of the settings object's array at `offset` (+0x000 names, +0x0E0 clients,
 * ...), and of the results block's array at `offset` (+0x000 names, +0x120 teams, +0x140 kills and
 * deaths, +0x1B8 suicides, ...), wherever the port keeps it (0: no settings object). */
gaddr rac3_mp_wide_settings(uint32_t offset, int slot);
/* Returns slot `slot`'s entry of the results block's array at `offset`. */
gaddr rac3_mp_wide_results(uint32_t offset, int slot);
/* The game-mode struct of the program loaded now: its clock, scores and nodes (0: none). */
gaddr rac3_mp_wide_mode(void);
/* The game-mode struct's array at `offset`, slots first..first+count-1, copied into `bytes` (out)
 * or from it; the bytes copied (0: no such array in this program). */
int rac3_mp_wide_mode_copy(uint32_t offset, int first, int count, uint8_t* bytes, int out);

/* Settings slot `slot`'s hero struct and NetPlayer, whether in the game's own table or the port's
 * (0: none): for the test-only probe (mp_probe.c), which reads and never writes through them. */
gaddr rac3_mp_wide_hero(int slot);
gaddr rac3_mp_wide_net_player(int slot);

/* The end of a match, in a room of more than 8: the results for slots 8 and up (the wrap of each
 * map's end routine runs it after the game's, `profile_reset` the game's own profile reset), and
 * the bytes of slots 8 and up of the channel 5 end message's arrays (packed by the host, unpacked by
 * the others before the message itself; returns the bytes, 0 when the room has 8). */
void rac3_mp_wide_end_results(int reason, int (*profile_reset)(int));
/* Packs slots 8 and up of the end message's arrays into `out`; returns the bytes, 0 for none. */
int rac3_mp_wide_end_pack(uint8_t* out, int capacity);
/* Unpacks what rac3_mp_wide_end_pack packed, before the game reads the end message itself. */
void rac3_mp_wide_end_unpack(const uint8_t* in, int length);

#endif /* OPENRAC_RAC3_MP_WIDE_H */
