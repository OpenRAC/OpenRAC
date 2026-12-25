/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The list of servers: the hub's, and the player's own, which are asked for their status here.
 */
#include "mp_servers.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp_known.h"
#include "mp_match.h"
#include "mp_net_internal.h"
#include "mp_rooms.h"
#include "mp_status.h"
#include "openrac/game_host.h"

/* The port of a game server whose address names none. */
#define SERVER_PORT 7770
#define HOST_CHARACTERS "0123456789abcdefghijklmnopqrstuvwxyz.:-_"
/* The list is not asked for more often than this. */
#define REFRESH_MS 5000

/* The player's own servers by their ids: the one being asked and those still to ask. */
static struct {
    mp_status_job* job;
    int32_t asked, queue[NET_CITIES];
    int queued;
    int64_t refreshed;
} browser;

static struct {
    uint64_t account;
    int64_t until;
    int port;
    char host[254];
} presence[32];

static int valid_label(const char* s) {
    for (; *s; ++s) {
        if ((unsigned char)*s < 32 || *s == 127) {
            return 0;
        }
    }
    return 1;
}

/* Both original count-only packets and extended WATCH updates are valid. */
int mp_server_details(net_city* city, reader r) {
    if (!r.n) {
        return 1;
    }
    if (r.n < 4) {
        return 0;
    }
    city->games = mp_net_rd_i32(&r);
    if (city->games < 0 || !r.n) {
        return city->games >= 0;
    }
    if (!mp_net_field(&r, city->description, sizeof city->description)
        || !valid_label(city->description) || r.n != 10) {
        return 0;
    }
    city->capacity = mp_net_rd_i32(&r);
    city->modes = mp_net_rd_u8(&r);
    city->flags = mp_net_rd_u8(&r);
    city->admins = mp_net_rd_i32(&r);
    return city->capacity > 0 && city->capacity <= 65535 && city->modes && city->modes <= 7
           && city->flags <= 7 && city->admins >= 0 && city->admins <= 65535;
}

/* Reads a server's answer into its row of the list. */
static int status_reply(net_city* city, reader r) {
    if (r.n < 2 || mp_net_rd_u8(&r) != PACKET_STATUS || mp_net_rd_u8(&r) != STATUS_BROWSER
        || !mp_net_field(&r, city->server, sizeof city->server) || !valid_label(city->server)
        || !mp_net_field(&r, city->name, sizeof city->name) || !city->name[0]
        || !valid_label(city->name) || r.n < 20) {
        return 0;
    }
    city->players = mp_net_rd_i32(&r);
    return city->players >= 0 && mp_server_details(city, r) && city->capacity > 0;
}

static int city_of(int32_t id) {
    for (int i = 0; i < lobby.regions_count; ++i) {
        if (lobby.regions[i].id == id) {
            return i;
        }
    }
    return -1;
}

/* The hub's rows change by themselves; the player's own servers are asked one after another. */
void mp_servers_tick(void) {
    if (browser.job != NULL) {
        if (!mp_status_done(browser.job)) {
            return;
        }

        /* The list may have changed since the question. */
        const int at = city_of(browser.asked);

        if (at >= 0 && mp_net_city_own(&lobby.regions[at])) {
            net_city answer = lobby.regions[at];

            if (status_reply(&answer, (reader){browser.job->reply, (size_t)browser.job->size})) {
                answer.live = 1;
                answer.ping = browser.job->ping;
                lobby.regions[at] = answer;
            } else {
                lobby.regions[at].live = 0;
            }
        }

        mp_status_drop(browser.job);
        browser.job = NULL;
        browser.asked = 0;
    }

    while (browser.queued) {
        int32_t id = 0;

        for (int i = 0; i < NET_CITIES && !id; ++i) {
            id = browser.queue[i];
            browser.queue[i] = 0;
        }

        if (!id) {
            browser.queued = 0;
            return;
        }

        const int at = city_of(id);

        if (at >= 0) {
            const net_city* city = &lobby.regions[at];

            browser.job = mp_status_ask(mp_net_city_host(city), city->port, "", STATUS_BROWSER);
            browser.asked = browser.job != NULL ? id : 0;
            return;
        }
    }
}

void mp_servers_refresh(void) {
    const int64_t now = mp_net_host_ms();

    /* The server that took the login has no list: the player's own is all there is. */
    if (net_login.direct && !lobby.regions_count) {
        mp_net_own_cities(1);
        net_login.region = net_login.picked = mp_net_city_at(net_login.host, atoi(net_login.port));
    }

    if (browser.refreshed && now - browser.refreshed < REFRESH_MS) {
        return;
    }
    browser.refreshed = now;
    mp_room_refresh();
    mp_peers_ask(0);
    memset(browser.queue, 0, sizeof browser.queue);

    for (int i = 0; i < lobby.regions_count; ++i) {
        const net_city* city = &lobby.regions[i];

        if (mp_net_city_own(city) && city->id != browser.asked) {
            browser.queue[i] = city->id;
            browser.queued = 1;
        }
    }
    mp_servers_tick();
}

/* Reads an address as people write it, spaces around it and all. Returns the port, 0 for one that
 * names no server. */
static int read_address(const char* text, char host[254]) {
    char line[256], port[16];
    const char* from = text + strspn(text, " ");
    size_t length = strlen(from);

    while (length > 0 && from[length - 1] == ' ') {
        --length;
    }

    if (length == 0 || length >= sizeof line) {
        return 0;
    }

    /* One spelling of a name is one server. */
    for (size_t i = 0; i < length; ++i) {
        const char c = from[i];

        line[i] = (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    }

    line[length] = 0;
    snprintf(port, sizeof port, "%d", SERVER_PORT);

    if (!mp_net_split_address(line, host, 254, port, sizeof port)
        || strspn(host, HOST_CHARACTERS) != strlen(host)) {
        return 0;
    }

    return atoi(port);
}

int mp_servers_find(const char* text) {
    char host[254];
    const int port = read_address(text, host);

    return port ? mp_net_city_at(host, port) : -1;
}

int mp_servers_add(const char* text) {
    char host[254];
    const int number = read_address(text, host);

    if (!number) {
        return SERVER_BAD_ADDRESS;
    }

    const int before = mp_net_city_at(host, number);

    if ((before < 0 && lobby.regions_count == NET_CITIES) || !mp_known_add(host, number)) {
        return SERVER_LIST_FULL;
    }

    mp_net_own_cities(0);
    browser.refreshed = 0;
    mp_servers_refresh();

    return mp_net_city_at(host, number);
}

void mp_servers_remove(int index) {
    if (index < 0 || index >= lobby.regions_count) {
        return;
    }

    const net_city* city = &lobby.regions[index];

    mp_known_remove(mp_net_city_host(city), city->port);

    /* One the hub lists too stays, without the player's mark. */
    if (mp_net_city_own(city)) {
        mp_net_remove_city(index);
    }
}

void mp_servers_close(void) {
    mp_status_drop(browser.job);
    memset(&browser, 0, sizeof browser);
    memset(presence, 0, sizeof presence);
}

void mp_server_presence(uint64_t account, const char* host, int port) {
    if (!account || !host || strlen(host) >= sizeof presence[0].host
        || (*host && (port <= 0 || port > 65535))) {
        return;
    }
    const int64_t now = mp_net_host_ms();
    int empty = -1;
    for (int i = 0; i < 32; ++i) {
        if (presence[i].account == account) {
            empty = i;
            break;
        }
        if (presence[i].until <= now) {
            empty = i;
        }
    }
    if (empty >= 0) {
        presence[empty].account = account;
        presence[empty].port = port;
        presence[empty].until = *host ? now + 60000 : 0;
        snprintf(presence[empty].host, sizeof presence[empty].host, "%s", host);
    }
}

/* Remember only confirmed friends seen on the current server. Guest ids never count. */
void mp_server_seen(uint64_t account) {
    const int region = net_login.region;
    if (region >= 0 && region < lobby.regions_count && mp_room_friend(account)) {
        const net_city* city = lobby.regions + region;

        mp_server_presence(account, mp_net_city_host(city), city->port);
    }
}

static int waits(int32_t id) {
    for (int i = 0; i < NET_CITIES; ++i) {
        if (browser.queue[i] == id) {
            return 1;
        }
    }

    return browser.asked == id;
}

static mp_server_row browser_row(const net_city* city, int index) {
    const char* host = mp_net_city_host(city);
    const int own = mp_net_city_own(city);

    mp_server_row row =
        {.index = index,
         .hub = !own,
         .added = own && mp_known_added(host, city->port),
         .live = !own || city->live,
         .pending = own && waits(city->id),
         .port = city->port,
         .capacity = city->capacity,
         .players = city->players,
         .games = city->live ? city->games : -1,
         .modes = city->modes,
         .admins = city->admins,
         .voice = !!(city->flags & 1),
         .ranked = !!(city->flags & 2),
         .locked = !!(city->flags & 4),
         .ping_ms = city->live ? city->ping : -1};
    snprintf(row.host, sizeof row.host, "%s", host);
    snprintf(row.region, sizeof row.region, "%s", mp_net_city_region(city));
    mp_net_server_name(host, city->port, city->server, row.name);
    snprintf(row.description, sizeof row.description, "%s", city->description);
    const int64_t now = mp_net_host_ms();
    for (int i = 0; i < 32; ++i) {
        row.friends_here += presence[i].until > now && presence[i].port == row.port
                            && !strcmp(presence[i].host, row.host)
                            && mp_room_friend(presence[i].account)
                            && !mp_contacts_blocked(0, presence[i].account);
    }

    if (!row.friends_here && (net_login.region != index || srv.login != LOGIN_READY)) {
        row.friends_here = -1;
    }
    return row;
}

const mp_server_row* mp_servers(int* count) {
    static mp_server_row rows[NET_CITIES];

    mp_servers_tick();
    if (srv.login == LOGIN_READY) {
        for (int i = 0; i < openrac_online.count; ++i) {
            mp_server_seen(openrac_online.members[i].account);
        }
    }

    for (int i = 0; i < lobby.regions_count; ++i) {
        rows[i] = browser_row(lobby.regions + i, i);
    }

    *count = lobby.regions_count;

    return rows;
}
