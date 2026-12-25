/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The list of servers: the hub's, and the player's own.
 */
#ifndef OPENRAC_RAC3_MP_SERVERS_H
#define OPENRAC_RAC3_MP_SERVERS_H

#include <stdint.h>

typedef struct {
    int index;   /* in lobby.regions */
    int hub;     /* the hub lists it */
    int added;   /* only this player has it, by its address */
    int live;    /* it answers, or the hub says so */
    int pending; /* being asked */
    int port, capacity, players, games, modes, voice, ranked, locked, admins;
    int friends_here, ping_ms;
    char name[64], region[64], host[254], description[193];
} mp_server_row;

/* Read the list, a row for each lobby region in its order. */
const mp_server_row* mp_servers(int* count);
/* Ask the player's own servers for their status. Repeated calls within five seconds coalesce. */
void mp_servers_refresh(void);

/* Why a server could not be added. */
enum {
    SERVER_BAD_ADDRESS = -1,
    SERVER_LIST_FULL = -2
};

/* Add the server at `text`, "host", "host:port" or "[v6]:port". Return its row or a reason. */
int mp_servers_add(const char* text);
/* Return the row of the server at `text`, -1 when none is there. */
int mp_servers_find(const char* text);
/* Forget a server the player added, and what was accepted there. */
void mp_servers_remove(int index);
/* Record a shared friend location for one minute. An empty host clears it immediately. */
void mp_server_presence(uint64_t account, const char* host, int port);

#endif
