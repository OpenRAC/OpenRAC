/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Public server browser. Only favourites from the approved catalog may be probed.
 */
#ifndef OPENRAC_RAC3_MP_SERVERS_H
#define OPENRAC_RAC3_MP_SERVERS_H

#include <stdint.h>

typedef struct {
    int index, favourite, listed, live, pending, details;
    int port, capacity, players, games, modes, voice, ranked, locked, admins;
    int friends_here, ping_ms;
    char name[64], region[64], host[254], description[193];
} mp_server_row;

/* Read hub rows and unlisted favourites. Index is the lobby region or -1 for catalog-only rows. */
const mp_server_row* mp_servers(int* count);
/* Ask for fresh TLS status on unlisted favourites. Repeated calls within five seconds coalesce. */
void mp_servers_refresh(void);
/* Stop pending probes. An active request may finish without changing the list. */
void mp_servers_cancel(void);
/* Record a shared friend location for one minute. An empty host clears it immediately. */
void mp_server_presence(uint64_t account, const char* host, int port);

#endif
