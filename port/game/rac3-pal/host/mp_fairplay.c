/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * RAC3 online fair play. The game thread samples each remote after its last simulation
 * and placement pass. Guest pointers never outlive the call. No observation changes
 * the game, its clock, its queues or the outcome of a hit. */
#include "mp_fairplay.h"

#include <rac3_version.h>

#include "mp_net_internal.h"

struct fair_map {
    int overlay, vehicles, jump, ride, foot[3];
};

struct fair_weapon {
    int capacity, interval_ms, hit;
};

#include "mp_fair_limits.inc"

enum {
    SPEED = 1,
    DISPLACEMENT = 2,
    FIRE = 4,
    AMMO = 8,
    HEALTH = 16,
    DAMAGE = 32,
    SPAWN = 1,
    DEAD = 2,
    PLACED = 4,
    KNOCKBACK = 8,
    DELAY = 16,
    LOSS = 32,
    RIDING = 64,
    STALE = 128,
    HISTORY = 60,
    SLOTS = RAC3_ROOM_MAX,
    SHOTS = 10 /* func_L39_00672DD8 queue capacity */
};

struct sample {
    int64_t ms;
    float pos[3], hp;
    uint16_t ammo, interval;
    uint8_t weapon, vehicle, context, flags, damage, credit;
};

struct shot {
    int weapon;
    uint32_t stamp;
};

struct track {
    int session, overlay, mode, client, slot;
    uint32_t uid, sequence;
    int64_t progress, grace, impulse_until, report_after, empty_since;
    struct sample prev, anchor, pending, ring[HISTORY];
    unsigned next, count, fast, empty, bursts, ticks;
    uint32_t trigger;
    int firing, have_trigger;
    struct shot shots[SHOTS];
    int shot_count;
    uint8_t damage, credit;
};

static struct track tracks[SLOTS];

static struct {
    int64_t next;
    int active;
} input[SLOTS];

static int64_t next_claim;

/* The server announces a fresh generation even for a same-map rematch or host change. */
void mp_fairplay_start(uint32_t generation) {
    memset(tracks, 0, sizeof tracks);
    memset(input, 0, sizeof input);
    next_claim = 0;
    dme.fair_generation = generation;
    dme.fair_activity = 0;
    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: fair_generation session=%d gen=%u\n", srv.session, generation);
    }
}

/* Optional observations must never run the transport's fatal overflow path. */
static int writable(void) {
    return tx == &srv && srv.stream && srv.out_len < LINK_OUT - LINK_FRAME_MAX;
}

/* func_L39_0061CC70 visits every attached hero. The authority is a session,
 * possibly with two settings slots, and may have moved away from slot zero. */
static int live_slot(gaddr p) {
    if (!dme.fair_generation || !room.in || !room.started || room.loading || !dme.heroes_ready || !p
        || GREF(int32_t, NET_BLOCK + 0x170)) {
        return -1;
    }
    const int slot = GREF(int32_t, p + 0x2544);
    return slot >= 0 && slot < SLOTS && slot < GAME_CLIENTS ? slot : -1;
}

/* func_L39_00666160 consumes bit 1 only when the reliable placement's sequence is due. */
int mp_fairplay_placement(uint32_t player) {
    if (live_slot(player) < 0) {
        return 0;
    }
    const gaddr net = GREF(gaddr, player + 0x2558);
    return net && (GREF(uint32_t, net + 0x1AC) & 2);
}

/* func_L39_005C34A8 has already applied the dead zone and input delay. Count held
 * buttons and both sticks. Never transmit the pressed keys or the stick values. */
void mp_fairplay_local(uint32_t player) {
    if (!dme.fair_activity) {
        return;
    }
    const int slot = live_slot(player);
    if (slot < 0 || !GREF(uint8_t, player + 0x1A14)) {
        return;
    }
    const gaddr pad = GREF(gaddr, player + 0x2534);
    const int64_t now = mp_net_host_ms();
    const gaddr net = GREF(gaddr, player + 0x2558);
    const gaddr data = net ? GREF(gaddr, net + 4) : 0;
    if (!pad || !data || !(GREF(float, data + 0x44) > 0) || GREF(int16_t, player + 0x320) > 0) {
        input[slot].active = 1;
        return;
    }
    input[slot].active |= GREF(uint32_t, pad + 0x1A0) != 0;
    for (int i = 0; i < 4; i++) {
        input[slot].active |= GREF(float, pad + 0x100 + 4 * i) != 0;
    }
    if (now >= input[slot].next && writable()) {
        mp_net_srv_begin(PACKET_INTEGRITY, FAIR_ACTIVITY);
        mp_net_srv_i32((int32_t)dme.fair_generation);
        mp_net_srv_u8(slot);
        mp_net_srv_u8(input[slot].active);
        mp_net_srv_end();
        input[slot].active = 0;
        input[slot].next = now + 5000;
    }
}

/* func_L39_006606E0 type 8 means a successful trigger. Use the final stamp from
 * fix_gadget_event, never packet-arrival intervals or the start/stop button events. */
void mp_fairplay_fire(uint32_t player, int weapon, uint32_t stamp) {
    const int slot = live_slot(player);
    if (slot < 0 || weapon < 1 || weapon >= 16 || !fair_weapons[weapon].capacity) {
        return;
    }
    struct track* t = &tracks[slot];
    if (t->session && t->uid == GREF(uint32_t, player) && t->shot_count < SHOTS) {
        t->shots[t->shot_count++] = (struct shot){weapon, stamp};
    }
}

/* func_L39_0063B5E0 writes the individual hit at +24D4 before clamping HP to
 * zero. A drop in replicated HP alone could represent any number of hits. */
void mp_fairplay_hit(uint32_t player, float before) {
    if (live_slot(player) < 0 || !GREF(uint8_t, player + 0x1A14) || !(before > 0)) {
        return;
    }
    const gaddr net = GREF(gaddr, player + 0x2558);
    const gaddr data = net ? GREF(gaddr, net + 4) : 0;
    const int weapon = GREF(int, player + 0x24D0);
    const int damage = GREF(int, player + 0x24D4);
    if (!data || !(GREF(float, data + 0x44) < before) || damage <= 0 || weapon < 1 || weapon >= 16
        || !fair_weapons[weapon].hit) {
        return;
    }
    const uint32_t uid = GREF(uint32_t, player + 0x24CC);
    for (int slot = 0; slot < SLOTS; slot++) {
        struct track* t = &tracks[slot];
        if (t->session && t->uid == uid && damage > t->damage) {
            t->damage = damage > 255 ? 255 : (uint8_t)damage;
            t->credit = (uint8_t)weapon;
        }
    }
}

/* Horizontal speed over two windows excludes falling. The single-step check
 * uses XYZ and budgets for the measured snap and the four-frame blend. */
static float distance_sq(const struct sample* a, const struct sample* b, int axes) {
    float d = 0;
    for (int i = 0; i < axes; i++) {
        const float delta = a->pos[i] - b->pos[i];
        d += delta * delta;
    }
    return d;
}

static void motion(struct track* t, struct sample* s, const struct fair_map* map) {
    const int64_t dt = s->ms - t->prev.ms;
    const int riding = s->vehicle != 0;
    const int speed =
        (riding ? map->ride : map->foot[t->mode]) + ((s->context & KNOCKBACK) ? FAIR_IMPULSE : 0);
    const float allowance = ((s->context & DELAY) ? MP_RELAY_FRESH_MS : MP_STOCK_FRESH_MS) * 0.001f;
    const float step = map->jump + speed * (allowance + dt * 0.001f);
    if (distance_sq(s, &t->prev, 3) > step * step) {
        s->flags |= DISPLACEMENT;
    }
    t->ticks++;
    const int64_t span = s->ms - t->anchor.ms;
    if (span >= 1000) {
        /* A catch-up burst may run several ticks per display frame. */
        const float elapsed = fmaxf(span * 0.001f, t->ticks / 60.0f);
        const float limit = FAIR_CORRECTION + speed * (elapsed + allowance);
        t->fast = distance_sq(s, &t->anchor, 2) > limit * limit ? t->fast + 1 : 0;
        if (t->fast >= 2) {
            s->flags |= SPEED;
        }
        t->anchor = *s;
        t->ticks = 0;
    }
}

/* func_L39_0065F4B8 sends a nonempty bit per weapon at +84, not a round count.
 * Emptying the last round and a pickup racing the state update are both legal. */
static void triggers(struct track* t, struct sample* s) {
    if (s->weapon != t->prev.weapon || (s->weapon && (s->ammo & (1u << s->weapon)))) {
        t->empty = 0;
        t->empty_since = s->ms;
    }
    for (int i = 0; i < t->shot_count; i++) {
        const struct shot shot = t->shots[i];
        const struct fair_weapon* weapon = &fair_weapons[shot.weapon];
        if (t->firing != shot.weapon) {
            t->firing = shot.weapon;
            t->have_trigger = t->bursts = t->empty = 0;
            t->empty_since = s->ms;
        }
        const int32_t delta = (int32_t)(shot.stamp - t->trigger);
        if (t->have_trigger && delta <= 0) {
            continue; /* A duplicate, tied clamp or reordered delivery. */
        }
        if (t->have_trigger) {
            s->interval = delta > 65535 ? 65535 : (uint16_t)delta;
            t->bursts = delta < weapon->interval_ms ? t->bursts + 1 : 0;
            if (t->bursts >= 2) {
                s->flags |= FIRE;
            }
        }
        t->trigger = shot.stamp;
        t->have_trigger = 1;
        if (s->weapon == shot.weapon && !(s->ammo & (1u << shot.weapon))
            && s->ms - t->empty_since > MP_RELAY_FRESH_MS + FAIR_LEAD_MS && ++t->empty >= 3) {
            s->flags |= AMMO;
        }
    }
}

/* Once per remote simulation. A delayed peer may remain attached indefinitely
 * under fix_net_apply. Never integrate across a stall, a death or a placement. */
static void observe(struct track* t, struct sample* s) {
    const struct fair_map* map = &fair_maps[t->overlay - 40];
    if (!isfinite(s->hp) || s->hp < 0 || s->hp > FAIR_MAX_HP) {
        s->flags |= HEALTH;
    }
    if (s->hp <= 0) {
        s->context |= DEAD;
    } else if (!t->count || t->prev.hp <= 0) {
        s->context |= SPAWN;
    } else if (s->hp < t->prev.hp) {
        /* The first correction can be immediate. The following window still
         * includes the kick from func_L39_00626D38 after the grace period. */
        t->impulse_until = s->ms + MP_RELAY_FRESH_MS + 1000;
        t->grace = s->ms + MP_RELAY_FRESH_MS;
    }
    if (s->ms < t->impulse_until) {
        s->context |= KNOCKBACK;
    }
    if (s->vehicle) {
        s->context |= RIDING;
        if (s->vehicle > 3 || !(map->vehicles & (1 << (s->vehicle - 1)))) {
            s->context |= STALE;
        }
    }
    if (s->context & (SPAWN | DEAD | PLACED | LOSS | STALE) || s->vehicle != t->prev.vehicle
        || s->ms - t->prev.ms > MP_RELAY_FRESH_MS) {
        t->grace = s->ms + MP_RELAY_FRESH_MS + ((s->context & DELAY) ? MP_MAX_EVENT_LEAD_MS : 0);
    }
    if (s->ms <= t->grace) {
        t->anchor = *s;
        t->ticks = t->fast = t->empty = t->bursts = t->have_trigger = 0;
        t->empty_since = s->ms;
    } else {
        motion(t, s, map);
        triggers(t, s);
    }
    s->damage = t->damage;
    s->credit = t->credit;
    if (s->damage > fair_weapons[s->credit].hit) {
        s->flags |= DAMAGE;
    }
    t->damage = t->credit = t->shot_count = 0;
    t->prev = *s;
}

/* Fixed ring of one representative per second plus the exact triggering
 * observation. Never export an entry older than the monotonic horizon. */
static void remember(struct track* t, const struct sample* s) {
    const unsigned last = (t->next + HISTORY - 1) % HISTORY;
    if (!t->count || s->ms - t->ring[last].ms >= 1000) {
        t->ring[t->next] = *s;
        t->next = (t->next + 1) % HISTORY;
        if (t->count < HISTORY) {
            t->count++;
        }
    }
}

static void fair_u16(int v) {
    mp_net_srv_u8((v >> 8) & 255);
    mp_net_srv_u8(v & 255);
}

/* The evidence format is independent of guest layout and disc byte order. */
static void write_sample(const struct sample* s, int64_t now) {
    fair_u16((int)(now - s->ms));
    for (int i = 0; i < 3; i++) {
        fair_u16((int)fminf(65535, fmaxf(0, s->pos[i] * 64 + 0.5f)));
    }
    fair_u16(isfinite(s->hp) ? (int)fminf(32767, fmaxf(-32767, s->hp * 100)) : -32768);
    mp_net_srv_u8(s->weapon);
    mp_net_srv_u8(s->vehicle);
    mp_net_srv_u8(s->context);
    mp_net_srv_u8(s->flags);
    fair_u16(s->ammo);
    fair_u16(s->interval);
    mp_net_srv_u8(s->damage);
    mp_net_srv_u8(s->credit);
}

/* Returns how many of `t`'s samples are from the last minute. `flagged` gets how many of those
 * failed a check. */
static unsigned recent_samples(const struct track* t, int64_t now, unsigned* flagged) {
    unsigned n = 0;

    *flagged = 0;

    /* The newest sample is just before `next`. */
    while (n < t->count) {
        const struct sample* s = &t->ring[(t->next + HISTORY - n - 1) % HISTORY];

        /* All samples before this one are older still. */
        if (now - s->ms > 60000) {
            break;
        }

        *flagged += s->flags != 0;
        n++;
    }

    return n;
}

/* Keep the same ages, context and flags used by automatic observations. The message has room for
 * one seat: of a console's two, the one with the most failed checks, then the most samples. */
void mp_fairplay_evidence(int32_t session) {
    const int64_t now = mp_net_host_ms();
    int best = -1;
    unsigned best_count = 0, best_flagged = 0;

    /* Without a match there is nothing to tell. */
    for (int slot = 0; slot < SLOTS && room.started && dme.fair_generation; ++slot) {
        /* Another console's seat. */
        if (tracks[slot].session != session) {
            continue;
        }

        unsigned flagged;
        const unsigned count = recent_samples(&tracks[slot], now, &flagged);

        /* The first seat stands unless the second one shows more. */
        if (best < 0 || flagged > best_flagged || (flagged == best_flagged && count > best_count)) {
            best = slot;
            best_count = count;
            best_flagged = flagged;
        }
    }

    /* The player was seen in this match. */
    if (best >= 0) {
        const struct track* t = &tracks[best];

        mp_net_srv_i32((int32_t)dme.fair_generation);
        mp_net_srv_u8(best);
        mp_net_srv_u8((int)best_count);

        /* Oldest first. */
        for (unsigned n = best_count; n > 0; --n) {
            write_sample(&t->ring[(t->next + HISTORY - n) % HISTORY], now);
        }

        return;
    }

    mp_net_srv_i32(0);
    mp_net_srv_u8(0);
    mp_net_srv_u8(0);
}

static void report(struct track* t, int64_t now) {
    const struct sample* s = &t->pending;
    if (now - s->ms > 60000) {
        t->pending.flags = 0;
        return;
    }
    if (!writable()) {
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: fair_drop client=%d slot=%d uid=%u reason=queue\n",
                t->client,
                t->slot,
                t->uid
            );
        }
        return;
    }
    /* Several simulation ticks can share one ms. Only the trigger gets age 0.
     * If the link was busy, omit observations made after that incident. */
    unsigned first = 0;
    while (first < t->count && t->ring[(t->next + HISTORY - first - 1) % HISTORY].ms >= s->ms) {
        first++;
    }
    unsigned n = first;
    while (n < t->count && now - t->ring[(t->next + HISTORY - n - 1) % HISTORY].ms <= 60000) {
        n++;
    }
    mp_net_srv_begin(PACKET_INTEGRITY, FAIR_CLAIM);
    mp_net_srv_i32((int32_t)dme.fair_generation);
    mp_net_srv_i32(t->session);
    mp_net_srv_u8(t->slot);
    mp_net_srv_u8(t->overlay);
    mp_net_srv_u8(t->mode);
    mp_net_srv_u8(s->flags);
    mp_net_srv_u8(n - first + 1);
    for (unsigned i = n; i > first; i--) {
        write_sample(&t->ring[(t->next + HISTORY - i) % HISTORY], s->ms);
    }
    write_sample(s, s->ms);
    mp_net_srv_end();
    next_claim = now + 2000;
    t->report_after = now + 60000;
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: fair_claim session=%d client=%d slot=%d uid=%u mask=%u samples=%u\n",
            t->session,
            t->client,
            t->slot,
            t->uid,
            s->flags,
            n - first + 1
        );
    }
    t->pending.flags = 0;
}

/* Called after func_L39_00666160 and restoration of its temporary lag stamp.
 * The playback sequence provides a freshness clock even on builds with no +4C stamp. */
void mp_fairplay_remote(int map, uint32_t player, int pending) {
    const int slot = live_slot(player);
    if (slot < 0 || map < 40 || map > 55 || GREF(uint8_t, player + 0x1A14)) {
        return;
    }
    const gaddr net = GREF(gaddr, player + 0x2558);
    const gaddr data = net ? GREF(gaddr, net + 4) : 0;
    const gaddr gs = GREF(gaddr, RAC3_MADDR(0x00241640u));
    if (!data || !gs || !GREF(int16_t, net + 0x1A2) || !GREF(int16_t, net + 0x1A6)) {
        return;
    }
    const int mode = GREF(int32_t, gs + 0x180);
    const int client = GREF(int32_t, net);
    const member* peer = mp_net_room_member_at(client);
    if (mode < 0 || mode > 2 || !peer || peer->id == srv.session || peer->away || peer->excluded
        || (!srv.admin && room.host != srv.session && peer->id != room.host)) {
        return;
    }
    struct track* t = &tracks[slot];
    const uint32_t uid = GREF(uint32_t, player);
    const int64_t now = mp_net_host_ms();
    const uint32_t seq = GREF(uint32_t, net + 0xC34);
    if (t->session != peer->id || t->uid != uid || t->overlay != map || t->mode != mode) {
        *t = (struct track){.session = peer->id,
                            .client = client,
                            .slot = slot,
                            .uid = uid,
                            .overlay = map,
                            .mode = mode,
                            .progress = now,
                            .sequence = seq};
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: fair_watch session=%d client=%d slot=%d uid=%u map=%d mode=%d\n",
                peer->id,
                client,
                slot,
                uid,
                map,
                mode
            );
        }
    }
    struct sample s =
        {.ms = now, .hp = GREF(float, data + 0x44), .ammo = GREF(uint16_t, data + 0x84)};
    memcpy(s.pos, G(player + 0xA0), sizeof s.pos);
    const int weapon = GREF(int32_t, data + 0x48);
    s.weapon = weapon > 0 && weapon < 16 ? (uint8_t)weapon : 0;
    const gaddr vehicle = GREF(gaddr, player + 0x2528);
    if (vehicle) {
        const int kind = GREF(int16_t, vehicle + 0x2FC);
        s.vehicle = kind >= 0 && kind <= 2 ? (uint8_t)(kind + 1) : 255;
    }
    if (pending && !(GREF(uint32_t, net + 0x1AC) & 2)) {
        s.context |= PLACED;
    }
    const int64_t gap = now - t->progress;
    if (server_clock.rtt > MP_STOCK_FRESH_MS || gap > MP_STOCK_FRESH_MS) {
        s.context |= DELAY;
    }
    if (gap > MP_RELAY_FRESH_MS || (uint8_t)(seq - t->sequence) > 1) {
        s.context |= LOSS;
    }
    const uint32_t clock = GREF(uint32_t, NET_BLOCK + 0x128);
    const uint32_t received = GREF(uint32_t, data + 0x4C);
    if (gap > MP_LAG_OUT_MS || (received && (int32_t)(clock - received) > MP_LAG_OUT_MS)
        || (peer->id == room.host
            && (int32_t)(clock - GREF(uint32_t, NET_BLOCK + 0x7D0)) > MP_HOST_SILENT_MS)) {
        s.context |= STALE;
    }
    if (seq != t->sequence) {
        t->progress = now;
        t->sequence = seq;
    }
    observe(t, &s);
    /* Keep one trigger per subject while another slot uses the control budget. */
    if (s.flags && now >= t->report_after && !t->pending.flags) {
        t->pending = s;
    }
    if (t->pending.flags && now >= next_claim) {
        report(t, now);
    }
    const unsigned previous = t->next;
    remember(t, &s);
    if (srv.admin && previous != t->next && writable()) {
        mp_net_srv_begin(PACKET_REPORT, 1);
        mp_net_srv_i32((int32_t)dme.fair_generation);
        mp_net_srv_i32(t->session);
        mp_net_srv_u8(t->slot);
        write_sample(&s, now);
        mp_net_srv_end();
    }
}
