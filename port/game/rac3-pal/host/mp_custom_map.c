/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Custom maps in online play (mp_custom_map.h). The server names a map by a small number; the file
 * itself is the store's (mp_map_store.h). Nothing here is sent before the server's OFFER, which a
 * server sends only with its option on. */
#include "mp_custom_map.h"

#include <stdio.h>
#include <string.h>

#include "mp_log.h"
#include "mp_map_store.h"
#include "mp_net_internal.h"
#include "mpui/words.h"
#include "openrac/game_host.h"
#include "openrac/transport.h"
#include "pal60_data.h"

/* What packet 32 says. */
enum {
    MAPS_OFFER,
    MAPS_ROOM_MAP,
    MAPS_PROGRESS,
    MAPS_MEMBER
};

/* The least time between two notes about the download, and between two that repeat the last one, for
 * a note the server dropped. */
#define PROGRESS_MS 1000
#define REPEAT_MS 10000

/* A member's state up to here is a percent. */
#define WHOLE_PERCENT 100

/* The disc's maps. */
#define FIRST_BASE 40
#define LAST_BASE 49

/* The game's table of memory areas (memory_slots_mp), at a place of its own in each map's program:
 * the level's header and later its gameplay data, the level data, and the lowest of the areas at the
 * top of memory. */
#define MEMORY_AREAS OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0025F680u))
#define AREA_HEADER 3
#define AREA_LEVEL 6
#define AREA_TOP 31

/* The word of the level's header that says where its solid ground starts, from the level data. */
#define GROUND_START 20u

/* What a member said about the room's map. */
typedef struct {
    int32_t session;
    int state;
} member_state;

/* The offer and the room. The offer ends with the link, the room when the player leaves it. */
static struct {
    mp_custom_map maps[MP_CUSTOM_MAPS];
    int count;
    int offered;        /* an OFFER came on this link */
    uint8_t ticket[16]; /* this session's right to download */

    int choice; /* the map of the room being made */
    int asked;  /* the map asked for, until the server answers */
    int room;   /* the room's */
    int sent;   /* the state the server knows, -1 for none */
    int64_t sent_ms;
    member_state members[ROOM_MAX];
    int member_count;
} custom = {.sent = -1};

int mp_custom_count(void) {
    return custom.count;
}

const mp_custom_map* mp_custom_at(int index) {
    return index >= 0 && index < custom.count ? &custom.maps[index] : NULL;
}

const mp_custom_map* mp_custom_by_number(int number) {
    for (int i = 0; i < custom.count; i++) {
        if (custom.maps[i].number == number) {
            return &custom.maps[i];
        }
    }

    return NULL;
}

int mp_custom_room(void) {
    return custom.room;
}

const mp_custom_map* mp_custom_room_map(void) {
    return mp_custom_by_number(custom.room);
}

void mp_custom_choose(int number) {
    custom.choice = number;
}

int mp_custom_loading(int32_t session) {
    int state = 0;

    if (custom.room == 0) {
        return -1;
    }

    /* A member the server said nothing about has only just come. */
    if (session == srv.session) {
        state = rac3_map_store_state();
    } else {
        for (int i = 0; i < custom.member_count; i++) {
            if (custom.members[i].session == session) {
                state = custom.members[i].state;
            }
        }
    }

    return state == RAC3_MAP_READY ? -1 : state;
}

int mp_custom_ready(void) {
    /* The server has not answered yet whether the room gets its map. */
    if (custom.asked != 0 || (custom.choice != 0 && room.in)) {
        return 0;
    }

    return custom.room == 0 || rac3_map_store_state() == RAC3_MAP_READY;
}

int mp_custom_all_ready(void) {
    if (!mp_custom_ready()) {
        return 0;
    }

    for (int i = 0; i < room.count; i++) {
        if (!room.m[i].excluded && mp_custom_loading(room.m[i].id) >= 0) {
            return 0;
        }
    }

    return 1;
}

/* Makes `text` fit to be drawn: a name has letters, digits, spaces and a few marks only. Returns
 * whether it does, and has at least `shortest` letters. */
static int name_ok(const char* text, size_t shortest) {
    static const char letters[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -'.!&";
    const size_t length = strlen(text);

    return length >= shortest && strspn(text, letters) == length;
}

/* Reads one map of an OFFER. Returns 0 when it is not as the protocol says. */
static int read_map(reader* r, mp_custom_map* map) {
    if (r->n < 2 + sizeof map->digest + 4 + 1) {
        return 0;
    }

    map->number = mp_net_rd_u16(r);
    memcpy(map->digest, r->p, sizeof map->digest);
    r->p += sizeof map->digest;
    r->n -= sizeof map->digest;
    map->size = (uint32_t)mp_net_rd_i32(r);
    map->base = mp_net_rd_u8(r);

    return map->number > 0 && map->size > 0 && map->size <= RAC3_MAP_MOST_BYTES
           && map->base >= FIRST_BASE && map->base <= LAST_BASE
           && mp_net_field(r, map->name, sizeof map->name)
           && mp_net_field(r, map->maker, sizeof map->maker) && name_ok(map->name, 1)
           && name_ok(map->maker, 0);
}

/* Reads an OFFER into the list. A damaged one leaves the last one as it was. */
static int read_offer(reader r) {
    static mp_custom_map maps[MP_CUSTOM_MAPS];

    if (r.n < sizeof custom.ticket + 1) {
        return 0;
    }

    const uint8_t* ticket = r.p;

    r.p += sizeof custom.ticket;
    r.n -= sizeof custom.ticket;

    const int count = mp_net_rd_u8(&r);

    if (count > MP_CUSTOM_MAPS) {
        return 0;
    }

    memset(maps, 0, sizeof maps);

    for (int i = 0; i < count; i++) {
        if (!read_map(&r, &maps[i])) {
            return 0;
        }
    }

    if (r.n != 0) {
        return 0;
    }

    memcpy(custom.maps, maps, sizeof custom.maps);
    memcpy(custom.ticket, ticket, sizeof custom.ticket);
    custom.count = count;
    custom.offered = 1;

    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: custom maps: the server offers %d\n", count);
    }

    return 1;
}

/* Reads the room's map. */
static int read_room(reader r) {
    if (r.n != 6) {
        return 0;
    }

    mp_net_rd_i32(&r);

    const int number = mp_net_rd_u16(&r);

    /* The server did not take the map this host asked for: the room stays on the disc's. */
    if (custom.asked != 0 && number != custom.asked) {
        rac3_mp_ui_game_notice_detail(
            TEXT_CREATE_GAME_FAILED,
            openrac_say("The server could not use this map. The room stays on the original map.")
        );
    }

    /* The split screen has its own copy of each level, which a custom map does not change. */
    if (number != 0 && mp_net_local_players() > 1) {
        mp_net_srv_begin(PACKET_PARTY, PARTY_LEAVE);
        mp_net_srv_end();
        mp_net_party_gone();
        rac3_mp_ui_game_notice_detail(
            TEXT_CREATE_GAME_FAILED, openrac_say("Custom maps are for one player on each console.")
        );
        return 1;
    }

    /* Another map: what was said about the last one is not about it. */
    if (number != custom.room) {
        custom.member_count = 0;
        rac3_map_store_forget();
    }

    custom.asked = 0;
    custom.room = number;
    custom.sent = -1;

    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: custom maps: the room's map is %d\n", number);
    }

    return 1;
}

/* Reads how far a member is. */
static int read_member(reader r) {
    if (r.n != 5) {
        return 0;
    }

    const int32_t session = mp_net_rd_i32(&r);
    const int state = mp_net_rd_u8(&r);

    /* No game says anything between a percent and the end. */
    if (state > WHOLE_PERCENT && state != RAC3_MAP_READY && state != RAC3_MAP_FAILED) {
        return 0;
    }

    int at = 0;

    while (at < custom.member_count && custom.members[at].session != session) {
        at++;
    }

    /* A full table holds members who left: the room has no more seats than it has rows. */
    if (at == ROOM_MAX) {
        custom.member_count = 0;
        at = 0;
    }

    custom.members[at] = (member_state){session, state};

    if (at == custom.member_count) {
        custom.member_count++;
    }

    return 1;
}

void mp_custom_receive(struct mp_custom_frame frame) {
    reader r = {frame.bytes, frame.size};

    if (r.n == 0) {
        return;
    }

    const int op = mp_net_rd_u8(&r);

    const int good = op == MAPS_OFFER                        ? read_offer(r)
                     : op == MAPS_ROOM_MAP && custom.offered ? read_room(r)
                     : op == MAPS_MEMBER && custom.offered   ? read_member(r)
                                                             : 0;

    if (!good) {
        mp_net_drop(srv.session, PACKET_MAPS, op, "custom-maps");
    }
}

/* The host asks for the map of the room it just made. */
static void ask_for_room(void) {
    if (custom.choice == 0 || !room.in) {
        return;
    }

    /* Another way led to this room, or the map is gone from the server. */
    if (room.host != srv.session || mp_custom_by_number(custom.choice) == NULL) {
        custom.choice = 0;
        return;
    }

    if (!mp_net_srv_room(16)) {
        return;
    }

    mp_net_srv_begin(PACKET_MAPS, MAPS_ROOM_MAP);
    mp_net_srv_u8(custom.choice >> 8);
    mp_net_srv_u8(custom.choice);
    mp_net_srv_end();
    custom.asked = custom.choice;
    custom.choice = 0;
}

/* Has the store get the room's map from the server this player is on. */
static void want_room_map(void) {
    const mp_custom_map* map = mp_custom_room_map();
    const char* key = srv.stream != NULL ? openrac_transport_peer_key(srv.stream) : NULL;

    /* Without a protected link there is no way to know who sends the map. */
    if (map == NULL || key == NULL || srv.login != LOGIN_READY) {
        return;
    }

    rac3_map_offer offer = {.size = map->size, .base = map->base, .port = srv.port};

    memcpy(offer.digest, map->digest, sizeof offer.digest);
    memcpy(offer.ticket, custom.ticket, sizeof offer.ticket);
    snprintf(offer.host, sizeof offer.host, "%s", srv.host);
    snprintf(offer.key, sizeof offer.key, "%s", key);
    rac3_map_store_want(&offer);
}

/* Tells the server how far the download is: a new percent once a second, the end at once, and the
 * same again after a while. */
static void send_progress(void) {
    const int64_t now = mp_net_host_ms();
    const int state = rac3_map_store_state();
    const int through = state >= RAC3_MAP_READY && state != custom.sent;
    const int64_t wait = state == custom.sent ? REPEAT_MS : PROGRESS_MS;

    if ((!through && custom.sent >= 0 && now - custom.sent_ms < wait) || !mp_net_srv_room(16)) {
        return;
    }

    /* After the match has started nobody asks any more. */
    if (state == custom.sent && room.started) {
        return;
    }

    mp_net_srv_begin(PACKET_MAPS, MAPS_PROGRESS);
    mp_net_srv_u8(custom.room >> 8);
    mp_net_srv_u8(custom.room);
    mp_net_srv_u8(state);
    mp_net_srv_end();
    custom.sent = state;
    custom.sent_ms = now;
}

void mp_custom_tick(void) {
    /* A server with the option off, or a player on the way back into the room. */
    if (!custom.offered || srv.stream == NULL || srv.login != LOGIN_READY || mp_resume_active()) {
        return;
    }

    ask_for_room();

    if (custom.room != 0) {
        want_room_map();
    }

    /* The server takes it only from a member. */
    if (custom.room != 0 && room.in) {
        send_progress();
    }
}

void mp_custom_left(void) {
    custom.choice = custom.asked = custom.room = 0;
    custom.sent = -1;
    custom.member_count = 0;

    /* In a match the map stays until the next level loads: the game plays on offline. */
    if (openrac_game_loaded_overlay() < FIRST_BASE) {
        rac3_map_store_forget();
    }
}

void mp_custom_link_opened(void) {
    custom.count = custom.offered = 0;
    custom.sent = -1;
}

size_t mp_custom_listing(mp_listing* policy, const uint8_t* bytes, size_t size, int roles) {
    const size_t used = mp_listing_decode(policy, bytes, size, roles);

    policy->custom = 0;

    /* Only a server that offers maps says which one a room has. */
    if (used == 0 || !custom.offered) {
        return used;
    }

    reader r = {bytes + used, size - used};

    if (r.n < 2) {
        return 0;
    }

    policy->custom = mp_net_rd_u16(&r);

    return used + 2;
}

void mp_custom_level(int overlay) {
    /* The menus, or a map after the room is gone: nobody needs the custom map any more. */
    if (custom.room == 0) {
        rac3_map_store_forget();
        return;
    }

    rac3_map_store_enter(overlay);
}

/* Returns the start of memory area `area`. */
static gaddr area_start(int area) {
    return GREF(gaddr, MEMORY_AREAS + 4u * (unsigned)area);
}

void mp_custom_unpacked(gaddr source, gaddr destination, int size) {
    const gaddr header = area_start(AREA_HEADER);
    const gaddr level = area_start(AREA_LEVEL);
    const gaddr top = area_start(AREA_TOP);

    /* Not a level's memory, or nothing unpacked. */
    if (size <= 0 || header >= level || level >= top) {
        return;
    }

    /* The gameplay data has the space up to the level data. */
    if (source == GREF(gaddr, RAC3_PAL60_MP_BUFFER) && destination == header) {
        rac3_map_store_gameplay(G(destination), (size_t)size, level - header);
        return;
    }

    /* The level data fills the console's memory on the largest maps, so the map's ground goes to
     * the port's own. Its start counts from the level data, as every part's does. */
    if (destination == level && source > level) {
        const size_t ground = rac3_map_store_ground(
            G(header), G(level), (size_t)size, G(GUEST_PORT_WORLDS), GUEST_PORT_WORLDS_SIZE
        );

        if (ground != 0) {
            GREF(gaddr, header + GROUND_START) = GUEST_PORT_WORLDS - level;
        }
    }
}
