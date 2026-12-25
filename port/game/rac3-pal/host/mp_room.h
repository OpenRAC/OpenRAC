/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's online room, owned by the port (mp_room.c): who is in the room,
 * each player's name, clan, team, skin and READY, the host's START and its countdown, and the
 * match's results. mp_net.c drives it with the server's party packets and the port's relay
 * messages; the front end shows it; at START it writes what the map and the match read into the
 * game's settings object (port/game/rac3-pal/docs/MP_ROOMS.md, section 3). */
#ifndef OPENRAC_RAC3_MP_ROOM_H
#define OPENRAC_RAC3_MP_ROOM_H

#include <stdint.h>

#include "openrac/guest.h"

/* Storage shared with the native scoreboard. The wire extension also keeps
 * its original 24-row layout. This is independent of online admission. */
#define RAC3_ROOM_MAX 24
/* Deployment ceiling. A PAL test build can opt into 16. The disc, server
 * and optional test setting can only reduce the number admitted. */
#ifndef RAC3_ROOM_LIMIT
#define RAC3_ROOM_LIMIT 8
#endif
#define RAC3_ROOM_NAME 16 /* a name as the game keeps it: 15 characters and the end */
#define RAC3_ROOM_CLAN 8  /* a clan tag: the game prints 4 */

/* One player of the room, by DME client index (the server's stable slot, not a settings slot: a
 * console with two local players holds two settings slots under one client). */
typedef struct {
    int present; /* in the party */
    /* The member's session on the server. */
    int32_t session;
    /* The player's name, as the game keeps it. */
    char name[RAC3_ROOM_NAME];
    /* The player's clan tag. */
    char clan[RAC3_ROOM_CLAN];
    /* The player's team (from 0) and skin, its own choices. */
    int16_t team, skin;
    /* 1 while the player is READY. */
    uint8_t ready;
} rac3_room_player;

/* The room's phase, as every console sees it. */
enum {
    RAC3_ROOM_NONE,     /* not in a room */
    RAC3_ROOM_STAGING,  /* the staging screen: joins, READY, team and skin */
    RAC3_ROOM_STARTING, /* START pressed: the game's countdown to the map */
    RAC3_ROOM_MATCH,    /* the map runs */
    RAC3_ROOM_RESULTS   /* back at level 39's results screen */
};

/* ---- Driven by mp_net.c ---- */

/* The local console has a stable client index in the current party. */
int rac3_room_active(void);
/* The party's members changed (PARTY_INFO, JOINED, LEFT, SLOTS, HOST_CHANGED, END). */
void rac3_room_members_changed(void);
/* Reconcile the START sentinel after the server elects a new host. */
void rac3_room_host_changed(int locked);
/* A relay message of the room's (RELAY_ROOM_STATE, RELAY_ROOM_REQUEST) from session `from`. */
void rac3_room_receive(int kind, int32_t from, const uint8_t* bytes, int length);
/* Once a DME update, before the objects' changes go out: the room's writes into the settings. */
void rac3_room_frame(void);

/* ---- The players' own choices (mp_front_drive.c, mp_ui.c) ---- */

/* Returns 1 when everyone on this console is ready. */
int rac3_room_ready_here(void);
/* Makes everyone on this console ready, or nobody where all were: the menus have one READY for both
 * players of a split screen. Returns 1 when the room took it. */
int rac3_room_toggle_ready(void);
/* Changes the team or the skin of this console's player `local` (0 the first), as its slot update
 * on channel 17 would. */
void rac3_room_team_local(int local, int team);
void rac3_room_skin_local(int local, int skin);
/* The host's START: 1 when every joiner is ready (the settings are written for the match, the
 * game's own START runs next), 0 when it is refused. */
int rac3_room_start(void);

/* Returns 1 between a match's end and the room's return to staging. */
int rac3_room_after_match(void);
/* After a match: opens the room again for everyone, or asks its host to. Returns 1 when it is open
 * and this console can go to the staging screen; call it again until then. */
int rac3_room_reopen(void);

/* ---- What the screens show (mp_front_state.c) ---- */

/* Returns the room's phase (RAC3_ROOM_NONE when there is no room). */
int rac3_room_phase(void);
/* Returns the room capacity the server granted. */
int rac3_room_width(void);
/* Returns how many settings slots hold a player (a console with two local players counts two). */
int rac3_room_count(void);
/* Returns how many filled slots are ready, everyone on the host's console counted. */
int rac3_room_ready_count(void);
/* Returns 1 when this console hosts the room. */
int rac3_room_is_host(void);
/* Returns 1 when the mode plays in teams. */
int rac3_room_team_play(void);
/* The seconds left of the START countdown, -1 when none runs. */
int rac3_room_countdown(void);
/* Returns the DME client that holds settings slot `slot`, -1 when the slot is empty. */
int rac3_room_slot_client(int slot);
/* Returns which of its console's players slot `slot` is, 0 the first or 1 the second; 0 when the
 * slot is empty. */
int rac3_room_slot_local(int slot);
/* The player in a specific GameSettings slot, including a console's guest. */
const rac3_room_player* rac3_room_player_at(int slot);
/* Returns the primary player of client `client`, NULL when there is none. */
const rac3_room_player* rac3_room_player_of(int client);
/* This console's DME client, -1 outside a room. */
int rac3_room_my_client(void);
/* The lobby opened its results screen: the room's match has ended if its map left any results. */
void rac3_room_results_open(void);

/* ---- The game's staging helpers, answered from the room (mp/libraries.tsv) ---- */

/* Returns the staging row (among the filled slots, in slot order) of this console's `n`-th slot,
 * counted from 0, -1 when it has fewer. */
int rac3_room_my_row(int n);
/* Returns the settings slot of staging row `row`, -1 when the room has fewer rows. */
int rac3_room_row_slot(int row);

#endif /* OPENRAC_RAC3_MP_ROOM_H */
