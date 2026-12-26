/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's online rooms past 8 players: 16 identities in the existing wire layout.
 *
 * The game sizes its per-player state for 8 clients: arrays of 8 in its net state block (the
 * client of each slot, each slot's last receive time, ...), the table of remote players (8 x
 * 0xC70), the arrays of 8 in the room's settings object (OBJECT_GAME_SETTINGS: names, teams,
 * clients, states, account ids), and in a match each program's players array, the arrays of its
 * game-mode struct (scores, the mode's columns, per-weapon counts) and the results block the map
 * leaves for level 39's results screen. Keep storage for the original 24-slot companion object.
 *
 * The game's code stays as it is; only where it indexes one of those tables does the port step in.
 * Split tables keep the first 8 entries where the game expects them. Entries 8-23 live
 * in tables of the port's own:
 *
 * - the net block's arrays, the remote players' table, the players array, the game-mode arrays and
 *   the results block's arrays in the port's statics (game memory the game's code reaches like its
 *   own);
 * - the settings object's arrays in a second net object, OBJECT_GAME_SETTINGS_WIDE (mp_net.c),
 *   which the host owns and publishes beside the game's object, with slots 8-23 of each array in
 *   the same order (rac3_mp_wide_object), so every console has the same settings for every slot.
 *
 * mp/wide.json names every instruction of the game that indexes one of those tables (mp/wide.py
 * checks it against WIDE_TABLES below, it does not write it): hostgen writes the function's C with
 * that address through rac3_mp_wide_address, and every bound of a loop or check over the slots
 * through rac3_mp_wide_bound (port/trespasser/translator/csource/wide_c.py). A few callbacks also need a full row or a register fixup. Their
 * SPECIAL sites are documented alongside the relevant helpers below.
 *
 * The players array and the game-mode struct are each program's own (level 39 and every map has
 * its copy): their tables take the base of the program whose code runs.
 *
 * Which index each table is indexed by matters: the net block mixes three of them, and the names
 * below say which. The index spaces and the matched functions that use each table are listed in
 * port/game/rac3-pal/docs/MP_ROOMS.md, sections 2 and 4. */
#include "mp_wide.h"

#include <rac3_version.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mp_log.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"

#define WIDE_GAME 8 /* the game's own count */
#define WIDE_MAX 24 /* storage capacity and settings wire layout */
#define WIDE_IDENTITY_LIMIT 16 /* four bits in both UIDs and weapon targets */
#define WIDE_EXTRA (WIDE_MAX - WIDE_GAME)

/* The effect descriptors' pool has 24 entries in the game, a bound that rac3_mp_wide_bound grows
 * by this many entries for each slot past 8 (assumed: 3 a hero in the game, 4 here for headroom). */
#define EFFECT_POOL_GAME 24
#define EFFECT_POOL_PER_SLOT 4

/* The settings object's data pointer ($gp - 0x6980, set by its on_create callback 0x00199968). */
#define NETWORK RAC3_MADDR(0x001A5CD0u)
#define NET_LOCAL_CLIENT (NETWORK + 8u)
#define NET_CLIENT_COUNT (NETWORK + 0x12Cu)
#define GS_POINTER RAC3_MADDR(0x00241640u)
/* Offsets in the settings object's data (the MpGameSettings of rac3-decomp's mp_net.h): the arrays
 * rac3_mp_wide_settings takes, and the team-play flag (seen in game code: func_L39_00670D90). */
#define SETTINGS_NAME 0x000u
#define SETTINGS_TEAM 0x0D0u
#define SETTINGS_CLIENT 0x0E0u
#define SETTINGS_VALUE_A 0x110u
#define SETTINGS_VALUE_B 0x130u
#define SETTINGS_TEAM_PLAY 0x19Du
/* The end-of-match results the map leaves for level 39 (0x82C bytes in the core, the same address
 * in every program; filled by the map's end routine, L39_00670D90's copy). */
#define RESULTS RAC3_MADDR(0x001FD7E8u)

/* Where a table's entries are: at a fixed address, at an offset of the settings object's data, of
 * the program's game-mode struct, of its players array, or of its array of remote players' structs. */
enum {
    AT,
    IN_GS,
    IN_MODE,
    IN_PLAYERS,
    IN_PROG,
    PROGRAM_ARRAY, /* whole array moved at every formation of its base */
    SPECIAL        /* register value at a specific instruction, no storage */
};

/* Each widened table: `base` (an address, or an offset into what `where` names), `stride` bytes an
 * entry. The order is mp/wide.json's "tables" (wide.py checks).
 *
 * The net block's rows (the MpNetworkState of rac3-decomp's include/structs/mp_net.h, at
 * D_001A5CD0) are named for what they were first thought to hold. Their real fields, and what they
 * are indexed by, are in each row's comment (seen in game code: func_001970F8, func_00198A38 and
 * func_0019A4D0). The names stay, as mp/wide.json spells them. */
/* clang-format off */
#define WIDE_TABLES(X) \
    X(NET_CLIENT_BY_SLOT, AT, RAC3_MADDR(0x001A5E18u), 4) /* net + 0x148 clients[]: DME client at each list position */ \
    X(NET_RECEIVE_TIME, AT, RAC3_MADDR(0x001A635Cu), 4)   /* net + 0x68C lastMessage[], by list position */ \
    X(NET_SLOT_BY_CLIENT, AT, RAC3_MADDR(0x001A637Du), 1) /* net + 0x6AD slotByClient[]: list position of a DME client, by client */ \
    X(NET_STATE_TIME, AT, RAC3_MADDR(0x001A6480u), 4)     /* net + 0x7B0 lastState[], by list position */ \
    X(NET_SLOT_BYTES, AT, RAC3_MADDR(0x001A64A5u), 1)     /* net + 0x7D5 saved[]: 1 once a leaver's name is kept, by settings slot */ \
    X(NET_SLOT_NAMES, AT, RAC3_MADDR(0x001A64ADu), 0x10)  /* net + 0x7DD names[]: the kept name of a leaver, by settings slot */ \
    X(NET_SLOT_REQUESTS, AT, RAC3_MADDR(0x001A6310u), 4)  /* net + 0x640 requestClient[]: the client that released a slot, by settings slot */ \
    X(NET_SLOT_VOICE, AT, RAC3_MADDR(0x001A6330u), 4)     /* net + 0x660 requestState[]: how it was released (not voice), by settings slot */ \
    X(NET_PLAYERS, AT, RAC3_MADDR(0x0022F3D0u), 0xC70)    /* D_0022F3D0, the remote players (NetPlayer), by settings slot */ \
    X(GS_NAME, IN_GS, 0x000u, 16)                         /* OBJECT_GAME_SETTINGS: each slot's name */ \
    X(GS_CLAN, IN_GS, 0x080u, 8)                          /* clan tag */ \
    X(GS_SKIN, IN_GS, 0x0C0u, 2)                          /* skin */ \
    X(GS_TEAM, IN_GS, 0x0D0u, 2)                          /* team */ \
    X(GS_CLIENT, IN_GS, 0x0E0u, 2)                        /* owning DME client, -1 empty */ \
    X(GS_STATE, IN_GS, 0x0F0u, 2)                         /* slot state (joined, ready, loaded, ...) */ \
    X(GS_RESERVED, IN_GS, 0x100u, 2)                      /* reservation (the host's) */ \
    X(GS_VALUE_A, IN_GS, 0x110u, 4)                       /* per-mode values from the join request */ \
    X(GS_VALUE_B, IN_GS, 0x130u, 4) \
    X(GS_ACCOUNT, IN_GS, 0x150u, 4)                       /* account id, -1 empty */ \
    X(MAP_PLAYERS, IN_PLAYERS, 0x000u, 4)                 /* the program's players array (a hero pointer a settings slot) */ \
    X(MAP_PLYS, IN_PROG, 0, 0x4DC0)                       /* the remote players' structs, by slot (the game has 8) */ \
    X(SLOT_A, IN_PROG, 1, 4)                              /* sdata word a slot (D_002410F8 in every program) */ \
    X(SLOT_B, IN_PROG, 2, 4)                              /* sdata word a slot (D_00249790 in map 40) */ \
    X(SLOT_C, IN_PROG, 3, 0x80)                           /* 0x80 bytes a slot: the moby ids a hero owns (D_00290178) */ \
    X(SLOT_D, IN_PROG, 4, 0x1C)                           /* 0x1C bytes a slot: the hero's state machine (D_003AA6E0) */ \
    X(SLOT_E, IN_PROG, 5, 4)                              /* a pointer a slot: the hero marker mobys (D_00249450) */ \
    X(EFFECT_POOL, IN_PROG, 6, 0x40)                      /* the effect descriptors: 24 in the game (D_00265140 in map 40), 88 here */ \
    X(PLY_MODE, AT, RAC3_MADDR(0x001A58B4u), 1)           /* a byte a slot at the profile struct + 0xA4 */ \
    X(MODE_SCORE, IN_MODE, 0x018u, 4)                     /* game mode: kills and deaths, s16 each */ \
    X(MODE_COLUMN_A, IN_MODE, 0x038u, 1)                  /* the modes' columns (siege, CTF) */ \
    X(MODE_COLUMN_B, IN_MODE, 0x040u, 1) \
    X(MODE_COLUMN_C, IN_MODE, 0x048u, 1) \
    X(MODE_COLUMN_D, IN_MODE, 0x050u, 1) \
    X(MODE_SHARE, IN_MODE, 0x058u, 4)                     /* a float a slot (siege's share) */ \
    X(MODE_WEAPONS, IN_MODE, 0x078u, 0x24)                /* kills and deaths per weapon */ \
    X(MODE_SUICIDES, IN_MODE, 0x198u, 2) \
    X(SLOT_PHASE, SPECIAL, 0, 0)                          /* func_L39_0065F4B8 and peers compare slot & 7 with the frame phase */ \
    X(PROJECTILES, PROGRAM_ARRAY, 0, 0x60)                /* func_L39_0054AA20, 24 mobys per DME client */ \
    X(SLOT_VECTOR, PROGRAM_ARRAY, 0, 16)                  /* func_L39_0063F0C8 writes a vector per gameplay slot */ \
    X(VISIBILITY, PROGRAM_ARRAY, 0, 2)                    /* func_L39_00635270, two local views of every slot */ \
    X(VISIBILITY_ROW, SPECIAL, 0, 0)                      /* the same function, local index times the row pitch */ \
    X(OWNER_NEXT, SPECIAL, 0, 0)                          /* next connected client after a departure */ \
    X(EVENT_LOCAL, SPECIAL, 0, 0)                         /* local event node */ \
    X(EVENT_SENDER, SPECIAL, 0, 0)                        /* DME sender before allocating a receive node */ \
    X(EVENT_RECEIVE, SPECIAL, 0, 0)                       /* received event node */ \
    X(EVENT_DISPATCH, SPECIAL, 0, 0)                      /* node entering the delayed handler */ \
    X(EVENT_CLIENT, SPECIAL, 0, 0)                        /* sender at bits 10..12 of a directed event */ \
    X(EVENT_CLIENT_WORD, SPECIAL, 0, 0)                   /* same sender scaled by four */ \
    X(PRESENCE_START, SPECIAL, 0, 0)                      /* base of a cleared set of eight stack bytes */ \
    X(PRESENCE, SPECIAL, 0, 0)                            /* team or client presence byte */ \
    X(SYNC_START, SPECIAL, 0, 0)                          /* new synchronization moby */ \
    X(SYNC_CLEAR, SPECIAL, 0, 0)                          /* start of a new round */ \
    X(SYNC_VARS, SPECIAL, 0, 0)                           /* select a moby for one callback */ \
    X(SYNC_VALUES, SPECIAL, 0, 0)                         /* response words */ \
    X(SYNC_FLAGS, SPECIAL, 0, 0)                          /* response flags */ \
    X(SYNC_ENTRIES, SPECIAL, 0, 0)                        /* 12-byte records */ \
    X(SYNC_TURN, SPECIAL, 0, 0)                           /* client at an elapsed time interval */ \
    X(PUSH_CREATE, SPECIAL, 0, 0)                         /* initialize the extra banks of a push moby */ \
    X(PUSH_VARS, SPECIAL, 0, 0)                           /* select an instance for one update */ \
    X(PUSH_INDEX, SPECIAL, 0, 0)                          /* word offset within a bank */ \
    X(PUSH_BANK, SPECIAL, 0, 0)                           /* bank for the current slot */ \
    X(DEPARTURE_COUNT, SPECIAL, 0, 0)                     /* notification count before appending */ \
    X(RELEASE_ORDINAL, SPECIAL, 0, 0)                     /* local player index accepted by the host */ \
    X(RELEASE_STORE, SPECIAL, 0, 0)                       /* associate that index with the pending slot */ \
    X(RELEASE_TARGET, SPECIAL, 0, 0)                      /* select a pending request */ \
    X(RELEASE_REPLY, SPECIAL, 0, 0)                       /* channel 17 reply payload */ \
    X(PENDING_INDEX, SPECIAL, 0, 0)                       /* bounded pending-client array before the next update */ \
    X(VOICE_DECODER, AT, RAC3_MADDR(0x00240290u) + 0x3D0u, 4)/* decoder by client at 0x00240660 */ \
    X(VOICE_MUTE, AT, RAC3_MADDR(0x00240290u) + 0x3F0u, 4)/* mute by client at 0x00240680 */ \
    X(TALKING_READ, SPECIAL, 0, 0)                        /* join the two talking bytes */ \
    X(TALKING_WRITE, SPECIAL, 0, 0)                       /* store the high talking byte */ \
    X(TALKING_LEAVE, SPECIAL, 0, 0)                       /* release a departing client */ \
    X(WINNER_NAME, SPECIAL, 0, 0)                         /* FFA winner copied by the original results screen */ \
    X(REMATCH, SPECIAL, 0, 0)                             /* first appearance of an account */ \
    X(TEAM_IDS, SPECIAL, 0, 0)                            /* member slots */ \
    X(TEAM_A, SPECIAL, 0, 0)                              /* member rating A */ \
    X(TEAM_B, SPECIAL, 0, 0)                              /* member rating B */ \
    X(TEAM_C, SPECIAL, 0, 0)                              /* member performance */ \
    X(TEAM_STATS, SPECIAL, 0, 0)                          /* team aggregates and count */ \
    X(TEAM_RETAIL, SPECIAL, 0, 0)                         /* bounded original results record */ \
    X(DAMAGE_CLEAR, SPECIAL, 0, 0)                        /* new attacker byte array */ \
    X(DAMAGE_MERGE, SPECIAL, 0, 0)                        /* read pending credits */ \
    X(DAMAGE_WRITE, SPECIAL, 0, 0)                        /* send all attacker bytes */ \
    X(DAMAGE_APPLY, SPECIAL, 0, 0)                        /* credit attackers after the first eight */ \
    X(HUD_GROUPS, SPECIAL, 0, 0)                          /* sorted teams on the in-match scoreboard */ \
    X(HUD_MEMBERS, SPECIAL, 0, 0)                         /* one linked node per hero */ \
    X(HUD_ROW, SPECIAL, 0, 0)                             /* the original frame-relative sorted row */ \
    X(HUD_COUNT, SPECIAL, 0, 0)                           /* number of populated teams */ \
    X(HUD_HEADERS, SPECIAL, 0, 0)                         /* reserve room for all score rows */ \
    X(TEAM_RGB, SPECIAL, 0, 0)                            /* three bytes per team */ \
    X(TEAM_MARKER, SPECIAL, 0, 0)                         /* packed color per hero */ \
    X(TEAM_LABEL, SPECIAL, 0, 0)                          /* bounded index into eight localized labels */ \
    X(RADAR_LABEL, SPECIAL, 0, 0)                         /* next directional indicator widget */ \
    X(RADAR_NEXT, SPECIAL, 0, 0)                          /* stop once the eighth visible indicator has been used */ \
    X(MEMBER_JOIN, SPECIAL, 0, 0)                         /* compact list append in func_001970F8 */ \
    X(RESULT_NAME, AT, RESULTS + 0x000u, 0x20)            /* the results: each slot's name */ \
    X(RESULT_FLAG, AT, RESULTS + 0x100u, 4) \
    X(RESULT_TEAM, AT, RESULTS + 0x120u, 4) \
    X(RESULT_SCORE, AT, RESULTS + 0x140u, 4)              /* kills and deaths, s16 each */ \
    X(RESULT_COLUMN_A, AT, RESULTS + 0x160u, 1) \
    X(RESULT_COLUMN_B, AT, RESULTS + 0x168u, 1) \
    X(RESULT_COLUMN_C, AT, RESULTS + 0x170u, 1) \
    X(RESULT_COLUMN_D, AT, RESULTS + 0x178u, 1) \
    X(RESULT_SHARE, AT, RESULTS + 0x180u, 4) \
    X(RESULT_SUICIDES, AT, RESULTS + 0x1B8u, 2) \
    X(RESULT_WEAPONS, AT, RESULTS + 0x1C8u, 0x24)
/* clang-format on */

enum {
#define WIDE_ID(name, where, base, stride) WIDE_##name,
    WIDE_TABLES(WIDE_ID)
#undef WIDE_ID
    WIDE_TABLE_COUNT
};

static const struct {
    const char* name;
    int where;
    uint32_t base, stride;
} wide_table[WIDE_TABLE_COUNT] = {

#define WIDE_ROW(name, where, base, stride) {#name, where, base, stride},
    WIDE_TABLES(WIDE_ROW)
#undef WIDE_ROW
};

/* Each program's players array (8 pointers, by slot), game-mode struct (ui-scoreboard.md 2.3) and
 * array of the remote players' 0x4DC0-byte structs (D_00315040 in map 40; slot s at + s * 0x4DC0, the
 * game's eight end where the next table of the program begins), then the program's own per-slot
 * tables (SLOT_A..D; the same instructions name other addresses in each program): level 39 and the
 * maps 40-53, and on NTSC-U 54 and 55. PAL's disc has no split-screen programs of maps 44 and 45
 * the port can load. */
#define PROGRAM_FIRST 39
#ifdef RAC3_NTSC
#define PROGRAM_LAST 55
#else
#define PROGRAM_LAST 53
#endif

/* The split-screen program of a map has its later data this much higher than the map's own. */
#define SPLIT_SHIFT 0x11000u

#define PROG_TABLES 7 /* the IN_PROG tables, in WIDE_TABLES order */

static const struct {
    uint32_t players, mode, prog[PROG_TABLES];
} wide_program[PROGRAM_LAST - PROGRAM_FIRST + 1] = {
    {RAC3_LADDR(39, 0x0024CE20u),
     RAC3_LADDR(39, 0x00352940u),
     {RAC3_LADDR(39, 0x00310900u),
      RAC3_LADDR(39, 0x002410F8u),
      RAC3_LADDR(39, 0x0024D528u),
      RAC3_LADDR(39, 0x00293F38u),
      RAC3_LADDR(39, 0x004840A0u),
      RAC3_LADDR(39, 0x0024CF40u),
      RAC3_LADDR(39, 0x00268F00u)}},
    {RAC3_LADDR(40, 0x00249330u),
     RAC3_LADDR(40, 0x00357260u),
     {RAC3_LADDR(40, 0x00315040u),
      RAC3_LADDR(40, 0x002410F8u),
      RAC3_LADDR(40, 0x00249790u),
      RAC3_LADDR(40, 0x00290178u),
      RAC3_LADDR(40, 0x003AA6E0u),
      RAC3_LADDR(40, 0x00249450u),
      RAC3_LADDR(40, 0x00265140u)}},
    {RAC3_LADDR(41, 0x00249530u),
     RAC3_LADDR(41, 0x003573A0u),
     {RAC3_LADDR(41, 0x00315180u),
      RAC3_LADDR(41, 0x002410F8u),
      RAC3_LADDR(41, 0x00249900u),
      RAC3_LADDR(41, 0x002902B8u),
      RAC3_LADDR(41, 0x003A9D20u),
      RAC3_LADDR(41, 0x00249650u),
      RAC3_LADDR(41, 0x00265280u)}},
    {RAC3_LADDR(42, 0x00249420u),
     RAC3_LADDR(42, 0x0034F2A0u),
     {RAC3_LADDR(42, 0x0030D080u),
      RAC3_LADDR(42, 0x002410F8u),
      RAC3_LADDR(42, 0x002497F0u),
      RAC3_LADDR(42, 0x002901B8u),
      RAC3_LADDR(42, 0x003A1C20u),
      RAC3_LADDR(42, 0x00249540u),
      RAC3_LADDR(42, 0x00265180u)}},
    {RAC3_LADDR(43, 0x002492A0u),
     RAC3_LADDR(43, 0x0034F120u),
     {RAC3_LADDR(43, 0x0030CF00u),
      RAC3_LADDR(43, 0x002410F8u),
      RAC3_LADDR(43, 0x00249670u),
      RAC3_LADDR(43, 0x00290038u),
      RAC3_LADDR(43, 0x003A19E0u),
      RAC3_LADDR(43, 0x002493C0u),
      RAC3_LADDR(43, 0x00265000u)}},
    {RAC3_LADDR(44, 0x00249320u),
     RAC3_LADDR(44, 0x0034F160u),
     {RAC3_LADDR(44, 0x0030CF40u),
      RAC3_LADDR(44, 0x002410F8u),
      RAC3_LADDR(44, 0x002496C0u),
      RAC3_LADDR(44, 0x00290078u),
      RAC3_LADDR(44, 0x003A1760u),
      RAC3_LADDR(44, 0x00249440u),
      RAC3_LADDR(44, 0x00265040u)}},
    {RAC3_LADDR(45, 0x002492A0u),
     RAC3_LADDR(45, 0x0034F120u),
     {RAC3_LADDR(45, 0x0030CF00u),
      RAC3_LADDR(45, 0x002410F8u),
      RAC3_LADDR(45, 0x00249658u),
      RAC3_LADDR(45, 0x00290038u),
      RAC3_LADDR(45, 0x003A19A0u),
      RAC3_LADDR(45, 0x002493C0u),
      RAC3_LADDR(45, 0x00265000u)}},
    {RAC3_LADDR(46, 0x00248EA0u),
     RAC3_LADDR(46, 0x0035FCE0u),
     {RAC3_LADDR(46, 0x0031DAC0u),
      RAC3_LADDR(46, 0x002410F8u),
      RAC3_LADDR(46, 0x00249240u),
      RAC3_LADDR(46, 0x002A0BF8u),
      RAC3_LADDR(46, 0x003B1F20u),
      RAC3_LADDR(46, 0x00248FC0u),
      RAC3_LADDR(46, 0x00275BC0u)}},
    {RAC3_LADDR(47, 0x00248FA0u),
     RAC3_LADDR(47, 0x0035FE20u),
     {RAC3_LADDR(47, 0x0031DC00u),
      RAC3_LADDR(47, 0x002410F8u),
      RAC3_LADDR(47, 0x00249370u),
      RAC3_LADDR(47, 0x002A0D38u),
      RAC3_LADDR(47, 0x003B2320u),
      RAC3_LADDR(47, 0x002490C0u),
      RAC3_LADDR(47, 0x00275D00u)}},
    {RAC3_LADDR(48, 0x00248FA0u),
     RAC3_LADDR(48, 0x0035FE60u),
     {RAC3_LADDR(48, 0x0031DC40u),
      RAC3_LADDR(48, 0x002410F8u),
      RAC3_LADDR(48, 0x002493A0u),
      RAC3_LADDR(48, 0x002A0D78u),
      RAC3_LADDR(48, 0x003B2AA0u),
      RAC3_LADDR(48, 0x002490C0u),
      RAC3_LADDR(48, 0x00275D40u)}},
    {RAC3_LADDR(49, 0x00248FA0u),
     RAC3_LADDR(49, 0x0035FDE0u),
     {RAC3_LADDR(49, 0x0031DBC0u),
      RAC3_LADDR(49, 0x002410F8u),
      RAC3_LADDR(49, 0x00249340u),
      RAC3_LADDR(49, 0x002A0CF8u),
      RAC3_LADDR(49, 0x003B2020u),
      RAC3_LADDR(49, 0x002490C0u),
      RAC3_LADDR(49, 0x00275CC0u)}},
    {RAC3_LADDR(50, 0x00249330u),
     RAC3_LADDR(50, 0x00368260u),
     {RAC3_LADDR(50, 0x00326040u),
      RAC3_LADDR(50, 0x002410F8u),
      RAC3_LADDR(50, 0x00249790u),
      RAC3_LADDR(50, 0x002A1178u),
      RAC3_LADDR(50, 0x003BB6E0u),
      RAC3_LADDR(50, 0x00249450u),
      RAC3_LADDR(50, 0x00276140u)}},
    {RAC3_LADDR(51, 0x00249530u),
     RAC3_LADDR(51, 0x003683A0u),
     {RAC3_LADDR(51, 0x00326180u),
      RAC3_LADDR(51, 0x002410F8u),
      RAC3_LADDR(51, 0x00249900u),
      RAC3_LADDR(51, 0x002A12B8u),
      RAC3_LADDR(51, 0x003BAD20u),
      RAC3_LADDR(51, 0x00249650u),
      RAC3_LADDR(51, 0x00276280u)}},
    {RAC3_LADDR(52, 0x00249420u),
     RAC3_LADDR(52, 0x003602A0u),
     {RAC3_LADDR(52, 0x0031E080u),
      RAC3_LADDR(52, 0x002410F8u),
      RAC3_LADDR(52, 0x002497F0u),
      RAC3_LADDR(52, 0x002A11B8u),
      RAC3_LADDR(52, 0x003B2C20u),
      RAC3_LADDR(52, 0x00249540u),
      RAC3_LADDR(52, 0x00276180u)}},
    {RAC3_LADDR(53, 0x002492A0u),
     RAC3_LADDR(53, 0x00360120u),
     {RAC3_LADDR(53, 0x0031DF00u),
      RAC3_LADDR(53, 0x002410F8u),
      RAC3_LADDR(53, 0x00249670u),
      RAC3_LADDR(53, 0x002A1038u),
      RAC3_LADDR(53, 0x003B29E0u),
      RAC3_LADDR(53, 0x002493C0u),
      RAC3_LADDR(53, 0x00276000u)}},
#ifdef RAC3_NTSC
    /* 54 and 55, from the rows of 44 and 45. As in every NTSC-U row, the remote players' structs
     * are unknown. */
    {RAC3_LADDR(44, 0x00249320u),
     RAC3_LADDR(44, 0x0034F160u) + SPLIT_SHIFT,
     {0,
      RAC3_LADDR(44, 0x002410F8u),
      RAC3_LADDR(44, 0x002496C0u),
      RAC3_LADDR(44, 0x00290078u) + SPLIT_SHIFT,
      RAC3_LADDR(44, 0x003A1760u) + SPLIT_SHIFT,
      RAC3_LADDR(44, 0x00249440u),
      RAC3_LADDR(44, 0x00265040u) + SPLIT_SHIFT}},
    {RAC3_LADDR(45, 0x002492A0u),
     RAC3_LADDR(45, 0x0034F120u) + SPLIT_SHIFT,
     {0,
      RAC3_LADDR(45, 0x002410F8u),
      RAC3_LADDR(45, 0x00249658u),
      RAC3_LADDR(45, 0x00290038u) + SPLIT_SHIFT,
      RAC3_LADDR(45, 0x003A19A0u) + SPLIT_SHIFT,
      RAC3_LADDR(45, 0x002493C0u),
      RAC3_LADDR(45, 0x00265000u) + SPLIT_SHIFT}},
#endif
};

/* Active walk width, from WIDE_GAME through rac3_mp_wide_limit(). */
static int wide_slots = WIDE_GAME;
static gaddr
    wide_ext[WIDE_TABLE_COUNT]; /* the port's tables of entries 8-23 (all but the settings') */
static gaddr wide_spare;        /* empty settings until the companion arrives */
static gaddr wide_object;       /* OBJECT_GAME_SETTINGS_WIDE's data on this console */
static int wide_overlay = -1;   /* the program the per-program tables were last used in */
static int offline_width;       /* the room's width, held while its match plays on offline */
static gaddr kept_object;       /* slots 8-23 of the settings, kept beside D_002359E0 */
static int kept_copied;         /* kept_object holds this teardown's copy */

/* Use the same switch as mp_net_log without pulling the network core into map builds. */
static int wide_log(void) {
    const char* value = openrac_env_string("OPENRAC_RAC3_NET_LOG");

    return value != NULL && *value != 0 && *value != '0';
}

/* Where each settings array's slots 8-23 sit in OBJECT_GAME_SETTINGS_WIDE: the arrays in their
 * order, each WIDE_EXTRA entries long. */
static uint32_t wide_object_offset(int table) {
    uint32_t off = 0;

    /* Sum the sizes of the settings arrays that come before `table`. */
    for (int t = 0; t < table; t++) {
        /* Only the settings object's arrays have entries in the wide object. */
        if (wide_table[t].where == IN_GS) {
            off += wide_table[t].stride * WIDE_EXTRA;
        }
    }

    return off;
}

uint32_t rac3_mp_wide_object_size(void) {
    return wide_object_offset(WIDE_TABLE_COUNT);
}

/* Match the empty slots from func_00199C80, including the rating and team sentinels. */
void rac3_mp_wide_object_clear(gaddr data) {
    memset(G(data), 0, rac3_mp_wide_object_size());

    /* Each unassigned field has its own representation of -1. */
    for (int i = 0; i < WIDE_EXTRA; i++) {
        GREF(int16_t, data + wide_object_offset(WIDE_GS_TEAM) + 2u * (uint32_t)i) = -1;
        GREF(int16_t, data + wide_object_offset(WIDE_GS_SKIN) + 2u * (uint32_t)i) = -1;
        GREF(float, data + wide_object_offset(WIDE_GS_VALUE_A) + 4u * (uint32_t)i) = -1.0f;
        GREF(float, data + wide_object_offset(WIDE_GS_VALUE_B) + 4u * (uint32_t)i) = -1.0f;
        GREF(int16_t, data + wide_object_offset(WIDE_GS_CLIENT) + 2u * (uint32_t)i) = -1;
        GREF(int32_t, data + wide_object_offset(WIDE_GS_ACCOUNT) + 4u * (uint32_t)i) = -1;
    }
}

void rac3_mp_wide_object(gaddr data) {
    wide_object = data;
}

int rac3_mp_wide_available(void) {
#ifdef RAC3_PAL
    return 1;
#else
    /* NTSC-U's sites and addresses are not carried yet (wide.json, release.json): its rooms stay at 8. */
    return 0;
#endif
}

/* func_00197498 and func_L39_0061D800 use bits 28..31 for the creator.
 * func_L39_00677A20 and func_L39_00677BB8 also consume only four target
 * bits. Admission must apply this limit to both gameplay slots and DME IDs. */
int rac3_mp_wide_limit(void) {
    return rac3_mp_wide_available() ? WIDE_IDENTITY_LIMIT : WIDE_GAME;
}

/* A new room, a new session or a program after the offline match's: the kept settings
 * are no longer the ones in use. The width is the caller's. */
static void offline_release(void) {
    if (wide_object != 0 && wide_object == kept_object) {
        wide_object = 0;
    }
    offline_width = 0;
}

void rac3_mp_wide_set_slots(int slots) {
    const int limit = rac3_mp_wide_limit();

    if (slots < WIDE_GAME) {
        slots = WIDE_GAME;
    }
    if (slots > limit) {
        if (wide_log()) {
            rac3_mp_log("[warning] rac3: wide clamp requested=%d limit=%d\n", slots, limit);
        }
        slots = limit;
    }

    if (slots != wide_slots && wide_log()) {
        rac3_mp_log("[info] rac3: wide slots=%d previous=%d\n", slots, wide_slots);
    }

    wide_slots = slots;
    offline_release();
}

int rac3_mp_wide_slots(void) {
    return wide_slots;
}

/* A bound of the game's over its slots (8; 7 for "the last slot", ...): the room's. */
int rac3_mp_wide_bound(int game) {
    /* The effect pool's bound of 24 grows by its own step, not one entry a slot. */
    if (game == EFFECT_POOL_GAME) {
        return game + EFFECT_POOL_PER_SLOT * (wide_slots - WIDE_GAME);
    }

    return game + wide_slots - WIDE_GAME;
}

/* func_00199050 starts at the last player field and walks BACKWARDS. Its addiu is
 * 7 * sizeof(NetPlayer) + offsetof(player), unlike the other loops' one-past pointers. */
int rac3_mp_wide_span(int game) {
    const int stride = (int)wide_table[WIDE_NET_PLAYERS].stride;

    if (game == (WIDE_GAME - 1) * stride + 4) {
        return (wide_slots - 1) * stride + 4;
    }

    /* func_L39_005A12B8 and func_L39_0061BFF8 also walk from the last slot.
     * The latter's immediate includes the 0xA4 profile offset. */
    /* func_0019BDE0 and func_0019BFF0 clear the voice arrays in reverse. */
    if (game == 0x1C) {
        return (wide_slots - 1) * 4;
    }
    if (game == 0x380) {
        return (wide_slots - 1) * 0x80;
    }
    if (game == 0xAB) {
        return 0xA4 + wide_slots - 1;
    }

    return game / WIDE_GAME * wide_slots;
}

/* The entries the game keeps in a table itself: 8, but the effect descriptors' pool of 24 (the room
 * adds its own beyond them). */
static uint32_t wide_native(int table) {
    return table == WIDE_EFFECT_POOL ? EFFECT_POOL_GAME : (uint32_t)WIDE_GAME;
}

/* The entries the port adds past the game's: 16 for a per-slot table, but 64 for the effect pool
 * (EFFECT_POOL_PER_SLOT for each of the 16 extra slots), so the pool holds 24 + 64 = 88 entries
 * in a room of 24 (assumed: the per-hero need of the pool was not measured). */
#define POOL_EXTRA ((uint32_t)EFFECT_POOL_PER_SLOT * WIDE_EXTRA)

/* Returns how many entries the port adds past the game's for `table`. */
static uint32_t wide_extra(int table) {
    if (wide_table[table].where == PROGRAM_ARRAY) {
        return WIDE_MAX;
    }

    return table == WIDE_EFFECT_POOL ? POOL_EXTRA : (uint32_t)WIDE_EXTRA;
}

/* Match the empty client sentinels in func_00198478 and func_001990D8 on both
 * first allocation and reconnect. Zero is a live client, usually the host. */
static void clear_extension(int table) {
    const uint32_t stride = wide_table[table].stride;
    const gaddr data = wide_ext[table];

    const int empty = table == WIDE_NET_SLOT_REQUESTS || table == WIDE_VOICE_DECODER;
    memset(G(data), empty ? 0xFF : 0, wide_extra(table) * stride);

    if (table == WIDE_NET_PLAYERS) {
        for (uint32_t i = 0; i < WIDE_EXTRA; i++) {
            GREF(int32_t, data + i * stride) = -1;
        }
    }
}

/* Allocate the extra entries once, with the game's empty values. */
static gaddr wide_extension(int table) {
    /* A table's extra entries are made on first use, empty as the game's own at start. */
    if (wide_ext[table] == 0) {
        wide_ext[table] = openrac_guest_static(wide_extra(table) * wide_table[table].stride);
        clear_extension(table);
    }

    return wide_ext[table];
}

#define RES_TEAMS 0x2E8u
#define RES_TEAM_BYTES 0xA4u
#define RES_TEAM_COUNT 0x8Cu
#define RES_TEAM_STATS 0x80u

/* func_L39_006DEDF8 passes entire member arrays to the mean and deviation
 * routines. Give each of the four arrays a full contiguous row. Its original
 * 0x20 pitch is ambiguous at member eight, so each site names its column. */
#define TEAM_ROW (4u * WIDE_MAX)
#define TEAM_BYTES (4u * TEAM_ROW + RES_TEAM_BYTES - RES_TEAM_STATS)
static gaddr result_teams;

/* The election's answer last logged for each departed owner (-1 to 23, at owner + 1), as
 * next + 2 (0: none yet), and the live clients it was found among. */
static uint8_t election_logged[WIDE_MAX + 1];
static uint32_t election_live;

/* func_L39_006628F0 sees the full DME sender before it allocates the node.
 * Delivery can be delayed and reordered, so only the allocation uses this temporary. */
static uint32_t pending_sender;
static uint32_t event_sender;

/* Per-moby arrays are keyed by the address of the moby's variables. The game
 * allocates them with each instance. Recycle the same guest storage on map load
 * and reinitialize on creation even when the game reuses an address. */
typedef struct {
    gaddr next;
    gaddr vars;
} moby_block;

typedef struct {
    gaddr first;
    uint32_t bytes;
} moby_pool;

#define SYNC_FLAGS_OFFSET (4u * WIDE_MAX)
#define SYNC_ENTRIES_OFFSET (5u * WIDE_MAX)
#define SYNC_ENTRY_BYTES 12u

static moby_pool sync_pool = {0, SYNC_ENTRIES_OFFSET + WIDE_MAX* SYNC_ENTRY_BYTES};
#define PUSH_BYTES 0x1D0u
static moby_pool push_pool = {0, PUSH_BYTES*(WIDE_EXTRA / WIDE_GAME)};
static gaddr push_data;
static uint32_t push_bank;
static gaddr sync_vars, sync_data;
static gaddr presence_frame, presence_extra;

/* Keep both the block and its data quadword aligned for the game's vector loads. */
#define MOBY_DATA 16u

/* Select an instance, creating a new block only at a new peak number of instances. */
static gaddr moby_data(moby_pool* pool, gaddr vars, int create) {
    gaddr block = pool->first;

    while (block) {
        const gaddr key = GREF(moby_block, block).vars;

        if (key == vars || !key) {
            break;
        }
        block = GREF(moby_block, block).next;
    }

    if (!block) {
        block = openrac_guest_static(MOBY_DATA + pool->bytes);
        GREF(moby_block, block).next = pool->first;
        GREF(moby_block, block).vars = 0;
        pool->first = block;
    }

    if (create || !GREF(moby_block, block).vars) {
        GREF(moby_block, block).vars = vars;
        memset(G(block + MOBY_DATA), 0, pool->bytes);
        if (wide_log()) {
            rac3_mp_log(
                "[info] rac3: wide create overlay=%d vars=%08x bytes=%u\n",
                wide_overlay,
                vars,
                pool->bytes
            );
        }
    }

    return block + MOBY_DATA;
}

/* Loading a program destroys the previous overlay's mobys, even on a same-map replay. */
static void reset_mobys(moby_pool* pool) {
    for (gaddr b = pool->first; b; b = GREF(moby_block, b).next) {
        if (GREF(moby_block, b).vars && wide_log()) {
            rac3_mp_log(
                "[info] rac3: wide destroy overlay=%d vars=%08x\n",
                wide_overlay,
                GREF(moby_block, b).vars
            );
        }
        GREF(moby_block, b).vars = 0;
    }
}

/* func_L39_00672248 counts distinct teams, including the high FFA team IDs.
 * func_L40_00434AB8 uses a similar cleared array indexed by client. Both are
 * leaf scans between memset and the last use, so their extra bytes can be shared. */
static gaddr presence_address(gaddr address, int table) {
    if (table == WIDE_PRESENCE_START) {
        presence_frame = address;
        if (!presence_extra) {
            presence_extra = openrac_guest_static(WIDE_EXTRA + 1);
        }
        memset(G(presence_extra), 0, WIDE_EXTRA + 1);
        return address;
    }

    const uint32_t index = address - presence_frame;

    if (index < WIDE_GAME) {
        return address;
    }
    return presence_extra + (index < WIDE_MAX ? index - WIDE_GAME : WIDE_EXTRA);
}

/* Call on every program load, including a reload of the same map. A lobby load
 * preserves the completed results for func_L39_006A7928. */
void rac3_mp_wide_program_reset(int overlay) {
    const int map = overlay > PROGRAM_FIRST && overlay <= PROGRAM_LAST;

    if (wide_log()) {
        rac3_mp_log(
            "[info] rac3: wide reset overlay=%d previous=%d slots=%d\n",
            overlay,
            wide_overlay,
            wide_slots
        );
    }

    /* A match played on offline keeps its width through level 39's results screen
     * (func_L39_006A7928 reads slots 8 and up). Any other program goes back to eight. */
    if (offline_width && overlay != PROGRAM_FIRST) {
        if (wide_log()) {
            rac3_mp_log(
                "[info] rac3: wide offline end overlay=%d slots=%d\n", overlay, offline_width
            );
        }
        offline_release();
        wide_slots = WIDE_GAME;
    }

    /* Clear the extra entries of every table the new program owns. */
    for (int t = 0; t < WIDE_TABLE_COUNT; t++) {
        const int program = wide_table[t].where == IN_PLAYERS || wide_table[t].where == IN_MODE
                            || wide_table[t].where == IN_PROG
                            || wide_table[t].where == PROGRAM_ARRAY;
        const int results = t >= WIDE_RESULT_NAME && map;

        /* Only made tables of the program, or the results at a map's start, are cleared. */
        if ((program || results) && wide_ext[t] != 0) {
            clear_extension(t);
        }
    }

    if (map && result_teams) {
        memset(G(result_teams), 0, WIDE_MAX * TEAM_BYTES);
    }
    reset_mobys(&sync_pool);
    reset_mobys(&push_pool);
    push_data = 0;
    push_bank = 0;
    sync_vars = sync_data = 0;
    pending_sender = 0;
    event_sender = 0;
    memset(election_logged, 0, sizeof election_logged);
    wide_overlay = overlay;
}

/* Also catch changes when the first access is a relocated whole array. */
static int program_row(void) {
    const int overlay = openrac_game_loaded_overlay();

    if (overlay != wide_overlay) {
        rac3_mp_wide_program_reset(overlay);
    }

    return overlay < PROGRAM_FIRST || overlay > PROGRAM_LAST ? -1 : overlay - PROGRAM_FIRST;
}

/* The game's base of a table: an address, or 0 where the table has none now (no settings object,
 * a program without the table). */
static uint32_t wide_base(int table) {
    const uint32_t base = wide_table[table].base;

    /* Each kind of table finds its base in a different place. */
    switch (wide_table[table].where) {
        case IN_GS:
            return GREF(uint32_t, GS_POINTER) != 0 ? GREF(uint32_t, GS_POINTER) + base : 0;
        case IN_MODE:
        case IN_PROG:
        case IN_PLAYERS: {
            const int row = program_row();
            const int where = wide_table[table].where;

            if (row < 0) {
                return 0;
            }

            /* A per-program table's base is its address in this program's row. */
            if (where == IN_PROG) {
                return wide_program[row].prog[base];
            }

            const uint32_t at =
                where == IN_MODE ? wide_program[row].mode : wide_program[row].players;
            return at != 0 ? at + base : 0;
        }
        default:
            return base;
    }
}

/* func_L39_0061CF78 reads client IDs from compact connection positions. */
static uint32_t client_at(uint32_t pos) {
    const gaddr at = pos < WIDE_GAME
                         ? wide_base(WIDE_NET_CLIENT_BY_SLOT) + 4 * pos
                         : wide_extension(WIDE_NET_CLIENT_BY_SLOT) + 4 * (pos - WIDE_GAME);

    return GREF(uint32_t, at);
}

/* func_L40_004349A0 divides time into one turn per connected console.
 * The compact list can have holes in its client IDs and a different ordering
 * on each console. Pick by numeric rank so all peers select the same client. */
static uint32_t sync_turn(uint32_t rank) {
    const uint32_t count = GREF(uint32_t, NET_CLIENT_COUNT);
    uint32_t live = 0;

    if (count > (uint32_t)wide_slots) {
        return UINT32_MAX;
    }

    for (uint32_t pos = 0; pos < count; pos++) {
        const uint32_t client = client_at(pos);

        if (client < (uint32_t)wide_slots) {
            live |= 1u << client;
        }
    }

    for (uint32_t i = 0; i < (uint32_t)wide_slots; i++) {
        if ((live & (1u << i)) && rank-- == 0) {
            return i;
        }
    }
    return UINT32_MAX;
}

/* func_L40_00434270 starts a round, 00434418 records the responses and
 * 00434AB8 checks them. Each selects the moby before using its arrays. Keep
 * all entries together so pointer walks can cross the eighth client. */
static gaddr sync_address(gaddr address, int table) {
    switch (table) {
        case WIDE_SYNC_START:
        case WIDE_SYNC_CLEAR:
        case WIDE_SYNC_VARS:
            sync_vars = address;
            sync_data = moby_data(&sync_pool, address, table == WIDE_SYNC_START);
            if (table == WIDE_SYNC_CLEAR) {
                memset(G(sync_data), 0, SYNC_ENTRIES_OFFSET);
            }
            return address;
        case WIDE_SYNC_VALUES:
            return sync_data + (address - sync_vars - 0x30u);
        case WIDE_SYNC_FLAGS:
            return sync_data + SYNC_FLAGS_OFFSET + (address - sync_vars - 0x50u);
        case WIDE_SYNC_ENTRIES:
            /* Some sites form vars + index * 12 and add 0x58 on the load. */
            return sync_data + SYNC_ENTRIES_OFFSET + (address - sync_vars - 0x58u);
        case WIDE_SYNC_TURN:
            return sync_turn(address);
        default:
            return address;
    }
}

/* The election holds no state of its own: func_L40_0053F7F0 asks it which console runs a moby
 * whose turn falls to a departed client, for every such moby on every frame, and
 * func_L39_0066C5B0 asks again each frame until the new owner's event 6 arrives. Log an answer
 * only when it is new for its owner, or when the live clients changed since the last line. */
static void election_log(uint32_t owner, uint32_t next, uint32_t live, uint32_t count) {
    const uint32_t key = owner + 1;
    const uint8_t answer = (uint8_t)(next == owner ? 1 : next + 2);

    if (live != election_live) {
        memset(election_logged, 0, sizeof election_logged);
        election_live = live;
    }
    if (key > WIDE_MAX || election_logged[key] == answer) {
        return;
    }
    election_logged[key] = answer;
    rac3_mp_log(
        "[info] rac3: wide election owner=%d next=%d local=%d clients=%u\n",
        (int)owner,
        next == owner ? -1 : (int)next,
        GREF(int32_t, NET_LOCAL_CLIENT),
        count
    );
}

/* func_L39_0066C4D8 starts at owner + 1. Look up the first live candidate in
 * numeric order, even if the compact list was reordered. With none, return the
 * departed owner so the game's equality branch terminates before wrapping. */
static uint32_t owner_candidate(uint32_t first) {
    const uint32_t owner = first - 1;
    const uint32_t count = GREF(uint32_t, NET_CLIENT_COUNT);
    const uint32_t width = (uint32_t)wide_slots;
    uint32_t best = width;
    uint32_t next = owner;
    uint32_t live = 0;

    /* With no previous owner (-1), the game's first candidate is zero. */
    if (count > width || first > width) {
        return owner;
    }

    for (uint32_t pos = 0; pos < count; pos++) {
        const uint32_t client = client_at(pos);

        if (client < width) {
            live |= 1u << client;
        }
        if (client < width && client != owner) {
            const uint32_t distance = (client + width - first) % width;

            if (distance < best) {
                best = distance;
                next = client;
            }
        }
    }

    if (wide_log()) {
        election_log(owner, next, live, count);
    }
    return next;
}

/* func_L39_006625A8 packs just three bits of client between payload length
 * and delay. Keep the sender with the queue node, beyond its 12 + 63 wire bytes.
 * +0x54 is the read cursor, +0x55 the send flag, +0x58 the next node. The
 * callback from func_L39_006629B0 is synchronous on the game thread. */
#define EVENT_SOURCE_BYTE 0x56u

static uint32_t event_value(uint32_t value, int table) {
    if (wide_slots <= WIDE_GAME) {
        return value;
    }

    switch (table) {
        case WIDE_EVENT_SENDER:
            pending_sender = value;
            break;
        case WIDE_EVENT_LOCAL:
        case WIDE_EVENT_RECEIVE: {
            const uint32_t sender =
                table == WIDE_EVENT_LOCAL ? GREF(uint32_t, NET_LOCAL_CLIENT) : pending_sender;

            GREF(uint8_t, value + EVENT_SOURCE_BYTE) = (uint8_t)sender;
            break;
        }
        case WIDE_EVENT_DISPATCH:
            event_sender = GREF(uint8_t, value + EVENT_SOURCE_BYTE);
            break;
        case WIDE_EVENT_CLIENT:
        case WIDE_EVENT_CLIENT_WORD:
            if (event_sender < (uint32_t)wide_slots) {
                return table == WIDE_EVENT_CLIENT ? event_sender : event_sender * 4;
            }
            break;
    }

    return value;
}

/* func_L40_00413978 uses two vectors and six words per hero in parallel
 * arrays. Keep the original layout for its vector loads. r23 saves the full
 * next slot before the delay instruction wraps the vector index in r20. */
static uint32_t push_value(uint32_t value, int table) {
    if (table == WIDE_PUSH_INDEX) {
        push_bank = value / (4 * WIDE_GAME);
        return value % (4 * WIDE_GAME);
    }
    if (table == WIDE_PUSH_BANK) {
        return push_bank ? push_data + (push_bank - 1) * PUSH_BYTES : value;
    }

    const int create = table == WIDE_PUSH_CREATE;
    push_data = moby_data(&push_pool, value, create);
    if (create) {
        /* a110 starts at -1 and the step repeats every eight slots. The
         * remaining fields (including owner) start at zero in a fresh block. */
        for (uint32_t i = 0; i < push_pool.bytes; i += PUSH_BYTES) {
            memcpy(G(push_data + i + 0x110), G(value + 0x110), 0x40);
        }
    }
    return value;
}

/* func_L39_006703B0 appends before checking capacity. Timer 8 is the count
 * itself. Evict the shortest-lived remaining message, using the same swap
 * with the last entry as func_L39_00670438 on expiry. */
static gaddr departure_count(gaddr count) {
    const int row = program_row();
    const gaddr timers = count - WIDE_GAME * 4;
    const int used = GREF(int, count);

    if (row < 0 || (used >= 0 && used < WIDE_GAME)) {
        return count;
    }

    const gaddr messages = wide_program[row].mode + 0x218;
    const int last = WIDE_GAME - 1;
    int oldest = 0;
    for (int i = 1; i < WIDE_GAME; i++) {
        if (GREF(int, timers + 4 * i) < GREF(int, timers + 4 * oldest)) {
            oldest = i;
        }
    }
    if (oldest != last) {
        GREF(int, timers + 4 * oldest) = GREF(int, timers + 4 * last);
        memcpy(G(messages + oldest * 0x30), G(messages + last * 0x30), 0x30);
    }
    GREF(int, count) = last;
    if (wide_log()) {
        rac3_mp_log(
            "[info] rac3: wide drop=departure-notice overlay=%d index=%d count=%d\n",
            wide_overlay,
            oldest,
            used
        );
    }
    return count;
}

uint32_t rac3_mp_wide_address(uint32_t address, int table);

/* func_0019A460 and func_0019C2C0 update one byte at settings +0x19E.
 * The next byte is an option. Use the low byte of the first unused reservation
 * in the fixed-size companion for clients 8..15. Old hosts clear it to zero. */
static uint32_t talking_value(uint32_t value, int table) {
    const gaddr high =
        wide_object + wide_object_offset(WIDE_GS_RESERVED) + 2 * (WIDE_IDENTITY_LIMIT - WIDE_GAME);

    if (table == WIDE_TALKING_LEAVE && value < (uint32_t)wide_slots) {
        const gaddr gs = GREF(gaddr, GS_POINTER);
        if (gs && value < WIDE_GAME) {
            GREF(uint8_t, gs + 0x19E) &= ~(1u << value);
        } else if (wide_object && value >= WIDE_GAME) {
            GREF(uint8_t, high) &= ~(1u << (value - WIDE_GAME));
        }
        const gaddr decoder = wide_base(WIDE_VOICE_DECODER) + 4 * value;
        const gaddr mute = wide_base(WIDE_VOICE_MUTE) + 4 * value;
        GREF(int, rac3_mp_wide_address(decoder, WIDE_VOICE_DECODER)) = -1;
        GREF(int, rac3_mp_wide_address(mute, WIDE_VOICE_MUTE)) = 0;
    } else if (wide_slots > WIDE_GAME && wide_object) {
        if (table == WIDE_TALKING_READ) {
            return value | ((uint32_t)GREF(uint8_t, high) << 8);
        }
        if (table == WIDE_TALKING_WRITE) {
            GREF(uint8_t, high) = (uint8_t)(value >> 8);
        }
    }
    return value;
}

/* func_0019A4D0 has matched the sender's ordinal in r7 before it queues
 * requestClient. Preserve it per slot since the first local player may leave
 * before any of the four lobby loops sends the channel 17 reply. */
static uint32_t release_ordinal[WIDE_MAX];
static uint32_t release_index, release_slot;

static gaddr release_value(gaddr address, int table) {
    if (table == WIDE_RELEASE_ORDINAL) {
        release_index = address;
        return address;
    }
    if (table == WIDE_RELEASE_REPLY) {
        GREF(uint32_t, address) = release_ordinal[release_slot];
        if (wide_log()) {
            const gaddr base = wide_base(WIDE_NET_SLOT_REQUESTS);
            const gaddr at = rac3_mp_wide_address(base + 4 * release_slot, WIDE_NET_SLOT_REQUESTS);
            rac3_mp_log(
                "[info] rac3: wide release client=%d slot=%u local=%u state=%u\n",
                GREF(int, at),
                release_slot,
                release_ordinal[release_slot],
                GREF(uint8_t, address + 6)
            );
        }
        return address;
    }

    const uint32_t slot = (address - wide_base(WIDE_NET_SLOT_REQUESTS)) / 4;
    if (slot < WIDE_MAX) {
        if (table == WIDE_RELEASE_STORE) {
            release_ordinal[slot] = release_index;
        } else {
            release_slot = slot;
        }
    }
    return rac3_mp_wide_address(address, WIDE_NET_SLOT_REQUESTS);
}

static gaddr team_address(gaddr address, int table) {
    const uint32_t offset = address - (RESULTS + RES_TEAMS);

    /* func_L39_00670D90 writes only the eight stock players and records.
     * func_L39_006E1108 uses their IDs in an eight-player telemetry packet. */
    if (table == WIDE_TEAM_RETAIL) {
        static gaddr unused;
        if (offset / RES_TEAM_BYTES < WIDE_GAME) {
            return address;
        }
        if (!unused) {
            unused = openrac_guest_static(4);
        }
        GREF(int, unused) = 0;
        return unused;
    }

    const uint32_t column = table - WIDE_TEAM_IDS;
    const uint32_t rel = offset - column * 0x20;
    const uint32_t team = rel / RES_TEAM_BYTES;
    const uint32_t member = rel % RES_TEAM_BYTES;
    if (!result_teams || team >= WIDE_MAX || member >= TEAM_ROW) {
        static gaddr empty;
        if (!empty) {
            empty = openrac_guest_static(TEAM_ROW);
            memset(G(empty), 0, TEAM_ROW);
        }
        return empty;
    }
    return result_teams + team * TEAM_BYTES + column * TEAM_ROW + member;
}

/* func_L39_006A74F8 sends one invitation per account. Adjacent slots
 * need not belong to the same console and an earlier player may have left. */
static gaddr rematch_account(gaddr address) {
    static gaddr skip;
    const uint32_t slot = (address - wide_base(WIDE_GS_ACCOUNT)) / 4;
    const gaddr at = rac3_mp_wide_address(address, WIDE_GS_ACCOUNT);

    for (uint32_t i = 0; i < slot && i < WIDE_MAX; i++) {
        const gaddr other = rac3_mp_wide_settings(0x150, i);
        if (other && GREF(int, other) == GREF(int, at)) {
            if (!skip) {
                skip = openrac_guest_static(4);
                GREF(int, skip) = -1;
            }
            return skip;
        }
    }
    return at;
}

/* func_L39_006A83B8 has only eight names in its widget. Use the captured
 * result for a high FFA winner, even if lobby membership has changed. */
static gaddr winner_name(gaddr address) {
    const int winner = GREF(int, RESULTS + 0x1A8);
    static gaddr empty;

    if (winner < 0 || winner >= wide_slots) {
        if (!empty) {
            empty = openrac_guest_static(1);
            GREF(uint8_t, empty) = 0;
        }
        return empty;
    }
    return winner < WIDE_GAME ? address : rac3_mp_wide_results(0, winner);
}

/* func_L39_00662AA0 records the payload size in bits 4..9. The last
 * field of both objective damage variants is the attacker array, optionally
 * preceded by a float. The retail reader still copies eight bytes to its
 * frame. Only take the tail when the node has exactly the negotiated width. */
static gaddr damage_counts;

static gaddr damage_address(gaddr address, int table) {
    if (!damage_counts) {
        damage_counts = openrac_guest_static(WIDE_MAX);
    }
    if (table == WIDE_DAMAGE_CLEAR) {
        memset(G(damage_counts), 0, WIDE_MAX);
        return address;
    }
    if (table == WIDE_DAMAGE_WRITE) {
        memcpy(G(damage_counts), G(address), WIDE_GAME);
        return damage_counts;
    }

    const int length = (GREF(uint32_t, address) >> 4) & 63;
    const int cursor = GREF(uint8_t, address + 0x54);
    const int count = length - cursor;
    if (count == WIDE_GAME) {
        return address;
    }
    if (count != wide_slots) {
        /* Keep malformed counts out of the original eight-byte reader too. */
        static gaddr empty;
        if (!empty) {
            empty = openrac_guest_static(0x5C);
            memset(G(empty), 0, 0x5C);
        }
        GREF(uint8_t, empty + 0x54) = 0;
        if (wide_log()) {
            rac3_mp_log(
                "[warning] rac3: wide drop=damage-array uid=%08x count=%d slots=%d\n",
                GREF(uint32_t, address + 8),
                count,
                wide_slots
            );
        }
        return empty;
    }

    const gaddr counts = address + 12 + cursor;
    if (table == WIDE_DAMAGE_MERGE) {
        memcpy(G(damage_counts + WIDE_GAME), G(counts + WIDE_GAME), count - WIDE_GAME);
    } else {
        /* Match the eight unscaled additions in func_L40_004250A0 and
         * func_L40_00431568, even for a terminal event with no damage float. */
        const gaddr share = wide_extension(WIDE_MODE_SHARE);
        for (int i = WIDE_GAME; i < count; i++) {
            GREF(float, share + 4 * (i - WIDE_GAME)) += GREF(uint8_t, counts + i);
        }
    }
    return address;
}

/* func_L39_005DF510 sorts a group per team and links up a member per
 * player. func_L39_005DF8F8 passes both arrays on its stack and later reads
 * fields relative to that frame. The sorted list owns all its nodes until
 * the HUD has drawn this view. */
#define HUD_GROUP_BYTES 0x18u
#define HUD_MEMBER_BYTES 0x1Cu
#define HUD_ROWS 16u

static uint32_t hud_value(uint32_t value, int table) {
    static gaddr groups, frame;
    static int headers;

    if (!groups) {
        groups = openrac_guest_static(WIDE_MAX * (HUD_GROUP_BYTES + HUD_MEMBER_BYTES));
    }
    switch (table) {
        case WIDE_HUD_GROUPS:
            frame = value;
            return groups;
        case WIDE_HUD_MEMBERS:
            return groups + WIDE_MAX * HUD_GROUP_BYTES;
        case WIDE_HUD_ROW:
            return groups + (value - frame);
        case WIDE_HUD_COUNT: {
            uint32_t rows = value;
            for (uint32_t i = 0; i < value && rows <= HUD_ROWS; i++) {
                gaddr member = GREF(gaddr, groups + i * HUD_GROUP_BYTES + 0x14);
                while (member && rows <= HUD_ROWS) {
                    rows++;
                    member = GREF(gaddr, member + 0x18);
                }
            }
            /* Drop optional team headers together when they would push any
             * player past the sixteen text widgets. Keep the sorted groups. */
            headers = rows <= HUD_ROWS;
            return value;
        }
        case WIDE_HUD_HEADERS:
            return headers ? value : 0;
        default:
            return value;
    }
}

/* func_L39_0066C788 and five inline readers use a packed RGB palette.
 * func_L39_0055D598 has just two packed marker colors. Keep the original
 * entries and give additional FFA slots distinct colors. */
static gaddr team_colors(gaddr address, int table) {
    static const uint8_t colors[WIDE_IDENTITY_LIMIT][3] = {
        {32, 32, 192},
        {192, 32, 32},
        {32, 192, 32},
        {192, 128, 32},
        {176, 192, 32},
        {128, 32, 192},
        {64, 112, 176},
        {192, 48, 112},
        {96, 192, 255},
        {255, 128, 96},
        {96, 255, 176},
        {255, 192, 96},
        {240, 255, 128},
        {192, 144, 255},
        {112, 240, 240},
        {255, 144, 200},
    };
    static gaddr rgb, markers;

    if (table == WIDE_TEAM_MARKER) {
        if (!markers) {
            markers = openrac_guest_static(4 * WIDE_IDENTITY_LIMIT);
            memcpy(G(markers), G(address), 8);
            for (int i = 2; i < WIDE_IDENTITY_LIMIT; i++) {
                const uint8_t* c = colors[i];
                GREF(uint32_t, markers + 4 * i) = 0x80000000u | c[0] | c[1] << 8 | c[2] << 16;
            }
        }
        return markers;
    }

    /* Each component's base is formed separately. All programs align red
     * to a word, so the low two bits select red, green or blue. */
    if (!rgb) {
        rgb = openrac_guest_static(sizeof colors);
        memcpy(G(rgb), colors, sizeof colors);
        memcpy(G(rgb), G(address & ~3u), WIDE_GAME * 3);
    }
    return rgb + (address & 3u);
}

/* An address the game formed into one of the tables, from the game's base: entries 0-7 where the
 * game has them, 8-23 in the port's table. */
uint32_t rac3_mp_wide_address(uint32_t address, int table) {
    /* An unknown table index leaves the address as the game formed it. */
    if (table < 0 || table >= WIDE_TABLE_COUNT) {
        return address;
    }

    if (table == WIDE_PRESENCE_START || table == WIDE_PRESENCE) {
        return wide_slots > WIDE_GAME ? presence_address(address, table) : address;
    }

    if (table >= WIDE_SYNC_START && table <= WIDE_SYNC_TURN) {
        return wide_slots > WIDE_GAME && program_row() >= 0 ? sync_address(address, table)
                                                            : address;
    }

    if (table >= WIDE_PUSH_CREATE && table <= WIDE_PUSH_BANK) {
        return wide_slots > WIDE_GAME && program_row() >= 0 ? push_value(address, table) : address;
    }

    /* func_001970F8 has stored the joining client but has yet to increment
     * the count. On a matched leave the compact list still has the old order. */
    if (table == WIDE_MEMBER_JOIN || table == WIDE_TALKING_LEAVE) {
        if (wide_log()) {
            const int joining = table == WIDE_MEMBER_JOIN;
            const int count = GREF(int, NET_CLIENT_COUNT);
            int pos = joining ? count : -1;

            if (!joining && address < (unsigned)wide_slots) {
                const gaddr entry = wide_base(WIDE_NET_SLOT_BY_CLIENT) + address;

                pos = GREF(uint8_t, rac3_mp_wide_address(entry, WIDE_NET_SLOT_BY_CLIENT));
            }

            rac3_mp_log(
                "[info] rac3: wide %s client=%u position=%d clients=%d\n",
                joining ? "join" : "leave",
                address,
                pos,
                count + (joining ? 1 : -1)
            );
        }
        if (table == WIDE_MEMBER_JOIN) {
            return address;
        }
    }

    if (table >= WIDE_TALKING_READ && table <= WIDE_TALKING_LEAVE) {
        return talking_value(address, table);
    }

    if (table >= WIDE_RELEASE_ORDINAL && table <= WIDE_RELEASE_REPLY) {
        return release_value(address, table);
    }

    /* func_001970F8 appends until the frame tick resets the count. Churn
     * can produce more arrivals than clients. Keep the newest in cell 15. */
    if (table == WIDE_PENDING_INDEX) {
        if (address >= 16 && wide_log()) {
            const gaddr pending = RAC3_MADDR(0x00240290u) + 0x2B0u;

            rac3_mp_log(
                "[warning] rac3: wide drop=pending-client index=%u client=%d\n",
                address,
                GREF(int, pending + 15 * 4)
            );
        }
        return address < 16 ? address : 15;
    }

    /* func_L39_005E16D8 can skip a hero. Continue past holes and stop
     * after drawing widget 0x3000B, before overwriting the next HUD item. */
    static uint32_t radar_label;
    if (table == WIDE_RADAR_LABEL) {
        radar_label = address;
        return address;
    }
    if (table == WIDE_RADAR_NEXT) {
        return radar_label > 0x3000B ? (uint32_t)wide_slots : address;
    }

    if (table >= WIDE_HUD_GROUPS && table <= WIDE_HUD_HEADERS) {
        return wide_slots > WIDE_GAME ? hud_value(address, table) : address;
    }
    if (table == WIDE_TEAM_RGB || table == WIDE_TEAM_MARKER) {
        return wide_slots > WIDE_GAME ? team_colors(address, table) : address;
    }
    if (table == WIDE_TEAM_LABEL) {
        /* func_L39_0066C7D8 also builds labels for hidden FFA headings.
         * The visible FFA victory string uses WINNER_NAME instead. */
        return wide_slots > WIDE_GAME ? address % (4 * WIDE_GAME) : address;
    }

    if (table >= WIDE_DAMAGE_CLEAR && table <= WIDE_DAMAGE_APPLY) {
        return wide_slots > WIDE_GAME && program_row() >= 0 ? damage_address(address, table)
                                                            : address;
    }
    if (table >= WIDE_TEAM_IDS && table <= WIDE_TEAM_RETAIL) {
        return wide_slots > WIDE_GAME ? team_address(address, table) : address;
    }
    if (table == WIDE_REMATCH) {
        return rematch_account(address);
    }
    if (table == WIDE_WINNER_NAME) {
        return winner_name(address);
    }
    if (table == WIDE_DEPARTURE_COUNT) {
        return departure_count(address);
    }

    if (table == WIDE_OWNER_NEXT) {
        return owner_candidate(address);
    }

    if (table >= WIDE_EVENT_LOCAL && table <= WIDE_EVENT_CLIENT_WORD) {
        return event_value(address, table);
    }

    /* Only the temporary comparison operand is folded. The hero keeps its full slot. */
    if (table == WIDE_SLOT_PHASE) {
        return wide_slots > WIDE_GAME ? address & (WIDE_GAME - 1u) : address;
    }

    /* In func_L39_00635270 the row and column have already aliased by the
     * time the byte is accessed. Replace the row pitch before adding the slot. */
    if (table == WIDE_VISIBILITY_ROW) {
        return wide_slots > WIDE_GAME ? address / WIDE_GAME * WIDE_MAX : address;
    }

    if (wide_table[table].where == PROGRAM_ARRAY) {
        return wide_slots > WIDE_GAME && program_row() >= 0 ? wide_extension(table) : address;
    }

    const uint32_t base = wide_base(table);
    const uint32_t stride = wide_table[table].stride;

    /* No base now means the table does not exist here, so the address stays. */
    if (base == 0) {
        return address;
    }

    const uint32_t native = wide_native(table);
    const uint32_t rel = address - base;

    /* An entry the game keeps itself, or one past the port's, is not moved. */
    if (rel < native * stride || rel >= (native + wide_extra(table)) * stride) {
        return address;
    }

    /* The settings' slots 8-23 live in the wide settings object. */
    if (wide_table[table].where == IN_GS) {
        /* The wide object may not exist yet on this console. */
        if (wide_object == 0) {
            /* No OBJECT_GAME_SETTINGS_WIDE yet (a console that has the game's object but not the
             * port's): slots 8-23 go to a table of their own, never into the object's next field. */
            /* The spare table is made once, with the empty slots' marks. */
            if (wide_spare == 0) {
                wide_spare = openrac_guest_static(rac3_mp_wide_object_size());
                rac3_mp_wide_object_clear(wide_spare);
            }

            return wide_spare + wide_object_offset(table) + rel - WIDE_GAME * stride;
        }

        return wide_object + wide_object_offset(table) + rel - WIDE_GAME * stride;
    }

    return wide_extension(table) + rel - native * stride;
}

/* The profile's three sensitivity tables (D_001A58D0, D_001A5930, D_001A5990: [row][slot] tables
 * of three rows of eight words, 0x60 bytes each, one after the other: 0x120 bytes). A slot of 8 to
 * 23 cannot be told from a slot of a later row by the address alone, so the port steps in where the
 * game forms one. Slots 8 and up live in two banks of the port's, each laid out as the game's
 * 0x120 bytes (slots 8-15 in the first, 16-23 in the second): a table's row is 0x20 bytes on in
 * its bank, as in the game's, so code that walks the rows from a slot's first entry stays in the
 * slot's bank. */
#define SENS_TABLES RAC3_MADDR(0x001A58D0u)
#define SENS_BANK 0x120u
#define SENS_BYTES (2 * SENS_BANK)

/* Returns the port's two banks, made on first use. */
static gaddr sens_banks(void) {
    static gaddr ext;

    /* Made on first use, cleared. */
    if (ext == 0) {
        ext = openrac_guest_static(SENS_BYTES);
        memset(G(ext), 0, SENS_BYTES);
    }

    return ext;
}

/* Slot SLOT's word of row ROW in the port's banks, as an offset from the first table's base. */
static uint32_t sens_offset(uint32_t slot, uint32_t row) {
    const uint32_t extra = slot - WIDE_GAME;

    return (uint32_t)(sens_banks() + extra / WIDE_GAME * SENS_BANK + row * 0x20u
                      + extra % WIDE_GAME * 4u - SENS_TABLES);
}

/* The offset of an address the game forms as a table's base + SLOT4 + ROW32 (the slot * 4 and the
 * row * 0x20, summed before the base is added): a rowoff site. Slots 8-23 go to the port's banks,
 * the others are the game's sum. */
uint32_t rac3_mp_wide_rowoff(uint32_t slot4, uint32_t row32) {
    /* Slots 0-7 and past 23, a slot or row not on its boundary, and rows past the three tables are
     * the game's own sum. */
    if (slot4 < WIDE_GAME * 4u || slot4 >= WIDE_MAX * 4u || (slot4 & 3u) != 0 || row32 > 2 * 0x20u
        || (row32 & 0x1Fu) != 0) {
        return slot4 + row32;
    }

    return sens_offset(slot4 / 4u, row32 / 0x20u);
}

/* A slot's first entry (row 0) of one of the three tables, which the game forms as the table's
 * base + slot * 4 and then walks the rows from 0x20 at a time (level 39's 00661988, 00661A40 and
 * 00666518, every map's copy): a rowptr site. Knowing the row is 0, the slot and the table follow
 * from the address; slots 8-23 go to the port's banks. */
uint32_t rac3_mp_wide_rowptr(uint32_t ptr) {
    const uint32_t rel = ptr - SENS_TABLES;

    /* Not a slot's first entry in the three tables: the game's own address. */
    if (rel >= 3 * 0x60u || (rel & 3u) != 0) {
        return ptr;
    }

    const uint32_t table = rel / 0x60u, slot = rel % 0x60u / 4u;

    /* Slots 0-7, and any past 23, stay in the game's own tables. */
    if (slot < WIDE_GAME || slot >= WIDE_MAX) {
        return ptr;
    }

    return SENS_TABLES + table * 0x60u + sens_offset(slot, 0);
}

/* func_L40_004255A0 and func_L40_00431768 add to one attacker byte
 * between the pending-event read and the send. Never extend their frames. */
uint32_t rac3_mp_wide_scratch(uint32_t ptr, uint32_t slot) {
    if (slot < WIDE_GAME) {
        return ptr;
    }
    if (slot < (uint32_t)wide_slots && damage_counts) {
        return damage_counts + slot;
    }
    static gaddr discard;
    if (!discard) {
        discard = openrac_guest_static(1);
    }
    if (wide_log()) {
        rac3_mp_log(
            "[warning] rac3: wide drop=damage-credit overlay=%d slot=%u\n",
            openrac_game_loaded_overlay(),
            slot
        );
    }
    GREF(uint8_t, discard) = 0;
    return discard;
}

/* The port's net-block entries 8-23 cleared as the game clears its own. Playing on offline,
 * func_00196038 skips func_001990D8 while this console is marked kept, so the remote players'
 * table (a local player of slot 8 or up has its NetPlayer there) and the profile's per-slot
 * byte stay. */
static void reset_tables(int offline) {
    memset(release_ordinal, 0, sizeof release_ordinal);
    release_index = release_slot = 0;
    if (wide_spare != 0) {
        rac3_mp_wide_object_clear(wide_spare);
    }

    /* Clear the port's extra entries of each net-block table. */
    for (int t = 0; t < WIDE_TABLE_COUNT; t++) {
        const int kept = offline && (t == WIDE_NET_PLAYERS || t == WIDE_PLY_MODE);

        /* Only made fixed-address tables before the results belong to the net block. */
        if (wide_ext[t] != 0 && wide_table[t].where == AT && t < WIDE_RESULT_NAME && !kept) {
            clear_extension(t);
        }
    }
}

/* A new session. */
void rac3_mp_wide_reset(void) {
    offline_release();
    reset_tables(0);
}

/* func_L39_005FBF18's first half for slots 8 and up: copy the settings' extra slots beside the
 * game's copy of the settings (D_002359E0) and use the copy from now on, so the leave
 * callbacks of the teardown clear the departed players there, as the game's do in its copy. */
void rac3_mp_wide_keep_settings(void) {
    const gaddr from = wide_object != 0 ? wide_object : wide_spare;

    kept_copied = from != 0 && from == kept_object;
    if (wide_slots <= WIDE_GAME || from == 0 || from == kept_object) {
        return;
    }
    if (kept_object == 0) {
        kept_object = openrac_guest_static(rac3_mp_wide_object_size());
    }
    memcpy(G(kept_object), G(from), rac3_mp_wide_object_size());
    wide_object = kept_object;
    kept_copied = 1;
}

/* The teardown of a match that plays on offline (func_L39_005FBF18 around func_00196038). The
 * room's width stays until a program other than level 39 loads or a new room starts: the local
 * heroes of slots 8 and up go on being walked, and their tables stay where the game finds them. */
void rac3_mp_wide_play_offline(void) {
    reset_tables(1);
    if (kept_copied && wide_slots > WIDE_GAME) {
        wide_object = kept_object;
    }
    kept_copied = 0;
    offline_width = wide_slots > WIDE_GAME ? wide_slots : 0;
    if (wide_log()) {
        rac3_mp_log(
            "[info] rac3: wide offline slots=%d settings=%s\n",
            wide_slots,
            wide_object != 0 && wide_object == kept_object ? "kept" : "none"
        );
    }
}

int rac3_mp_wide_offline(void) {
    return offline_width != 0;
}

/* Slot `slot`'s entry of the settings array at `offset` of the settings object's data (+0x000
 * names, +0x0E0 clients, ...), wherever the port keeps it; 0 without a settings object. */
gaddr rac3_mp_wide_settings(uint32_t offset, int slot) {
    /* Look up the settings table by its offset in the object. */
    for (int t = 0; t < WIDE_TABLE_COUNT; t++) {
        /* The table whose offset matches gives the slot's address. */
        if (wide_table[t].where == IN_GS && wide_table[t].base == offset) {
            const uint32_t base = wide_base(t);

            return base == 0
                       ? 0
                       : rac3_mp_wide_address(base + wide_table[t].stride * (uint32_t)slot, t);
        }
    }

    return 0;
}

/* Slot `slot`'s entry of the results' array at `offset` of the results block (+0x000 names, +0x120
 * teams, +0x140 kills and deaths, +0x1B8 suicides, ...), wherever the port keeps it. */
gaddr rac3_mp_wide_results(uint32_t offset, int slot) {
    /* Look up the results table by its offset in the block. */
    for (int t = WIDE_RESULT_NAME; t < WIDE_TABLE_COUNT; t++) {
        /* The table whose address matches gives the slot's entry. */
        if (wide_table[t].base == RESULTS + offset) {
            return rac3_mp_wide_address(
                RESULTS + offset + wide_table[t].stride * (uint32_t)slot, t
            );
        }
    }

    return RESULTS + offset;
}

gaddr rac3_mp_wide_mode(void) {
    const int row = program_row();

    return row < 0 ? 0 : wide_program[row].mode;
}

/* The game-mode struct's array at `offset` (+0x18 kills and deaths, +0x38/+0x48/+0x50 the modes'
 * columns, +0x198 suicides), slots `first` to `first + count - 1`, copied out (`out`) or in. The
 * channel 5 end-of-match message carries slots 0-7 of these; the port's companion the others. */
int rac3_mp_wide_mode_copy(uint32_t offset, int first, int count, uint8_t* bytes, int out) {
    if (!bytes || first < 0 || count < 0 || first > wide_slots || count > wide_slots - first) {
        return 0;
    }

    /* Look up the game-mode table by its offset in the struct. */
    for (int t = 0; t < WIDE_TABLE_COUNT; t++) {
        /* The table whose offset matches is the one copied. */
        if (wide_table[t].where == IN_MODE && wide_table[t].base == offset) {
            const uint32_t base = wide_base(t);
            const uint32_t stride = wide_table[t].stride;

            /* This program has no game-mode struct, so nothing is copied. */
            if (base == 0) {
                return 0;
            }

            /* Copy each slot's entry, wherever the port keeps it. */
            for (int i = 0; i < count; i++) {
                const gaddr at = rac3_mp_wide_address(base + stride * (uint32_t)(first + i), t);

                /* `out` copies from the game's memory into `bytes`, otherwise the other way. */
                if (out) {
                    memcpy(bytes + stride * (uint32_t)i, G(at), stride);
                } else {
                    memcpy(G(at), bytes + stride * (uint32_t)i, stride);
                }
            }

            return (int)stride * count;
        }
    }

    return 0;
}

/* ---- The end of a match (L39_00670D90's copy in each map) ---- */

/* The end routine fills the results block for the game's eight slots only: names from the
 * settings, the player's flag and team, and from the game-mode struct the scores and the mode's
 * columns, and decides the winner (+0x1A8). The wrap runs after it and does the same for slots 8 and
 * up, from the port's tables, then decides the winner again over every slot. */
#define RES_FLAG 0x100u
#define RES_TEAM 0x120u
#define RES_SCORE 0x140u
#define RES_SUICIDES 0x1B8u
#define RES_WINNER 0x1A8u
#define RES_NAME_BYTES 0x20u /* a results name: 31 characters and the end */
#define NAME_COPY_BYTES 15   /* a settings name's characters: the game's strcpy of a 16-byte name */
#define MODE_ENTRY_MAX 0x24u /* the widest entry of a game-mode array (the per-weapon counts) */
#define RES_GAME_TYPE 0x80Cu
#define PLAYER_LOCAL 0x1A14u   /* a byte: this console's player */
#define PLAYER_PROFILE 0x2534u /* the word the local player's profile reset takes */
#define PLAYER_TEAM 0x2548u

/* The game-mode struct's arrays the end copies into the results, and the results' array of each
 * (offset in the mode, offset in the results, bytes an entry). The first five are also what the
 * channel 5 end message carries for slots 0-7; the port's relay message carries the others'. */
static const struct {
    uint32_t mode, result, bytes;
    int sent;
} wide_end_array[] = {
    {0x018u, 0x140u, 4, 1},
    {0x198u, 0x1B8u, 2, 1},
    {0x038u, 0x160u, 1, 1},
    {0x048u, 0x170u, 1, 1},
    {0x050u, 0x178u, 1, 1},
    {0x040u, 0x168u, 1, 0},
    {0x058u, 0x180u, 4, 0},
    {0x078u, 0x1C8u, 0x24, 0},
};

#define WIDE_END_ARRAYS (sizeof wide_end_array / sizeof wide_end_array[0])

/* The players' slot `slot` struct (0: none). */
gaddr rac3_mp_wide_player(int slot) {
    if (slot < 0 || slot >= wide_slots) {
        return 0;
    }
    const uint32_t base = wide_base(WIDE_MAP_PLAYERS);

    return base == 0
               ? 0
               : GREF(gaddr, rac3_mp_wide_address(base + 4u * (uint32_t)slot, WIDE_MAP_PLAYERS));
}

/* Returns settings slot `slot`'s hero struct in the program loaded now (0: none, or no such slot;
 * test-only readers such as mp_probe.c). */
gaddr rac3_mp_wide_hero(int slot) {
    return rac3_mp_wide_player(slot);
}

/* Returns settings slot `slot`'s NetPlayer (D_0022F3D0's entry, the port's table past 8; 0: none). */
gaddr rac3_mp_wide_net_player(int slot) {
    const uint32_t base = wide_base(WIDE_NET_PLAYERS);

    return base == 0 || slot < 0 || slot >= wide_slots
               ? 0
               : rac3_mp_wide_address(
                     base + wide_table[WIDE_NET_PLAYERS].stride * (uint32_t)slot, WIDE_NET_PLAYERS
                 );
}

/* The bytes the end message carries for slots 8 to slots-1 (at most 24 - 8 slots of each array
 * the game's own message has: scores 4, suicides 2, three columns of 1). */
int rac3_mp_wide_end_pack(uint8_t* out, int capacity) {
    /* A room of 8 has nothing past the game's own message. */
    if (wide_slots <= WIDE_GAME) {
        return 0;
    }

    const int count = wide_slots - WIDE_GAME;
    int n = 0;

    /* Pack each array the end message carries, in table order. */
    for (size_t a = 0; a < WIDE_END_ARRAYS; a++) {
        /* Arrays the game's message does not carry are left out. */
        if (!wide_end_array[a].sent) {
            continue;
        }

        /* A buffer too small, or a program with no game-mode struct, sends nothing. */
        if (n + (int)wide_end_array[a].bytes * count > capacity
            || rac3_mp_wide_mode_copy(wide_end_array[a].mode, WIDE_GAME, count, out + n, 1) == 0) {
            return 0;
        }

        n += (int)wide_end_array[a].bytes * count;
    }

    return n;
}

/* The same, received: the room's width first (a console with another width ignores it). */
void rac3_mp_wide_end_unpack(const uint8_t* in, int length) {
    /* A room of 8 has nothing past the game's own message. */
    if (wide_slots <= WIDE_GAME) {
        return;
    }

    const int count = wide_slots - WIDE_GAME;
    int n = 0;

    /* Reject a mismatched companion before the first mode array changes. */
    int expected = 0;
    for (size_t a = 0; a < WIDE_END_ARRAYS; a++) {
        if (wide_end_array[a].sent) {
            expected += (int)wide_end_array[a].bytes * count;
        }
    }
    if (!in || length != expected || program_row() <= 0) {
        if (wide_log()) {
            rac3_mp_log(
                "[warning] rac3: wide drop=end overlay=%d slots=%d bytes=%d expected=%d\n",
                wide_overlay,
                wide_slots,
                length,
                expected
            );
        }
        return;
    }

    /* Unpack the arrays in the order the host packed them. */
    for (size_t a = 0; a < WIDE_END_ARRAYS; a++) {
        /* Arrays the game's message does not carry are not in the bytes. */
        if (!wide_end_array[a].sent) {
            continue;
        }

        uint8_t copy[WIDE_EXTRA * 4];

        memcpy(copy, in + n, (size_t)wide_end_array[a].bytes * (size_t)count);
        rac3_mp_wide_mode_copy(wide_end_array[a].mode, WIDE_GAME, count, copy, 0);
        n += (int)wide_end_array[a].bytes * count;
    }
}

/* The winner of a deathmatch, over every slot (L39_00670D90's choice, which sees eight). Teams:
 * the team with the most kills less suicides, fewer deaths on a tie, a tie of both none (-1);
 * else the same for the players, the winner being the best one's team. */
static int wide_winner(int teams) {
    int best_index = -1, best1 = -1, best2 = -1, tie = 0;

    /* Score each team (0-7), or each slot when the mode has no teams. */
    for (int t = 0; t < (teams ? 8 : wide_slots); t++) {
        int sum1 = 0, sum2 = 0, any = 0;

        /* Sum the slots of team `t`, or slot `t` alone. */
        for (int j = teams ? 0 : t; j < (teams ? wide_slots : t + 1); j++) {
            const gaddr client = rac3_mp_wide_settings(SETTINGS_CLIENT, j);

            /* An empty slot scores nothing. */
            if (client == 0 || GREF(int16_t, client) == -1) {
                continue;
            }

            /* In team play only the members of team `t` count. */
            if (teams && GREF(int16_t, rac3_mp_wide_settings(SETTINGS_TEAM, j)) != t) {
                continue;
            }

            const gaddr score = rac3_mp_wide_results(RES_SCORE, j);

            sum1 += GREF(uint16_t, score) - GREF(int16_t, rac3_mp_wide_results(RES_SUICIDES, j));
            sum2 += GREF(uint16_t, score + 2u);
            any = 1;
        }

        /* An empty slot is not a candidate for the winner. */
        if (!teams && !any) {
            continue;
        }

        /* A better score takes the lead and clears any tie. */
        if (best1 < sum1 || (sum1 == best1 && sum2 < best2)) {
            best1 = sum1;
            best2 = sum2;
            best_index = t;
            tie = 0;
        } else if (sum1 == best1 && sum2 == best2) {
            /* An equal score is a tie unless a later one beats both. */
            tie = 1;
        }
    }

    /* A tie, or no candidate at all, names no winner. */
    if (tie || best_index < 0) {
        return -1;
    }

    return teams ? best_index : GREF(int32_t, rac3_mp_wide_results(RES_TEAM, best_index));
}

/* Rebuild the complete per-team snapshot in slot order, including the low
 * slots. Leave the game's eight-member telemetry view within its bounds. */
static void capture_teams(void) {
    if (!result_teams) {
        result_teams = openrac_guest_static(WIDE_MAX * TEAM_BYTES);
    }
    memset(G(result_teams), 0, WIDE_MAX * TEAM_BYTES);
    for (int i = 0; i < wide_slots; i++) {
        const gaddr player = rac3_mp_wide_player(i);
        if (!player) {
            continue;
        }
        const uint32_t team = GREF(uint32_t, player + PLAYER_TEAM);
        if (team >= (uint32_t)wide_slots) {
            if (wide_log()) {
                rac3_mp_log("[warning] rac3: wide drop=result-team slot=%d team=%u\n", i, team);
            }
            continue;
        }

        const gaddr record = RESULTS + RES_TEAMS + team * RES_TEAM_BYTES;
        const gaddr count = team_address(record + RES_TEAM_COUNT, WIDE_TEAM_STATS);
        const uint32_t offset = 4 * GREF(uint32_t, count)++;
        const gaddr entry = record + offset;
        GREF(int, team_address(entry, WIDE_TEAM_IDS)) = i;
        GREF(float, team_address(entry + 0x20, WIDE_TEAM_A)) =
            GREF(float, rac3_mp_wide_settings(SETTINGS_VALUE_A, i));
        GREF(float, team_address(entry + 0x40, WIDE_TEAM_B)) =
            GREF(float, rac3_mp_wide_settings(SETTINGS_VALUE_B, i));
    }
}

void rac3_mp_wide_end_results(int reason, int (*profile_reset)(int)) {
    const gaddr gs = GREF(gaddr, GS_POINTER);

    /* A room of 8, or no settings object, leaves the game's results as they are. */
    if (wide_slots <= WIDE_GAME || gs == 0) {
        return;
    }

    if (wide_log()) {
        rac3_mp_log(
            "[info] rac3: wide results overlay=%d reason=%d slots=%d\n",
            wide_overlay,
            reason,
            wide_slots
        );
    }

    /* Fill the results of slots 8 and up as the game fills its own eight. */
    for (int i = WIDE_GAME; i < wide_slots; i++) {
        const gaddr name = rac3_mp_wide_results(0x000u, i);
        const gaddr from = rac3_mp_wide_settings(SETTINGS_NAME, i);

        memset(G(name), 0, RES_NAME_BYTES);

        /* An empty slot keeps an empty name. */
        if (GREF(uint8_t, from) != 0) {
            memcpy(G(name), G(from), NAME_COPY_BYTES);
        }

        GREF(int32_t, rac3_mp_wide_results(RES_FLAG, i)) = 0;
        const gaddr player = rac3_mp_wide_player(i);

        /* The flag, team and team record come from the slot's player struct, when it has one. */
        if (player != 0) {
            const int32_t team = GREF(int32_t, player + PLAYER_TEAM);

            /* This console's own player is flagged, and its profile reset runs as the game's. */
            if (GREF(uint8_t, player + PLAYER_LOCAL) != 0) {
                GREF(int32_t, rac3_mp_wide_results(RES_FLAG, i)) = 1;
                profile_reset(GREF(int32_t, player + PLAYER_PROFILE));
            }

            GREF(int32_t, rac3_mp_wide_results(RES_TEAM, i)) = team;
        }

        /* Copy each game-mode array's entry of this slot into the results. */
        for (size_t a = 0; a < WIDE_END_ARRAYS; a++) {
            uint8_t bytes[MODE_ENTRY_MAX];

            rac3_mp_wide_mode_copy(wide_end_array[a].mode, i, 1, bytes, 1);
            memcpy(
                G(rac3_mp_wide_results(wide_end_array[a].result, i)), bytes, wide_end_array[a].bytes
            );
        }
    }

    capture_teams();

    /* Deathmatch (type 2) ends 1 and 5 name the winner from the scores: over every slot now. */
    if ((reason == 1 || reason == 5) && GREF(int32_t, RESULTS + RES_GAME_TYPE) == 2) {
        GREF(int32_t, RESULTS + RES_WINNER) =
            wide_winner(GREF(int8_t, gs + SETTINGS_TEAM_PLAY) != 0);
    }
}
