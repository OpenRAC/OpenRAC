/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Team markers are scoped to a server generation, a settings map and a local seat.
 * Nothing here registers a game object, touches the DME queues or uses UDP. */
#include "mp_ping.h"

#include <rac3_version.h>

#include "mp_hud_panel.h"
#include "mp_net_internal.h"
#include "openrac/game_host.h"
#include "openrac/social.h"

enum {
    PING_CANCEL = 4,
    PING_LOCALS = 2
};

static struct {
    uint32_t generation;
    int map, overlay;
    uint8_t next;
    PingMarker live[PING_SLOTS * PING_LIMIT];
} pings;

static void ping_log(const char* event, int32_t session, int slot, int id) {
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: ping %s session=%d slot=%d id=%d gen=%u map=%d\n",
            event,
            session,
            slot,
            id,
            pings.generation,
            pings.map
        );
    }
}

void mp_ping_clear(void) {
    memset(&pings, 0, sizeof pings);
    memset(&openrac_online.ping, 0, sizeof openrac_online.ping);
}

static int ping_slot(int32_t session, int local) {
    for (int i = 0; i < PING_SLOTS; i++) {
        const struct openrac_online_seat* seat = openrac_online.seats + i;
        if (seat->session == session && seat->local == local) {
            return i;
        }
    }
    return -1;
}

void mp_ping_forget(int32_t session, int local) {
    const int slot = ping_slot(session, local);
    if (slot >= 0) {
        memset(pings.live + slot * PING_LIMIT, 0, PING_LIMIT * sizeof(PingMarker));
    }
}

/* A shared display must have a complete single-team roster. The split program
 * for settings levels 40..45 can be the corresponding overlay ten higher. */
static int ping_team(int overlay) {
    if (!pings.generation || !openrac_online.active || !room.in || room.loading
        || openrac_online.host != room.host || !room.started || !dme.heroes_ready || overlay < 40
        || overlay > 55 || (overlay % 10 != pings.map % 10)) {
        return -1;
    }
    const int first = ping_slot(srv.session, 0);
    if (first < 0) {
        return -1;
    }
    const int team = openrac_online.seats[first].team;
    const int second = ping_slot(srv.session, 1);
    return (mp_net_local_players() == 2) == (second >= 0)
                   && (second < 0 || openrac_online.seats[second].team == team)
               ? team
               : -1;
}

static void ping_expire(int64_t now) {
    for (int i = 0; i < PING_SLOTS * PING_LIMIT; i++) {
        PingMarker* m = pings.live + i;
        if (m->id && now >= m->expires) {
            ping_log("expire", m->session, i / PING_LIMIT, m->id);
            m->id = 0;
        }
    }
}

void mp_ping_tick(void) {
    if (!pings.generation) {
        return;
    }
    const int overlay = openrac_game_loaded_overlay();
    if (pings.overlay && pings.overlay != overlay) {
        mp_ping_clear();
    }
    if (ping_team(overlay) < 0) {
        memset(&openrac_online.ping, 0, sizeof openrac_online.ping);
        memset(pings.live, 0, sizeof pings.live);
        return;
    }
    pings.overlay = overlay;
    openrac_online.ping.players = (1u << mp_net_local_players()) - 1;
    ping_expire(mp_net_host_ms());
}

/* A short server-only announcement acknowledges the HELLO bit. Keep it through
 * initial loading, when PARTY_INFO may still be waiting for a DME callback. */
static void ping_announce(reader r) {
    const uint32_t generation = (uint32_t)mp_net_rd_i32(&r);
    const int map = mp_net_rd_u8(&r);
    if (pings.generation == generation && pings.map == map) {
        return;
    }
    mp_ping_clear();
    if (generation && map >= 40 && map <= 55 && openrac_online.host) {
        pings.generation = generation;
        pings.map = map;
    }
    ping_log("generation", srv.session, -1, 0);
}

static int ping_audible(int32_t session, int local, int team) {
    for (int i = 0; i < openrac_online.count; i++) {
        const struct openrac_chat_member* member = openrac_online.members + i;
        if (member->session == session) {
            return !mp_filters_blocked(session) && member->team == team
                   && !(member->ping_muted & (1u << local));
        }
    }
    return 0;
}

/* The sender also waits for the authoritative echo. Rejected attempts never
 * leave an unconfirmed marker, or start a local cooldown. */
void mp_ping_receive(reader r) {
    if (r.n == 5) {
        ping_announce(r);
        return;
    }
    if (r.n != 16) {
        ping_log("drop=size", 0, -1, 0);
        return;
    }
    const int32_t session = mp_net_rd_i32(&r);
    const uint32_t generation = (uint32_t)mp_net_rd_i32(&r);
    const int id = mp_net_rd_u8(&r);
    const int flags = mp_net_rd_u8(&r);
    const int local = flags >> 3;
    const int slot = ping_slot(session, local);
    const int team = ping_team(openrac_game_loaded_overlay());
    if (generation != pings.generation || local >= PING_LOCALS || !id || session <= 0 || slot < 0
        || team < 0 || openrac_online.seats[slot].team != team
        || !ping_audible(session, local, team)) {
        ping_log("drop=audience", session, slot, id);
        return;
    }
    PingPoint point;
    for (int i = 0; i < 3; i++) {
        point.xyz[i] = (uint16_t)mp_net_rd_u16(&r);
        if (point.xyz[i] > 1024 * PING_SCALE) {
            ping_log("drop=point", session, slot, id);
            return;
        }
    }
    const int64_t now = mp_net_host_ms();
    ping_expire(now);
    PingMarker* oldest = pings.live + slot * PING_LIMIT;
    for (int i = 0; i < PING_LIMIT; i++) {
        PingMarker* m = pings.live + slot * PING_LIMIT + i;
        if (m->id == id) {
            if (flags & PING_CANCEL) {
                m->id = 0;
                ping_log("cancel", session, slot, id);
            }
            return;
        }
        if (oldest->id && (!m->id || m->expires < oldest->expires)) {
            oldest = m;
        }
    }
    /* Arrival jitter can compress six seconds of server time. Retire the oldest
     * at the fourth confirmed add even if the local expiry is slightly later. */
    if (!(flags & PING_CANCEL)) {
        *oldest = (PingMarker){point, session, id, flags & 3, now + PING_LIFE_MS};
        ping_log("add", session, slot, id);
    }
}

static int same_spot(PingPoint a, PingPoint b) {
    int64_t distance = 0;
    for (int i = 0; i < 3; i++) {
        const int64_t d = (int)a.xyz[i] - (int)b.xyz[i];
        distance += d * d;
    }
    return distance <= PING_SCALE * PING_SCALE;
}

static void ping_send(int local, int slot, int kind, PingPoint point) {
    if (!mp_net_srv_room(12)) {
        ping_log("drop=link", srv.session, slot, 0);
        return;
    }
    if (!++pings.next) {
        ++pings.next;
    }
    int id = pings.next;
    int flags = kind;
    for (int i = 0; i < PING_LIMIT; i++) {
        const PingMarker* m = pings.live + slot * PING_LIMIT + i;
        if (m->id && same_spot(m->point, point)) {
            id = m->id;
            flags = m->kind | PING_CANCEL;
            point = m->point;
            break;
        }
    }
    mp_net_srv_begin(PACKET_PING, -1);
    mp_net_srv_i32((int32_t)pings.generation);
    mp_net_srv_u8(id);
    mp_net_srv_u8(flags | (local << 3));
    for (int i = 0; i < 3; i++) {
        mp_net_srv_u8(point.xyz[i] >> 8);
        mp_net_srv_u8(point.xyz[i] & 255);
    }
    mp_net_srv_end();
    ping_log(flags & PING_CANCEL ? "send-cancel" : "send-add", srv.session, slot, id);
}

/* The columns of MP_MAP after coll_line are the timing hook and the list's reset and swap. Use the
 * bounded public wrapper for exactly the active map, including NTSC-U 54/55. */
#define MP_MAP(                                                                                    \
    m,                                                                                             \
    vif0,                                                                                          \
    wad,                                                                                           \
    glow1,                                                                                         \
    glow2,                                                                                         \
    effect2,                                                                                       \
    tfrag,                                                                                         \
    ties,                                                                                          \
    shrubs,                                                                                        \
    mobys,                                                                                         \
    draw_side,                                                                                     \
    textures,                                                                                      \
    anim_chain,                                                                                    \
    tfrag_light,                                                                                   \
    tfrag_gifs,                                                                                    \
    tie_colours,                                                                                   \
    tie_gifs,                                                                                      \
    shrub_light,                                                                                   \
    shrub_gifs,                                                                                    \
    moby_gifs,                                                                                     \
    sky,                                                                                           \
    particles,                                                                                     \
    quad,                                                                                          \
    layout,                                                                                        \
    coll,                                                                                          \
    rate,                                                                                          \
    list_init,                                                                                     \
    list_swap                                                                                      \
)                                                                                                  \
    [m] = mp_func_L##m##_##coll,
static const rac3_coll_line_fn ping_lines[56] = {
#include "mp_maps.h"
};

rac3_coll_line_fn mp_ping_line(int map) {
    return map >= 0 && map < (int)(sizeof ping_lines / sizeof ping_lines[0]) ? ping_lines[map]
                                                                             : NULL;
}

/* func_L39_00588CE0 runs this after simulation and the retail reticle pass,
 * before changing the camera, scissor or player. No callback runs inside a ray. */
void mp_ping_view(int map, int local, const MpHud* hud) {
    if ((unsigned)local >= PING_LOCALS || !(openrac_online.ping.players & (1u << local))
        || map != pings.overlay || map != openrac_game_loaded_overlay() || ping_team(map) < 0) {
        return;
    }
    const int slot = ping_slot(srv.session, local);
    const int choice = openrac_online.ping.release[local];
    openrac_online.ping.release[local] = 0;
    PingCamera camera;
    if (slot < 0 || !mp_ping_camera(&camera)) {
        return;
    }
    const int64_t now = mp_net_host_ms();
    ping_expire(now);
    if (choice > 0 && choice <= 4) {
        const gaddr hero = rac3_mp_wide_player(slot);
        PingPoint point;
        if (hero && hero < GUEST_RAM_SIZE - 0x2528u && ping_lines[map]
            && mp_ping_trace(&camera, ping_lines[map], GREF(int, hero + 0x2524u), &point)) {
            ping_send(local, slot, choice - 1, point);
        } else {
            ping_log("drop=miss", srv.session, slot, 0);
        }
    }
    if (!openrac_online.hud.visible || openrac_online.hud.editor[local].open
        || openrac_online.hud.scores[local] || mp_panel_scores(local)) {
        return;
    }
    mp_ping_draw(
        &camera,
        pings.live,
        now,
        openrac_online.ping.selection[local],
        local == 0 && openrac_online.ping.touch,
        hud
    );
}
