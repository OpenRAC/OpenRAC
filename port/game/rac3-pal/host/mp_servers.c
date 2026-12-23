/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Public server browser. Only favourites from the approved catalog may be probed.
 */
#include "mp_servers.h"

#include <stdatomic.h>

#include "mp_match.h"
#include "mp_net_internal.h"
#include "mp_rooms.h"
#include "openrac/game_host.h"
#ifndef _WIN32
#include <pthread.h>
#endif

/* One worker owns its TLS stream. The game thread publishes only a complete reply. */
static struct {
    net_city target;
    atomic_int done;
    int index, pending, cancel;
    int64_t refreshed;
    net_city cache[NET_CITIES];
    unsigned queued;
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

static int status_reply(net_city* city, reader r) {
    if (r.n < 2 || mp_net_rd_u8(&r) != PACKET_STATUS || mp_net_rd_u8(&r) != 2
        || !mp_net_field(&r, city->server, sizeof city->server) || !valid_label(city->server)
        || !mp_net_field(&r, city->name, sizeof city->name) || !city->name[0]
        || !valid_label(city->name) || r.n < 20) {
        return 0;
    }
    city->players = mp_net_rd_i32(&r);
    return city->players >= 0 && mp_server_details(city, r) && city->capacity > 0;
}

/* Measure STATUS after the handshake. A short read keeps its prefix until the next poll. */
static int read_status(openrac_transport* stream, net_city* city) {
    const uint8_t request[] = {0, 0, 0, 2, PACKET_STATUS, 2};
    uint8_t buffer[512];
    size_t written = 0, read_bytes = 0, need = 4;
    const int64_t deadline = mp_net_host_ms() + 4000;
    int64_t sent = 0;
    while (mp_net_host_ms() < deadline) {
        int n;
        if (written < sizeof request) {
            n = openrac_transport_write(stream, request + written, sizeof request - written);
            if (n > 0) {
                written += (size_t)n;
                sent = mp_net_host_ms();
                continue;
            }
        } else {
            n = openrac_transport_read(stream, buffer + read_bytes, need - read_bytes);
            if (n > 0) {
                read_bytes += (size_t)n;
                if (read_bytes < need) {
                    continue;
                }
                if (need == 4) {
                    reader size = {buffer, 4};
                    const int32_t bytes = mp_net_rd_i32(&size);
                    if (bytes < 2 || bytes > (int32_t)sizeof buffer - 4) {
                        return 0;
                    }
                    need += (size_t)bytes;
                    continue;
                }
                city->ping = (int)(mp_net_host_ms() - sent);
                return openrac_transport_secure(stream)
                       && status_reply(city, (reader){buffer + 4, need - 4});
            }
        }
        if (!n) {
            return 0;
        }
#ifdef _WIN32
        Sleep(2);
#else
        nanosleep(&(struct timespec){.tv_nsec = 2000000}, NULL);
#endif
    }
    return 0;
}

#ifdef _WIN32
static DWORD WINAPI status_worker(void* unused) {
#else
static void* status_worker(void* unused) {
#endif
    (void)unused;
    net_city* target = &browser.target;
    openrac_ticket* ticket = NULL;
    char port[16];
    snprintf(port, sizeof port, "%d", target->port);
    openrac_transport* stream = openrac_transport_connect(target->host, port, 1200, NULL, &ticket);
    if (stream) {
        openrac_transport_expect_key(stream, target->key);
        target->live = read_status(stream, target);
        openrac_transport_close(stream);
        openrac_transport_forget(&ticket);
    }
    atomic_store(&browser.done, 1);
    return 0;
}

static const char* city_host(const net_city* city) {
    return city->host[0] ? city->host : net_login.host;
}

static int same_city(const net_city* city, const net_city* other) {
    return city->port == other->port && !strcmp(city_host(city), city_host(other));
}

static int listed_city(const net_city* city) {
    for (int i = 0; !net_login.catalog && i < lobby.regions_count; ++i) {
        if (same_city(city, lobby.regions + i)) {
            return i;
        }
    }
    return -1;
}

void mp_servers_tick(void) {
    int count;
    const net_city* favourites = mp_net_favourites(&count);
    if (browser.pending) {
        if (!atomic_load(&browser.done)) {
            return;
        }
        if (!browser.cancel && browser.index < count) {
            browser.cache[browser.index] =
                browser.target.live ? browser.target : favourites[browser.index];
        }
        browser.pending = browser.cancel = 0;
    }
    for (int i = 0; i < count; ++i) {
        if (!(browser.queued & (1u << i))) {
            continue;
        }
        browser.queued &= ~(1u << i);
        if (listed_city(favourites + i) >= 0) {
            continue;
        }
        browser.index = i;
        browser.target = favourites[i];
        atomic_store(&browser.done, 0);
#ifdef _WIN32
        HANDLE thread = CreateThread(NULL, 0, status_worker, NULL, 0, NULL);
        if (thread) {
            CloseHandle(thread);
#else
        pthread_t thread;
        if (!pthread_create(&thread, NULL, status_worker, NULL)) {
            pthread_detach(thread);
#endif
            browser.pending = 1;
        }
        break;
    }
}

void mp_servers_refresh(void) {
    const int64_t now = mp_net_host_ms();
    if (browser.refreshed && now - browser.refreshed < 5000) {
        return;
    }
    browser.refreshed = now;
    mp_room_refresh();
    mp_peers_ask(0);
    int count;
    const net_city* favourites = mp_net_favourites(&count);
    for (int i = 0; i < count; ++i) {
        if (listed_city(favourites + i) < 0
            && (!browser.pending || browser.cancel || browser.index != i)) {
            browser.queued |= 1u << i;
        }
    }
    mp_servers_tick();
}

void mp_servers_cancel(void) {
    browser.cancel = browser.pending;
    browser.queued = 0;
    browser.refreshed = 0;
}

void mp_servers_close(void) {
    mp_servers_cancel();
    memset(browser.cache, 0, sizeof browser.cache);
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
        mp_server_presence(account, city_host(city), city->port);
    }
}

static mp_server_row browser_row(const net_city* city, int index, int favourite, int listed) {
    mp_server_row row =
        {.index = index,
         .favourite = favourite,
         .listed = listed,
         .live = city->live,
         .details = city->capacity > 0,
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
    snprintf(row.host, sizeof row.host, "%s", city_host(city));
    snprintf(row.region, sizeof row.region, "%s", city->name);
    snprintf(row.name, sizeof row.name, "%s", city->server[0] ? city->server : city->name);
    snprintf(row.description, sizeof row.description, "%s", city->description);
    const int64_t now = mp_net_host_ms();
    for (int i = 0; i < 32; ++i) {
        row.friends_here += presence[i].until > now && presence[i].port == row.port
                            && !strcmp(presence[i].host, row.host)
                            && mp_room_friend(presence[i].account)
                            && !mp_contacts_blocked(0, presence[i].account);
    }
    if (!row.friends_here && (index < 0 || net_login.region != index || srv.login != LOGIN_READY)) {
        row.friends_here = -1;
    }
    return row;
}

const mp_server_row* mp_servers(int* count) {
    static mp_server_row rows[2 * NET_CITIES];
    mp_servers_tick();
    if (srv.login == LOGIN_READY) {
        for (int i = 0; i < openrac_online.count; ++i) {
            mp_server_seen(openrac_online.members[i].account);
        }
    }
    int total = 0;
    int length;
    const net_city* favourites = mp_net_favourites(&length);
    for (int i = 0; !net_login.catalog && i < lobby.regions_count; ++i) {
        rows[total++] = browser_row(lobby.regions + i, i, 0, 1);
    }
    for (int i = 0; i < length; ++i) {
        const int listed = listed_city(favourites + i);
        if (listed >= 0) {
            rows[listed].favourite = 1;
            continue;
        }
        const net_city* city = browser.cache[i].live ? browser.cache + i : favourites + i;
        rows[total] = browser_row(city, net_login.catalog ? i : -1, 1, 0);
        rows[total++].pending = !!(browser.queued & (1u << i))
                                || (browser.pending && !browser.cancel && browser.index == i);
    }
    *count = total;
    return rows;
}
