/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Direct hits between two consoles over a simulated connection. Each console has its own guest
 * memory and its own copy of the module's state, and a few lines stand in for the game's queue. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

#include "mp_hits.c"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%s, line %d: %s\n", g_case, __LINE__, #c);                            \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define HERO(slot) (0x10000u + 0x4000u * (unsigned)(slot))
#define BODY(slot) (0x1000u + 0x100u * (unsigned)(slot))
#define GUN 0x2000u /* the shooter's weapon */
#define NET(slot) (0x3000u + 0x10u * (unsigned)(slot))
#define CAR 0x5000u
#define CAR_BODY 0x5800u
#define UID(slot) (0x100 + (slot))
#define RECORD 0x4000u
#define MEMORY 0x20000u
#define FRAME_MS (1000.0 / 60)

uint8_t* openrac_guest_base;
net_link srv = {.state_repeat = 1};
struct net_room_state room;

static const char* g_case = "start";
static double g_now;
static int g_team_mates;
static int g_players = 2; /* slot 2 is the target console's second player */

/* Two consoles: slot 0 is the target's, slot 1 the shooter's. */
static struct console {
    uint8_t* memory;
    __typeof__(hits) state;
} consoles[2];

static int g_console;

/* What the target's game queued for its player. */
static struct {
    int hits;
    gaddr source;
    float damage, push[4];
    double total;
    uint32_t flags;
} queued;

static struct {
    double due;
    struct claim claim;
} wire[4096];

static int g_sent, g_read;
static double g_way;

int mp_net_log(void) {
    return 0;
}

void rac3_mp_log(const char* format, ...) {
    (void)format;
}

int64_t mp_net_host_ms(void) {
    return 1000 + (int64_t)g_now;
}

gaddr mp_net_map_player(int slot) {
    return slot < g_players ? HERO(slot) : 0;
}

member* mp_net_room_member_at(int index) {
    return &room.m[index];
}

void mp_net_send_claim(int32_t target, const uint8_t* claim, size_t length) {
    CHECK(target == 10 && length == sizeof(struct claim) && g_console == 1);
    wire[g_sent].due = g_now + g_way;
    memcpy(&wire[g_sent++].claim, claim, length);
}

/* The game's own functions. */
static void queue(gaddr moby, gaddr record) {
    CHECK(moby == (GREF(gaddr, HERO(0) + HERO_VEHICLE) ? CAR_BODY : BODY(0)));
    queued.hits++;
    queued.source = GREF(gaddr, record + RECORD_SOURCE);
    queued.damage = GREF(float, record + RECORD_DAMAGE);
    queued.total += queued.damage;
    queued.flags = GREF(uint32_t, record + RECORD_FLAGS);
    memcpy(queued.push, G(record + RECORD_PUSH), sizeof queued.push);
}

static int attacker(int player, int moby, int keep) {
    (void)keep;

    if (g_team_mates) {
        return 0;
    }

    if ((gaddr)moby == GUN) {
        GREF(int32_t, player + HERO_WEAPON) = GREF(int32_t, GUN);
        GREF(int32_t, player + HERO_ATTACKER) = UID(1);
    } else if ((gaddr)moby == BODY(1)) {
        GREF(int32_t, player + HERO_ATTACKER) = UID(1);
    }

    return 1;
}

static const struct mp_hits_map k_map = {queue, attacker};

static void turn_to(int console) {
    consoles[g_console].state = hits;
    g_console = console;
    hits = consoles[console].state;
    openrac_guest_base = consoles[console].memory;
}

static void begin(const char* name, double way, int weapon) {
    g_case = name;
    g_way = way;
    g_now = g_sent = g_read = g_team_mates = 0;
    memset(&queued, 0, sizeof queued);
    memset(&hits, 0, sizeof hits);
    room.m[0] = (member){.id = 10};
    room.m[1] = (member){.id = 20};

    for (int c = 0; c < 2; c++) {
        memset(&consoles[c].state, 0, sizeof hits);
        memset(consoles[c].memory, 0, MEMORY);
        openrac_guest_base = consoles[c].memory;

        for (int slot = 0; slot < 3; slot++) {
            GREF(int32_t, HERO(slot)) = UID(slot);
            GREF(int32_t, HERO(slot) + HERO_SLOT) = slot;
            GREF(gaddr, HERO(slot) + HERO_MOBY) = BODY(slot);
            GREF(gaddr, HERO(slot) + HERO_NET) = NET(slot);
            GREF(uint8_t, HERO(slot) + HERO_IS_LOCAL) = (slot == 1) == c;
            GREF(int32_t, NET(slot)) = slot == 1;
        }

        GREF(int32_t, GUN) = weapon;
        /* Words the module must not touch. */
        GREF(int32_t, HERO(0) + HERO_ATTACKER) = 77;
        GREF(int32_t, HERO(0) + HERO_WEAPON) = 5;
    }

    g_console = 0;
    openrac_guest_base = consoles[0].memory;
}

/* The target runs along x at 12 units a second, and the shooter runs after it. */
static void place(double at_ms) {
    GREF(float, HERO(0) + HERO_POSITION) = (float)(100 + at_ms * 0.012);
    GREF(float, HERO(0) + HERO_POSITION + 4) = 200;
    GREF(float, HERO(0) + HERO_POSITION + 8) = 50;
    GREF(float, HERO(1) + HERO_POSITION) = (float)(104 + at_ms * 0.012);
    GREF(float, HERO(1) + HERO_POSITION + 4) = 200;
    GREF(float, HERO(1) + HERO_POSITION + 8) = 50;
}

/* One hit of the shooter's weapon on this console. Returns what the game would do. */
static int hit(void) {
    const gaddr target = GREF(gaddr, HERO(0) + HERO_VEHICLE) ? CAR_BODY : BODY(0);

    memset(G(RECORD), 0, RECORD_BYTES);
    GREF(float, RECORD + RECORD_PUSH) = 0.5f;
    GREF(int32_t, RECORD + RECORD_PUSHED) = 1;
    GREF(gaddr, RECORD + RECORD_SOURCE) = GUN;
    GREF(uint32_t, RECORD + RECORD_FLAGS) = 0x10001;
    GREF(float, RECORD + RECORD_DAMAGE) = 2;

    const int go_on = rac3_mp_hits_queue(&k_map, target, RECORD);

    CHECK(
        GREF(int32_t, HERO(0) + HERO_ATTACKER) == 77 && GREF(int32_t, HERO(0) + HERO_WEAPON) == 5
    );

    if (go_on && g_console == 0) {
        queue(target, RECORD);
    }

    return go_on;
}

/* One frame on both consoles. The shooter sees the target `behind` ms late. */
static void frame(double behind, int shooter_hits, int target_hits) {
    turn_to(1);
    place(g_now - behind);
    rac3_mp_hits_update(&k_map, HERO(1));

    if (shooter_hits) {
        hit();
    }

    turn_to(0);
    place(g_now);

    for (; g_read < g_sent && wire[g_read].due <= g_now; g_read++) {
        rac3_mp_hits_receive((const uint8_t*)&wire[g_read].claim, sizeof(struct claim));
    }

    if (target_hits) {
        hit();
    }

    rac3_mp_hits_update(&k_map, HERO(0));
    g_now += FRAME_MS;
}

static void frames(int n, double behind) {
    while (n--) {
        frame(behind, 0, 0);
    }
}

/* The shooter hits, the target's own copy misses: every hit counts, once. */
static void check_good_lines(void) {
    static const int weapons[] = {HIT_BULLET, HIT_SHOTGUN, HIT_LAVA, HIT_WRENCH};

    for (size_t w = 0; w < 4; w++) {
        for (int way = 0; way <= 150; way += 25) {
            begin("good line", way, weapons[w]);
            frames(100, way + 80);

            for (int i = 0; i < 20; i++) {
                frame(way + 80, 1, 0);
                frames(19, way + 80);
            }

            frames(60, way + 80);
            CHECK(queued.hits == 20 && queued.damage == 2 && queued.push[0] == 0.5f);
            CHECK(queued.flags == 0x10001 && hits.from[1].claims && !hits.from[1].late);
        }
    }
}

/* Both consoles see each hit: it counts once, also the first one. */
static void check_both(void) {
    for (int way = 0; way <= 150; way += 50) {
        begin("both see it", way, HIT_BULLET);
        frames(100, way + 80);

        for (int i = 0; i < 20; i++) {
            frame(way + 80, 1, 1);
            frames(39, way + 80);
        }

        CHECK(queued.hits == 20);
        CHECK(queued.source == GUN);
    }
}

/* An older game sends no claims: everything stays as it was. */
static void check_older(void) {
    begin("older shooter", 50, HIT_BULLET);

    for (int i = 0; i < 20; i++) {
        frame(130, 0, 1);
    }

    CHECK(queued.hits == 20 && !g_sent);
    srv.state_repeat = 0;
    begin("older server", 50, HIT_BULLET);
    frame(130, 1, 1);
    CHECK(queued.hits == 1 && !g_sent);
    srv.state_repeat = 1;
}

/* The shooter hits the vehicle the target drives. One the target has left is not hit any more. */
static void check_vehicle(void) {
    begin("vehicle", 50, HIT_BULLET);
    frames(100, 130);

    for (int c = 0; c < 2; c++) {
        turn_to(c);
        GREF(gaddr, HERO(0) + HERO_VEHICLE) = CAR;
        GREF(gaddr, CAR + VEHICLE_MOBY) = CAR_BODY;
        GREF(gaddr, CAR + VEHICLE_DRIVER) = HERO(0);
    }

    for (int i = 0; i < 10; i++) {
        frame(130, 1, 1);
        frames(39, 130);
    }

    CHECK(queued.hits == 10 && g_sent == 10);
    frame(130, 1, 0);
    turn_to(0);
    GREF(gaddr, HERO(0) + HERO_VEHICLE) = 0;
    frames(20, 130);
    CHECK(queued.hits == 10 && !hits.count);
}

/* Two players of one console in a vehicle: a hit on it is one hit. */
static void check_riders(void) {
    begin("riders", 50, HIT_BULLET);
    g_players = 3;

    for (int c = 0; c < 2; c++) {
        turn_to(c);
        GREF(gaddr, HERO(0) + HERO_VEHICLE) = GREF(gaddr, HERO(2) + HERO_VEHICLE) = CAR;
        GREF(gaddr, CAR + VEHICLE_MOBY) = CAR_BODY;
        GREF(gaddr, CAR + VEHICLE_DRIVER) = HERO(0);
        GREF(gaddr, CAR + VEHICLE_GUNNER) = HERO(2);
    }

    frames(100, 130);

    for (int i = 0; i < 10; i++) {
        frame(130, 1, 1);
        frames(39, 130);
    }

    CHECK(queued.hits == 10 && g_sent == 10);
    g_players = 2;
}

/* A line that gets bad and good again under fire. Both consoles see every hit, this one's copy some
 * time before or after the claim, and each counts once. */
static void check_changes(void) {
    for (int apart = -100; apart <= 100; apart += 20) {
        double copies[200];
        int fired = 0, seen = 0;

        begin("changing line", 60, HIT_BULLET);
        frames(100, 140);

        for (int i = 0; i < 1200; i++) {
            g_way = i / 200 % 2 ? 420 : 60;

            const int fire = i % 9 == 0;

            if (fire) {
                copies[fired++] = g_now + g_way + apart;
            }

            const int copy = seen < fired && copies[seen] <= g_now;

            seen += copy;
            frame(g_way + 80, fire, copy);
        }

        g_way = 60;

        for (int i = 0; i < 60; i++) {
            const int copy = seen < fired && copies[seen] <= g_now;

            seen += copy;
            frame(140, 0, copy);
        }

        CHECK(seen == fired && queued.hits == fired);
    }
}

/* A player who is hit still hits: the target's last claim does not hide its own console's shots. */
static void check_while_hurt(void) {
    begin("while hurt", 50, HIT_BULLET);
    frames(100, 130);
    turn_to(1);
    hits.credit = GUN;
    hit();
    CHECK(g_sent == 1);

    turn_to(0);
    hits.credit = GUN;
    hits.from[1].claims = 1;
    CHECK(!hit());
}

/* With too much delay the target's console decides again, and the claims count no more. A good line
 * gives the decision back. */
static void check_late(void) {
    begin("late", 400, HIT_BULLET);
    frames(100, 480);

    for (int i = 0; i < 10; i++) {
        frame(480, 1, 0);
        frames(9, 480);
    }

    frames(60, 480);
    CHECK(!queued.hits && hits.from[1].late);

    for (int i = 0; i < 10; i++) {
        frame(480, 0, 1);
    }

    CHECK(queued.hits == 10);
    g_way = 30;

    for (int i = 0; i < 10; i++) {
        frame(110, 1, 1);
        frames(39, 110);
    }

    CHECK(queued.hits == 20 && !hits.from[1].late);
}

/* The weapon's moby is unknown here, so the shooter's body stands in and the weapon is told. */
static void check_credit(void) {
    begin("credit", 40, HIT_SHOTGUN);
    frames(100, 120);
    turn_to(0);
    GREF(int32_t, GUN) = HIT_BULLET; /* the shooter has changed the weapon already */
    frame(120, 0, 0);
    turn_to(1);
    GREF(int32_t, GUN) = HIT_SHOTGUN;
    frame(120, 1, 0);

    for (int i = 0; i < 10 && !queued.hits; i++) {
        frame(120, 0, 0);
    }

    CHECK(queued.hits == 1 && queued.source == BODY(1));
    rac3_mp_hits_credit(HERO(0), BODY(1));
    CHECK(GREF(int32_t, HERO(0) + HERO_WEAPON) == HIT_SHOTGUN);
    GREF(int32_t, HERO(0) + HERO_WEAPON) = 5;
    frame(120, 0, 0);
    rac3_mp_hits_credit(HERO(0), BODY(1));
    CHECK(GREF(int32_t, HERO(0) + HERO_WEAPON) == 5);
}

/* A target at an impossible place, a wrench from far away, team mates and explosions. */
static void check_refused(void) {
    begin("refused", 20, HIT_BULLET);
    frames(100, 100);
    turn_to(1);
    frame(100, 1, 0);
    wire[0].claim.seen[1] = 300;
    frames(10, 100);
    CHECK(!queued.hits);

    begin("wrench from afar", 20, HIT_WRENCH);
    frames(100, 100);
    turn_to(0);
    frame(100, 1, 0);
    wire[0].claim.seen[0] = 130;
    frames(10, 100);
    CHECK(!queued.hits);

    begin("team mates", 20, HIT_BULLET);
    g_team_mates = 1;
    frame(100, 1, 1);
    CHECK(!g_sent && queued.hits == 1);

    begin("rocket", 20, 4);
    frame(100, 1, 1);
    CHECK(!g_sent && queued.hits == 1);
}

/* The lava gun hits on every frame but claims at most 20 times a second. */
static void check_stream(void) {
    begin("stream", 20, HIT_LAVA);
    frames(60, 100);

    for (int i = 0; i < 60; i++) {
        frame(100, 1, 0);
    }

    CHECK(g_sent >= 14 && g_sent <= 21);

    /* A vehicle gets the damage of every frame, also of those after the last claim. */
    begin("stream on a vehicle", 20, HIT_LAVA);
    frames(60, 100);

    for (int c = 0; c < 2; c++) {
        turn_to(c);
        GREF(gaddr, HERO(0) + HERO_VEHICLE) = CAR;
        GREF(gaddr, CAR + VEHICLE_MOBY) = CAR_BODY;
        GREF(gaddr, CAR + VEHICLE_DRIVER) = HERO(0);
    }

    for (int i = 0; i < 61; i++) {
        frame(100, 1, 0);
    }

    frames(20, 100);
    CHECK(queued.total == 61 * 2 && queued.hits <= 24);

    /* The line stops for a moment, and the claims come at once. The game keeps one a frame. */
    for (int i = 0; i < 12; i++) {
        g_way = i ? 0 : 200;
        frame(100, 1, 0);
    }

    for (int i = 0; i < 30; i++) {
        const int before = queued.hits;

        frame(100, 0, 0);
        CHECK(queued.hits <= before + 1);
    }

    CHECK(queued.total == 73 * 2);

    /* A swing of the wrench is one hit on a player. */
    begin("swing", 20, HIT_WRENCH);
    frames(60, 100);

    for (int swing = 0; swing < 5; swing++) {
        for (int i = 0; i < 8; i++) {
            frame(100, 1, 0);
        }

        frames(20, 100);
    }

    CHECK(queued.hits == 5);
}

static void check_forms(void) {
    begin("forms", 0, HIT_BULLET);

    const struct claim good = {.shooter = 1, .weapon = HIT_BULLET, .damage = 3, .seen = {1, 2, 3}};
    struct claim c = good;

    CHECK(rac3_mp_hits_valid((uint8_t*)&c, sizeof c));
    CHECK(!rac3_mp_hits_valid((uint8_t*)&c, sizeof c - 1));

#define REFUSED(field, value)                                                                      \
    c = good;                                                                                      \
    c.field = value;                                                                               \
    CHECK(!rac3_mp_hits_valid((uint8_t*)&c, sizeof c))
    REFUSED(target, ROOM_MAX);
    REFUSED(shooter, 0);
    REFUSED(weapon, 4);
    REFUSED(damage, 3.5f);
    REFUSED(flags, 8);
    REFUSED(damage, 0);
    REFUSED(damage, NAN);
    REFUSED(push[2], INFINITY);
    REFUSED(seen[0], -1);
    REFUSED(seen[1], NAN);

    /* A shotgun does more, and only a vehicle gets the hits of several frames in one claim. */
    c = good;
    c.weapon = HIT_SHOTGUN;
    c.damage = 15;
    CHECK(rac3_mp_hits_valid((uint8_t*)&c, sizeof c));
    c.weapon = HIT_LAVA;
    CHECK(!rac3_mp_hits_valid((uint8_t*)&c, sizeof c));
    c.what = CLAIM_VEHICLE;
    CHECK(rac3_mp_hits_valid((uint8_t*)&c, sizeof c));

    /* Nobody shoots faster than the weapon, and a player of another console is not hurt here. */
    for (int i = 0; i < 100; i++) {
        rac3_mp_hits_receive((const uint8_t*)&good, sizeof good);
    }

    CHECK(hits.count == 10);
    g_now += 1000;

    for (int i = 0; i < 100; i++) {
        rac3_mp_hits_receive((const uint8_t*)&good, sizeof good);
    }

    CHECK(hits.count == 20);
    c = good;
    c.shooter = 0;
    c.target = 1;
    rac3_mp_hits_receive((const uint8_t*)&c, sizeof c);
    CHECK(hits.count == 20);
}

int main(void) {
    /* Up to the scratchpad's end. Only the pages that are used take memory. */
    for (int c = 0; c < 2; c++) {
        consoles[c].memory = mmap(
            NULL,
            GUEST_SCRATCHPAD + GUEST_SCRATCHPAD_SIZE,
            PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANON | MAP_NORESERVE,
            -1,
            0
        );
        CHECK(consoles[c].memory != MAP_FAILED);
    }

    check_good_lines();
    check_both();
    check_older();
    check_vehicle();
    check_riders();
    check_changes();
    check_while_hurt();
    check_late();
    check_credit();
    check_refused();
    check_stream();
    check_forms();
    return 0;
}
