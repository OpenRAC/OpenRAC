/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * In-game invitations and Quick Match. The game thread owns these snapshots.
 */
#ifndef OPENRAC_RAC3_MP_MATCH_H
#define OPENRAC_RAC3_MP_MATCH_H

#include <stdint.h>

typedef struct {
    int32_t session;
    uint64_t account;
    char name[33], key[65], game[8];
    int friend_here;
} mp_peer;

typedef struct {
    uint64_t id;
    mp_peer from;
    int seconds_left, players, capacity;
    char map[32], mode[16], seats[16];
} mp_invitation;

enum mp_match_step {
    MP_MATCH_IDLE,
    MP_MATCH_SEARCH,
    MP_MATCH_JOIN,
    MP_MATCH_CREATE,
    MP_MATCH_READY,
    MP_MATCH_CANCELLED,
    MP_MATCH_FAILED,
    MP_MATCH_NONE /* mp_quick_find found no game to join */
};

typedef struct {
    enum mp_match_step step;
    int32_t world;
    int checked, eligible;
} mp_match_progress;

/* Asks for the way into the room of the player whose ticket this bot has. Returns 0 when it cannot
 * now. */
int mp_match_follow_ticket(void);

/* Ask for one page of up to 64 players. Pass zero first, then the last session. */
int mp_peers_ask(int32_t after);
/* A nonempty game code marks a joinable game. More is true if another page exists. */
const mp_peer* mp_peers(int* count, int* more);
/* Send a one-minute invitation to this game. */
int mp_invite(int32_t session);
/* Read the last send result, zero pending, one sent or minus one unavailable. */
int mp_invite_status(void);
/* Read unexpired invitations, newest last. */
const mp_invitation* mp_inbox(int* count);
/* Accept from the lobby, or decline from any room. */
int mp_invite_answer(uint64_t id, int accept);
/* Join a friend's open game. Only the server can confirm it still has room. */
int mp_friend_join(int32_t session);
/* Start a fresh search. Pass -1 for any mode, 0 Siege, 1 CTF or 2 Deathmatch. */
int mp_quick_start(int mode);
/* The same search, but no game is made when none can be joined: it ends at MP_MATCH_NONE. */
int mp_quick_find(int mode);
/* Return search or invitation progress and the Medius world to join when ready. */
mp_match_progress mp_match_state(void);
/* Cancel a pending search, join or create before the party is committed. */
void mp_match_cancel(void);

#endif
