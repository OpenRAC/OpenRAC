/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Exercise the read-only guest boundary, wire bytes and the same observer as the
 * live game. No game or disc needed. */
#undef NDEBUG
#include <assert.h>

#include "../game/rac3-pal/host/mp_fairplay.c"

static uint8_t ram[0x300000], saved[sizeof ram], wire[1300];
uint8_t* openrac_guest_base = ram;
struct net_room_state room;
struct net_dme_state dme;
struct net_server_clock_state server_clock;
net_link srv;
net_link* tx = &srv;
static int64_t clock_ms;
static int length, sent;

int64_t mp_net_host_ms(void) {
    return clock_ms;
}

int rac3_mp_wide_slots(void) {
    return 16;
}

int mp_net_log(void) {
    return 0;
}

void rac3_mp_log(const char* fmt, ...) {
    (void)fmt;
    abort();
}

member* mp_net_room_member_at(int client) {
    return client == 2 ? &room.m[0] : NULL;
}

void mp_net_srv_begin(int packet, int op) {
    assert(packet == PACKET_INTEGRITY);
    length = 0;
    wire[length++] = (uint8_t)op;
}

void mp_net_srv_u8(int v) {
    assert(length < (int)sizeof wire && v >= 0 && v <= 255);
    wire[length++] = (uint8_t)v;
}

void mp_net_srv_i32(int32_t value) {
    for (int k = 24; k >= 0; k -= 8) {
        mp_net_srv_u8((value >> k) & 255);
    }
}

void mp_net_srv_end(void) {
    sent++;
}

static int clean;

static unsigned tick(struct track* t, struct sample s) {
    observe(t, &s);
    remember(t, &s);
    return s.flags;
}

static void normal(struct track* t, struct sample s) {
    assert(!tick(t, s));
    clean++;
}

/* p2 on d6-w40 is held out from the recorder. Include large corrections. */
static void captured(void) {
    static const int trace[][5] = {
#include "rac3_fair_trace.inc"
    };
    struct track t = {.overlay = 40};
    for (unsigned i = 0; i < sizeof trace / sizeof trace[0]; i++) {
        const int* p = trace[i];
        if (p[4]) {
            t.shots[t.shot_count++] = (struct shot){1, (uint32_t)p[4]};
        }
        normal(
            &t,
            (struct sample){.ms = p[0],
                            .pos = {p[1] / 64.f, p[2] / 64.f, p[3] / 64.f},
                            .hp = 15,
                            .ammo = 2,
                            .weapon = 1}
        );
    }
    assert(t.count == HISTORY && t.prev.ms > 60000 && t.have_trigger);
}

/* Cross every mode with every overlay, fast travel, the 5-unit vehicle
 * separation, corrections, death, respawn, input loss and legitimate triggers. */
static void golden(void) {
    for (int map = 40; map <= 55; map++) {
        for (int mode = 0; mode < 3; mode++) {
            struct track t = {.overlay = map, .mode = mode};
            for (int i = 0; i < 4000; i++) {
                struct sample s =
                    {.ms = i * 17,
                     .pos = {100 + i % 1000 * 0.55f, 100, 100},
                     .hp = 15,
                     .ammo = 2,
                     .weapon = 1};
                if (i % 1000 == 0) {
                    s.context |= PLACED;
                }
                if (i >= 500 && i < 550) {
                    s.hp = 0;
                }
                if (i == 550) {
                    s.pos[0] = 15;
                }
                if (i >= 600 && i < 900) {
                    s.hp = 1;
                }
                if (i == 600) {
                    s.pos[1] += 80;
                }
                if (i >= 1000 && i < 2000) {
                    s.vehicle = 1;
                    s.pos[2] += i % 10 * 0.5f;
                }
                if (i >= 2000 && i < 3000) {
                    s.context |= DELAY;
                }
                if (i >= 2800 && i < 2850) {
                    s.pos[0] = 50;
                    s.context |= LOSS;
                }
                if (i % 15 == 0) {
                    t.shots[t.shot_count++] = (struct shot){1, (uint32_t)(i * 250 / 15 + 83)};
                }
                normal(&t, s);
            }
            assert(t.count == 60);
        }
    }
}

/* Feed the whole retail arsenal in bursts, including duplicate clamps and
 * out-of-order callbacks. Release across timestamp wrap must still work. */
static void equipment(void) {
    for (int w = 1; w < 16; w++) {
        if (!fair_weapons[w].capacity) {
            continue;
        }
        struct track t = {.overlay = 41};
        struct sample s = {.hp = 15, .weapon = (uint8_t)w, .ammo = (uint16_t)(1u << w)};
        uint32_t stamp = UINT32_MAX - 500;
        for (int i = 0; i < 500; i++) {
            s.ms = i * 17;
            if (i > 50 && i % 40 == 0) {
                const uint32_t dt = (uint32_t)(fair_weapons[w].interval_ms + 34) * 2;
                t.shots[t.shot_count++] = (struct shot){w, stamp};
                t.shots[t.shot_count++] = (struct shot){w, stamp};
                t.shots[t.shot_count++] = (struct shot){w, stamp - 1};
                stamp += dt;
                t.shots[t.shot_count++] = (struct shot){w, stamp};
                stamp += dt;
            }
            normal(&t, s);
        }
        assert(t.have_trigger);
    }
    for (int v = 1; v <= 3; v++) {
        struct track t = {.overlay = 41};
        for (int i = 0; i < 350; i++) {
            struct sample s = {
                .ms = i * 17, .hp = 15, .vehicle = (uint8_t)v, .pos = {i * 1.6f, 0, (i % 4) * 5.f}
            };
            normal(&t, s);
            assert((t.prev.context & (RIDING | STALE)) == RIDING);
        }
    }
}

static void anomalies(void) {
    struct track t = {.overlay = 45};
    struct sample s = {.hp = 15, .weapon = 1, .ammo = 2};
    unsigned mask = 0;
    for (int i = 0; i < 170; i++) {
        s.ms = i * 20;
        s.pos[0] += 2;
        mask |= tick(&t, s);
    }
    assert(mask == SPEED);
    s.ms += 20;
    s.pos[0] += 200;
    assert(tick(&t, s) & DISPLACEMENT);
    s.context = PLACED;
    s.ms += 20;
    s.pos[0] -= 200;
    normal(&t, s);
    s.context = 0;
    s.hp = 16;
    assert(tick(&t, s) == HEALTH);
    s.hp = 15;
    s.ammo = 0;
    mask = 0;
    for (int i = 0; i < 120; i++) {
        s.ms += 20;
        if (i >= 60) {
            t.shots[t.shot_count++] = (struct shot){1, (uint32_t)(20 * i - 1300)};
        }
        mask |= tick(&t, s);
    }
    assert(mask == (AMMO | FIRE));
    t.damage = 100;
    t.credit = 3;
    assert(tick(&t, s) == DAMAGE);
}

/* Only an active opposite endpoint can be a subject. The last shot, activity
 * and placement reads leave all guest bytes intact. */
static void boundary(void) {
    const gaddr p = 0x10000, net = 0x17000, data = 0x19000, gs = 0x20000, pad = 0x30000;
    GREF(gaddr, RAC3_MADDR(0x00241640u)) = gs;
    GREF(gaddr, p + 0x2558) = net;
    GREF(int, p + 0x2544) = 9;
    GREF(int, p) = 123;
    GREF(int, net) = 2;
    GREF(gaddr, net + 4) = data;
    GREF(int16_t, net + 0x1A2) = GREF(int16_t, net + 0x1A6) = 1;
    GREF(float, data + 0x44) = 15;
    srv.stream = (void*)ram;
    srv.session = 1;
    room.in = room.started = dme.heroes_ready = 1;
    room.m[0].id = 3;
    room.host = 2;
    mp_fairplay_remote(40, p, 0);
    assert(!tracks[9].count);
    mp_fairplay_start(77);
    mp_fairplay_remote(40, p, 0);
    assert(!tracks[9].count);
    room.host = 1;
    for (int i = 0; i < 70; i++) {
        clock_ms += 1000;
        mp_fairplay_remote(40, p, 0);
    }
    clock_ms += 100;
    GREF(float, data + 0x44) = 999;
    memcpy(saved, ram, sizeof ram);
    mp_fairplay_remote(40, p, 0);
    mp_fairplay_remote(40, p, 0);
    assert(!memcmp(saved, ram, sizeof ram));
    assert(sent == 1 && length == 14 + 61 * 20 && wire[0] == 5 && wire[4] == 77 && wire[8] == 3);
    assert(wire[9] == 9 && wire[10] == 40 && wire[12] == HEALTH && wire[13] == 61);
    assert((wire[14] * 256 + wire[15]) == 59100 && wire[length - 7] == HEALTH);
    room.host = 3;
    mp_fairplay_start(78);
    GREF(float, data + 0x44) = 15;
    mp_fairplay_remote(41, p, 0);
    assert(tracks[9].count == 1 && tracks[9].session == 3);
    mp_fairplay_remote(42, p, 0);
    assert(tracks[9].overlay == 42 && tracks[9].count == 1);
    GREF(int, net + 0x1AC) = 2;
    assert(mp_fairplay_placement(p));
    GREF(int, net + 0x1AC) = 0;
    mp_fairplay_remote(42, p, 1);
    assert(tracks[9].prev.context & PLACED);
    /* Game clock and monotonic observation time are distinct. Simulate
     * host stalls, catch-up and the restored old stamp from fix_net_apply. */
    GREF(int32_t, NET_BLOCK + 0x128) = 10000;
    GREF(int32_t, NET_BLOCK + 0x7D0) = 6999;
    GREF(int32_t, data + 0x4C) = 9000;
    clock_ms += 127;
    mp_fairplay_remote(42, p, 0);
    assert((tracks[9].prev.context & (STALE | DELAY | LOSS)) == (STALE | DELAY));
    GREF(int32_t, NET_BLOCK + 0x7D0) = 10000;
    GREF(int32_t, data + 0x4C) = 2799;
    GREF(int32_t, net + 0xC34) = 2;
    mp_fairplay_remote(42, p, 0);
    assert((tracks[9].prev.context & (STALE | LOSS)) == (STALE | LOSS));
    clock_ms += 501;
    GREF(int32_t, data + 0x4C) = 10000;
    GREF(float, p + 0xA0) = 800;
    mp_fairplay_remote(42, p, 0);
    assert((tracks[9].prev.context & (LOSS | STALE)) == LOSS && sent == 1);
    /* Backpressure must never close the link or produce two zero-age rows. */
    mp_fairplay_start(79);
    mp_fairplay_remote(42, p, 0);
    srv.out_len = LINK_OUT;
    GREF(float, data + 0x44) = 16;
    mp_fairplay_remote(42, p, 0);
    assert(sent == 1 && tracks[9].pending.flags == HEALTH);
    srv.out_len = 0;
    GREF(float, data + 0x44) = 15;
    clock_ms += 200;
    mp_fairplay_remote(42, p, 0);
    assert(sent == 2 && length == 34 && wire[13] == 1 && wire[14] == 0 && wire[15] == 0);
    GREF(uint8_t, p + 0x1A14) = 1;
    GREF(gaddr, p + 0x2534) = pad;
    GREF(float, pad + 0x104) = 0.1f;
    GREF(int, p + 0x24CC) = 123;
    GREF(int, p + 0x24D0) = 1;
    GREF(int, p + 0x24D4) = 30;
    GREF(float, data + 0x44) = 0;
    memcpy(saved, ram, sizeof ram);
    dme.fair_activity = 1;
    mp_fairplay_hit(p, 15);
    assert(tracks[9].damage == 30);
    mp_fairplay_local(p);
    assert(wire[0] == 5); /* Dead time supplies no idle samples. */
    assert(!memcmp(saved, ram, sizeof ram));
    GREF(float, data + 0x44) = 15;
    memcpy(saved, ram, sizeof ram);
    mp_fairplay_local(p);
    assert(wire[0] == 6 && wire[5] == 9 && wire[6] == 1);
    mp_fairplay_start(80);
    clock_ms += 5000;
    mp_fairplay_local(p);
    assert(sent == 3 && !dme.fair_activity);
    assert(!memcmp(saved, ram, sizeof ram));
}

static void manual_window(void) {
    mp_fairplay_start(81);
    room.started = 1;
    tracks[9].session = 3;
    for (int i = 0; i < 80; ++i) {
        clock_ms = 1000 * i;
        remember(&tracks[9], &(struct sample){.ms = clock_ms, .flags = i == 79 ? HEALTH : 0});
    }
    length = 0;
    mp_fairplay_evidence(3);
    assert(length == 6 + 60 * 20 && wire[3] == 81 && wire[4] == 9 && wire[5] == 60);
    assert(wire[6] * 256 + wire[7] == 59000 && wire[length - 7] == HEALTH);
    /* The second player on that console, with fewer samples but more failed checks. */
    tracks[12].session = 3;
    remember(&tracks[12], &(struct sample){.ms = clock_ms, .flags = HEALTH});
    length = 0;
    mp_fairplay_evidence(3);
    assert(wire[4] == 9 && wire[5] == 60);
    clock_ms += 1000;
    remember(&tracks[12], &(struct sample){.ms = clock_ms, .flags = HEALTH});
    length = 0;
    mp_fairplay_evidence(3);
    assert(length == 6 + 2 * 20 && wire[4] == 12 && wire[5] == 2);
    clock_ms += 60001;
    length = 0;
    mp_fairplay_evidence(3);
    assert(length == 6 && wire[5] == 0);
    length = 0;
    mp_fairplay_evidence(12);
    assert(length == 6 && wire[3] == 0 && wire[5] == 0);
}

int main(void) {
    captured();
    golden();
    equipment();
    anomalies();
    boundary();
    manual_window();
    printf("Golden observations %d, unexpected flags 0\n", clean);
    return 0;
}
