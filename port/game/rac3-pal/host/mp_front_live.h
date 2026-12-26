/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The online front end on a real server: what its parts share. mp_front_state.c fills what the
 * screens show, mp_front_create.c holds the game being made, and mp_front_drive.c carries out what
 * the player chooses. Everything runs on the game's thread. */
#ifndef OPENRAC_RAC3_MP_FRONT_LIVE_H
#define OPENRAC_RAC3_MP_FRONT_LIVE_H

#include <stddef.h>

#include "mpui/front/contract.h"
#include "openrac/guest.h"

/* The game's modes and maps, by its own numbers. */
enum {
    FRONT_SIEGE,
    FRONT_CTF,
    FRONT_DEATHMATCH,
    FRONT_MODES
};

#define FRONT_MAPS 10
/* The level of the first map. */
#define FRONT_FIRST_LEVEL 40

/* A player by every name they have: any may be missing (0 or ""). */
typedef struct front_player {
    uint64_t key; /* how the front end names them */
    int32_t session;
    uint64_t account;
    char hex[65]; /* the player key */
    char name[33];
} front_player;

/* mp_front_state.c */

/* Fills `state` for this frame. Returns 0 while the front end has nothing to show: outside the
 * online menus, before the login and in local play. */
int rac3_front_live(openrac_front_state* state);

/* Returns the player the front end names `key`, NULL when nobody shown lately had it. */
const front_player* rac3_front_player(uint64_t key);

/* Returns the index of the server (mp_servers) or the world of the game the front end names `key`;
 * -1 and 0 when it is gone. */
int rac3_front_server(uint64_t key);
int32_t rac3_front_world(uint64_t key);

/* Returns the name of a map (0 to 9) or a mode in the game's language, "" past the last. */
const char* rac3_front_map_name(int map);

/* Writes the name of map `map` (0 to 9), or of the server's own map `custom` over it, to `out`. A
 * number the server does not offer is left out. */
void rac3_front_write_map_name(char* out, size_t size, int map, int custom);
const char* rac3_front_mode_name(int mode, int teams);

/* Writes the game's text number `id` to `out` in UTF-8. */
void rac3_front_text(char* out, size_t size, int id);

/* A game's rules, as the line about them needs them. */
typedef struct front_rules {
    unsigned weapons; /* a bit for each of the eight the game has */
    int vehicles, deathmatch, ammo, armed, boots;
} front_rules;

/* Writes `rules` in a few words: "All weapons, vehicles on". */
void rac3_front_describe_rules(char* out, size_t size, const front_rules* rules);

/* Copies `text` to `out`, cut between characters. */
void rac3_front_copy(char* out, size_t size, const char* text);

/* Lists the filters of FIND GAME. */
void rac3_front_fill_filters(openrac_front_state* state);

/* Steps one of the list's own filters (mp_front_state.c keeps the map and the friends ones), or
 * clears every filter with `id` 0. */
void rac3_front_filter(int id, int by);

/* Shows the map of the game `key` beside the list. */
void rac3_front_show_game(uint64_t key);

/* mp_front_create.c */

/* Lists the options of the game being made. */
void rac3_front_fill_create(openrac_front_state* state);

/* Steps an option, or writes a text one. */
void rac3_front_create_step(int id, int by);
void rac3_front_create_text(int id, const char* text);

/* Returns how many players on this console the player asked for, 1 or 2. */
int rac3_front_seats(void);

/* Changes it to the other number, unless a game is on the way: the server has been told how many
 * come. */
void rac3_front_seats_step(void);

/* Hosts the game and enters its room: draws frames until the server answers. Returns 1 when in. */
int rac3_front_create(void);

/* The same in local play: writes the game to the disc's Local Create Game, whose object is `screen`,
 * for its own Circle to take. */
void rac3_front_create_local(gaddr screen);

/* Fills the time limit and the rules of the game just made. */
void rac3_front_describe_new(openrac_front_match* match);

/* mp_front_drive.c */

/* Fills the message, the invitation and what waits. */
void rac3_front_fill_messages(openrac_front_state* state);

/* Returns 1 while the player waits for a server or a game. */
int rac3_front_waits(void);

/* Shows the message `text` (English, shown in the game's language) with one button. */
void rac3_front_tell(const char* title, const char* text);

/* Keeps a command for the next manager update; what cannot wait for one is done at once. */
void rac3_front_command(const openrac_front_command* command);

/* The front end is up or has gone. */
void rac3_front_opened(int shown);

#endif
