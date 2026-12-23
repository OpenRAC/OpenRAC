/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's online play (the multiplayer executable, I5BOOTN.ELF) over the OpenRAC server
 * (the OpenRAC/Server repository) instead of the retail servers.
 *
 * The retail game goes online through SCE-RT's libraries in its core: the network adaptor's IOP
 * modules (ezNetCnf, ezNetCtl, libnet), a DNAS check of the disc, then the Medius lobby client
 * (log in, channels, game lists, create and join) and the DME client (the game room: the players'
 * messages, net objects, the host). Every one of them talks to the IOP or to the console's sockets,
 * which the port does not have. The analysis (every layer, message and struct, with addresses) is
 * kept in docs/MP_PROTOCOL.md. These modules replace the layers at the cuts it describes
 * (mp/libraries.tsv, the rows naming host/mp_*.c):
 *
 * - the network adaptor and its configuration: present, one combination, the interface up;
 * - DNAS: passed at once, its signature empty; the servers' names resolve to the OpenRAC server;
 * - SCE-RT's platform sockets: started without libnet (nothing below the lobby and the room uses
 *   them once the next two cuts are in);
 * - Medius at the message level: the game's requests (MediusSendLobbyMessage, class, type and the
 *   struct as the library sends it) are answered by a small lobby here, and its replies go through
 *   the library's own dispatcher (0x00152FB8) during MediusUpdate, so the library and the menus run
 *   as on the console. Logging in says hello to the server; the game list is the server's party
 *   list; creating a game hosts a party, with its settings as the party's advert; joining one joins
 *   that party;
 * - DME at the session level: connecting to the game's world gives a connection of the room's
 *   party, joining its session calls the game's three session callbacks (joined, a client came or
 *   went, the host), and messages from the game and DME are relayed to the other
 *   members by the server's PACKET_RELAY packet; what comes back goes to DME's receive path
 *   (0x0014CE48), which runs the game's handlers.
 *
 * The servers: OPENRAC_SERVER=host[:port] names the hub (hub.openrac.dev:7177 when unset), which
 * lists game servers. The launcher signs an independent challenge for each service. Standalone
 * play is unranked. A game server named directly in OPENRAC_SERVER has no FEATURE_SERVERS.
 * OPENRAC_RAC3_NET_LOG=1 logs lobby messages and room packets.
 *
 * The code is split by job; mp_net_internal.h lists what each part owns:
 *
 * - mp_net.c       the room's view of the party and the menus' server actions, for the rest of the
 *                  port (rac3_mp_net_*: mp_room.c, mp_ui_*.c and mp_presence.c call them);
 * - mp_link.c      the links to the hub and the game server: frames, the login, the readers;
 * - mp_packets.c   the servers' packets, the lost links, and the pump the game's frame calls;
 * - mp_party.c     the room's party: members, host, slots;
 * - mp_cities.c    the city list;
 * - mp_lobby.c     the Medius lobby: requests, replies, the game list, create and join;
 * - mp_stats.c     the game's ladder and career stats, kept by the hub;
 * - mp_dme.c       DME's room: the connection, the callbacks, the messages, the room's clock;
 * - mp_netobj.c    net objects and the game's nwobj functions;
 * - mp_standins.c  the other functions of the game's network stack that are stood in for. */

#include "mp_net_internal.h"

void rac3_mp_net_ui_action(const char* key, int value, const char* text) {
    /* An action is only sent after login on this game server. */
    if (srv.login != LOGIN_READY) {
        return;
    }

    mp_net_srv_begin(PACKET_UI, UI_ACTION);
    mp_net_srv_text(key);
    mp_net_srv_i32(value);

    /* Only a description of schema 3 asks for text, and its server reads it. */
    if (text != NULL && text[0] != 0) {
        mp_net_srv_text(text);
    }

    mp_net_srv_end();
}

/* ---- The room's view of the party (host/mp_room.c) ---- */

/* Returns this console's session id on the game server, or 0 with no link. */
int32_t rac3_mp_net_session(void) {
    return srv.stream || mp_resume_active() ? srv.session : 0;
}

/* Returns the party host's session id, or 0 when not in a party. */
int32_t rac3_mp_net_host(void) {
    return room.in ? room.host : 0;
}

/* A member's DME client index (its stable slot), -1 when it is not in the party. */
int rac3_mp_net_client_of(int32_t session) {
    const member* m = room.in ? mp_net_room_member(session) : NULL;
    return m && !m->excluded && !m->away ? m->index : -1;
}

/* The party's `n`-th member: its session, client index and name; 0 past the last. */
int rac3_mp_net_member(int n, int32_t* session, int* client, char* name, int size) {
    /* Keep held heroes visible during a rebind. Exclude late arrivals during play. */
    if (!room.in || n < 0) {
        return 0;
    }
    for (int i = 0; i < room.count; i++) {
        const member* m = &room.m[i];
        if (m->excluded || (m->away && !srv.rooms && !mp_resume_active()) || n-- != 0) {
            continue;
        }
        *session = m->id;
        *client = m->index;
        snprintf(name, (size_t)size, "%s", m->name);
        return 1;
    }
    return 0;
}

/* A room message of `kind` (RELAY_ROOM_*) to one session, or to every other member (0). */
void rac3_mp_net_room_send(int32_t target, int kind, const uint8_t* bytes, int length) {
    /* A message goes only to a room on a live link with room in the buffer. */
    if (srv.stream == NULL || mp_resume_active() || !room.in || length < 0
        || !mp_net_relay_size(kind, (size_t)length)
        || (mp_net_host_only(kind) && srv.session != room.host)
        || !mp_net_srv_room((size_t)length + 16)) {
        mp_net_drop(srv.session, kind, -1, "native-send");
        return;
    }

    mp_net_srv_begin(PACKET_RELAY, -1);
    mp_net_srv_i32(target);
    mp_net_srv_u8(kind);
    mp_net_srv_bytes(bytes, (size_t)length);
    mp_net_srv_end();
}

/* The game's slot update (channel 17) to the host, as L39_006D4ED8 builds it: the sender's local
 * slot, team, skin, state, name and clan; for the states the room does not hold (a leave). */
void rac3_mp_net_slot_update(int local, int team, int skin, int state, gaddr name, gaddr clan) {
    static gaddr buf;
    const member* host = mp_net_room_member(room.host);

    /* Without a host in the room there is no one to send the update to. */
    if (host == NULL) {
        return;
    }

    /* The guest buffer is made on the first update and kept. */
    if (buf == 0) {
        buf = openrac_guest_static(0x40);
    }

    memset(G(buf), 0, 0x40);
    GREF(int32_t, buf) = local;
    GREF(uint8_t, buf + 4) = (uint8_t)team;
    GREF(uint8_t, buf + 5) = (uint8_t)skin;
    GREF(uint8_t, buf + 6) = (uint8_t)state;

    /* A missing name leaves the field zero. */
    if (name != 0) {
        memcpy(G(buf + 7), G(name), 15);
    }

    /* A missing clan tag leaves the field zero. */
    if (clan != 0) {
        memcpy(G(buf + 0x17), G(clan), 4);
    }

    mp_net_dme_send_one(0x40, host->index, 2, CHANNEL_SLOT_UPDATE, 0x20, (int)buf);
}
