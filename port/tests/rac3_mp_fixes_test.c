/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Multiplayer map fixes on guest memory, with stand-ins for the wrapped game functions
 * (rac3_host/mp_fixes). Dead stripping drops the wraps, whose game code is not here. No game or
 * disc needed. */
#include <stdarg.h>
#include <stdlib.h>

#include "coll_line.c"
#include "mp_fixes.c"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

struct net_dme_state dme = {.sender = -1};

#define HERO 0x1000u
#define NET 0x7000u
#define DATA 0x8000u

uint8_t* openrac_guest_base;
gaddr openrac_guest_sp;

gaddr openrac_guest_frame(uint32_t size) {
    (void)size;
    abort(); /* A multiplayer cast never allocates a clipped endpoint. */
}

/* Default fixes, with no optional logging. */
const char* openrac_env_string(const char* name) {
    (void)name;
    return NULL;
}

/* Which maps two players can share is the lobby's to know. */
void rac3_mp_ui_hold_second_player(gaddr screen) {
    (void)screen;
}

/* The independent fair-play test exercises the observation after enqueue. */
void mp_fairplay_fire(uint32_t player, int weapon, uint32_t stamp) {
    (void)player;
    (void)weapon;
    (void)stamp;
}

static int membership_changes;
static int enqueues;
static int drops;
static int clamps;
static int waits;
static int spawns;
static int destroys;

/* Enable the packet diagnostics. */
int mp_net_log(void) {
    return 1;
}

/* None of what is tested here is a setting. */
const unsigned char* openrac_game_fix(const char* key) {
    (void)key;
    CHECK(0);
    return NULL;
}

/* Count the same records as the multi-client run. */
void rac3_mp_log(const char* format, ...) {
    CHECK(strchr(format, '\n'));
    char line[256];
    va_list args;

    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    membership_changes += strstr(line, "hero_membership ") != NULL;
    enqueues += strstr(line, "gadget_enqueue ") != NULL;
    drops += strstr(line, "_drop ") != NULL;
    waits += strstr(line, "unit_wait ") != NULL;
    spawns += strstr(line, "unit_spawn ") != NULL;
    destroys += strstr(line, "unit_destroy ") != NULL;
    clamps += strstr(format, "gadget_clamp ") != NULL;
}

/* Stand in for the currently loaded map's poses and class table. */
gaddr openrac_relocate_level_data(int from, gaddr address) {
    CHECK(from == 39 && address == RAC3_LADDR(39, 0x00271500u));
    return 0x12000;
}

static int allocations;

static int allocate_moby(int oclass, int size) {
    CHECK(oclass == 50 && size == 128);
    return ++allocations;
}

static int equip(int hero) {
    CHECK(hero == HERO);
    for (int i = 0; i < 2; ++i) {
        for (int type = 50; type < 70; ++type) {
            CHECK(!fix_create_moby(40, type, 128, allocate_moby));
        }
    }

    CHECK(drops == 20 && allocations == 1);
    GREF(int16_t, CLASS_POSES + CLASS_IDS) = 50;
    CHECK(!fix_create_moby(40, 50, 128, allocate_moby));
    GREF(gaddr, CLASS_POSES + CLASS_POINTERS) = 0x20000;
    CHECK(fix_create_moby(40, 50, 128, allocate_moby) == 2);
    GREF(uint8_t, CLASS_POSES + CLASS_INDICES + 50) = 0xff;
    CHECK(!fix_create_moby(40, 50, 128, allocate_moby));
    CHECK(!fix_create_moby(40, -1, 128, allocate_moby));
    return 42;
}

/* Failed gadget equips never reserve slots. Ordinary classless creates still work. */
static void check_equip(void) {
    drops = 0;
    CHECK(fix_create_moby(40, 50, 128, allocate_moby) == 1);
    GREF(int16_t, CLASS_POSES + CLASS_IDS) = 99;
    CHECK(fix_equip(HERO, equip) == 42);
    CHECK(fix_create_moby(40, 50, 128, allocate_moby) == 3);
    CHECK(drops == 21);
    drops = 0;
}

/* A hit changes its caller's credit, kills the victim and applies an effect. */
static int hit(int player, int source) {
    GREF(int32_t, player + PLAYER_ATTACKER) = source;
    GREF(int32_t, player + PLAYER_WEAPON) = 4;
    GREF(float, DATA + NET_DATA_HIT_POINTS) = 0;
    GREF(int16_t, player + PLAYER_NO_INPUT) = 20;
    return 42;
}

/* The first hit gets credit. The next still takes effect. */
static void check_hit(void) {
    GREF(float, DATA + NET_DATA_HIT_POINTS) = 2;
    CHECK(fix_player_hit(40, HERO, 3, hit) == 42);
    CHECK(GREF(int32_t, HERO + PLAYER_ATTACKER) == 3);
    CHECK(GREF(int32_t, HERO + PLAYER_WEAPON) == 4);
    GREF(int32_t, HERO + PLAYER_WEAPON) = 6;
    GREF(int16_t, HERO + PLAYER_NO_INPUT) = 0;
    CHECK(fix_player_hit(40, HERO, 2, hit) == 42);
    CHECK(GREF(int16_t, HERO + PLAYER_NO_INPUT) == 20);
    CHECK(GREF(int32_t, HERO + PLAYER_ATTACKER) == 3);
    CHECK(GREF(int32_t, HERO + PLAYER_WEAPON) == 6);
}

/* Return the input timer seen by the player's update. */
static int read_timer(int player) {
    return GREF(int16_t, player + PLAYER_NO_INPUT);
}

/* A dead player's temporary input lock ends with the update and respects existing locks. */
static void check_input(void) {
    GREF(uint8_t, HERO + PLAYER_IS_LOCAL) = 1;
    GREF(float, DATA + NET_DATA_HIT_POINTS) = 0;
    GREF(int16_t, HERO + PLAYER_NO_INPUT) = 25;
    CHECK(fix_player_update(40, HERO, read_timer) == 25);
    GREF(int16_t, HERO + PLAYER_NO_INPUT) = 0;
    CHECK(fix_player_update(40, HERO, read_timer) == 1);
    CHECK(read_timer(HERO) == 0);
    GREF(float, DATA + NET_DATA_HIT_POINTS) = 1;
    CHECK(fix_player_update(40, HERO, read_timer) == 0);
    GREF(uint8_t, HERO + PLAYER_IS_LOCAL) = 0;
}

/* func_L39_0065F1A8 with the hero running, little stick tilt and the mine's tag (zero).
 * Only the firing flag is left to test. The direct attack has already failed on an empty hand. */
static int pending_shot(int player) {
    return GREF(uint8_t, player + 0x1A07) ? 0x22 : 0;
}

static void check_put_away(void) {
    for (int local = 0; local <= 1; local++) {
        GREF(uint8_t, HERO + PLAYER_IS_LOCAL) = local;
        GREF(gaddr, HERO + 0x748) = 0x9000;
        GREF(int32_t, HERO + 0x2448) = 0x32;
        GREF(uint8_t, HERO + 0x1A07) = 1;
        GREF(int32_t, HERO + 0x754) = 0;
        GREF(int32_t, HERO + 0x474) = 2;
        GREF(int32_t, HERO + 0x478) = 6;
        CHECK(fix_player_update(40, HERO, pending_shot) == 0x22);
        CHECK(GREF(int32_t, HERO + 0x754) == 0);

        /* Leaving (id still present), then removed. The layer can outlive the hand. */
        for (int leaving = 1; leaving >= 0; leaving--) {
            GREF(int32_t, HERO + 0x474) = leaving ? 3 : 0;
            GREF(int32_t, HERO + 0x478) = leaving ? 6 : 0;
            GREF(uint8_t, HERO + 0x1A07) = 1;
            GREF(int32_t, HERO + 0x754) = 0;
            CHECK(fix_player_update(40, HERO, pending_shot) == 0);
            CHECK(GREF(int32_t, HERO + 0x754) == 1);
            CHECK(GREF(gaddr, HERO + 0x748) == 0x9000);
        }
    }
    GREF(uint8_t, HERO + PLAYER_IS_LOCAL) = 0;
    GREF(gaddr, HERO + 0x748) = 0;
}

/* The server and the game can report departure in different frames. */
static int room_client = 10;
static int session_client = 10;

/* This fixture allocates no live hero table for the unit ownership check. */
gaddr rac3_mp_wide_hero(int slot) {
    (void)slot;
    return 0;
}

static gaddr wide_player;

gaddr rac3_mp_wide_player(int slot) {
    CHECK(slot == 0 || slot == 2);
    return wide_player;
}

int rac3_mp_wide_slots(void) {
    return 12;
}

const rac3_room_player* rac3_room_player_of(int client) {
    static rac3_room_player member;

    return client == room_client ? &member : NULL;
}

static int in_session(int client) {
    return client == session_client;
}

/* Model the leaf's channel 9 time separately from PlayerData's stamp. */
static int fresh(int player) {
    CHECK(player == HERO);
    return GREF(int32_t, NET_TIME) - 10000 < 126;
}

static int apply(int player) {
    CHECK(player == HERO);
    return GREF(int32_t, DATA + NET_DATA_RECEIVED);
}

/* Check age boundaries, wide indices, empty seats, incomplete heroes and both leave orders. */
static void check_membership(void) {
    GREF(int32_t, NET) = 10;
    GREF(int32_t, NET_TIME) = 10499;
    GREF(int32_t, DATA + NET_DATA_RECEIVED) = 500;
    CHECK(!fix_state_fresh(40, 0, fresh, in_session));
    CHECK(fix_state_fresh(40, HERO, fresh, in_session));
    CHECK(GREF(int32_t, NET_TIME) == 10499);
    GREF(int32_t, NET_TIME) = 10500;
    CHECK(!fix_state_fresh(40, HERO, fresh, in_session));
    CHECK(fix_net_apply(40, HERO, apply, in_session) == 3300);
    CHECK(GREF(int32_t, DATA + NET_DATA_RECEIVED) == 500);

    GREF(int32_t, NET_TIME) = 10001;
    room_client = -1;
    CHECK(!fix_state_fresh(40, HERO, fresh, in_session));
    CHECK(fix_net_apply(40, HERO, apply, in_session) == 500);
    room_client = 10;
    session_client = -1;
    CHECK(!fix_state_fresh(40, HERO, fresh, in_session));
    CHECK(fix_net_apply(40, HERO, apply, in_session) == 500);
    CHECK(membership_changes == 3);
    session_client = 10;
    CHECK(fix_state_fresh(40, HERO, fresh, in_session));
    CHECK(membership_changes == 4);

    GREF(gaddr, HERO + PLAYER_NET) = 0;
    CHECK(!fix_state_fresh(40, HERO, fresh, in_session));
    CHECK(fix_net_apply(40, HERO, apply, in_session) == 0);
    GREF(uint8_t, HERO + PLAYER_IS_LOCAL) = 1;
    CHECK(fix_state_fresh(40, HERO, fresh, in_session));
    GREF(uint8_t, HERO + PLAYER_IS_LOCAL) = 0;
    GREF(int32_t, NET_NO_WAIT) = 1;
    CHECK(fix_state_fresh(40, HERO, fresh, in_session));
    CHECK(!fix_state_fresh(40, 0, fresh, in_session));
    GREF(int32_t, NET_NO_WAIT) = 0;
    GREF(gaddr, HERO + PLAYER_NET) = NET;
}

#define PAD 0x9000u
#define BOX (HERO + 0x1A40u)
#define MESSAGE 0xA000u

static int set_delay(int pad, int delay) {
    GREF(int32_t, pad + PAD_DELAY) = delay;
    return delay;
}

/* The game takes the first free entry, copies the message and inserts it at the empty head. */
static float enqueue(int box, int type, int stamp, int gadget, int slot, int message) {
    const int count = GREF(uint8_t, box + GADGET_COUNT);

    (void)gadget;
    (void)slot;

    if (count < 10) {
        const gaddr event = box + 0x40u + count * 0x50u;

        CHECK(!GREF(gaddr, box + GADGET_HEAD));

        if (stamp == -1) {
            stamp = GREF(int32_t, NET_TIME) + GREF(int32_t, PAD + PAD_DELAY) * 20;
        }

        GREF(int32_t, event + GADGET_EVENT_TIME) = stamp;
        GREF(uint8_t, event + 3) = (uint8_t)type;
        GREF(gaddr, box + GADGET_HEAD) = event;
        GREF(uint8_t, box + GADGET_COUNT)++;

        if (message) {
            memcpy(G(event + GADGET_MESSAGE), G(message), 36);
        } else {
            GREF(int32_t, event + GADGET_MESSAGE + GADGET_EVENT_TIME) = stamp;
        }
    }

    return 3.5f;
}

/* A remote enqueue must leave the caller's wire data unchanged. */
static void receive_event(int type, int stamp) {
    GREF(int32_t, MESSAGE + GADGET_EVENT_TIME) = stamp;
    CHECK(fix_gadget_event(40, BOX, type, stamp, 5, 0, MESSAGE, enqueue) == 3.5f);
    CHECK(GREF(int32_t, MESSAGE + GADGET_EVENT_TIME) == stamp);
}

/* Check the own shot at once with its sent lead, reverse and equal remote stamps, outliers, and a full queue. */
static void check_events(void) {
    GREF(gaddr, BOX + GADGET_PLAYER) = HERO;
    GREF(gaddr, HERO + PLAYER_PAD) = PAD;
    GREF(int32_t, NET_TIME) = 10000;
    CHECK(!fix_pad_delay(40, PAD, 5, set_delay));
    CHECK(!fix_pad_delay(40, PAD + 0x800, 2, set_delay));
    CHECK(fix_gadget_event(40, BOX, 1, -1, -1, 0, 0, enqueue) == 3.5f);
    CHECK(!GREF(int32_t, PAD + PAD_DELAY));
    /* All games of a match must say the same, or the server ends it. */
    CHECK(rac3_mp_fix_flags() == 3);

    const gaddr own = GREF(gaddr, BOX + GADGET_HEAD);
    CHECK(GREF(int32_t, own + GADGET_EVENT_TIME) == 10000);
    CHECK(GREF(int32_t, own + GADGET_MESSAGE + GADGET_EVENT_TIME) == 10100);

    GREF(gaddr, BOX + GADGET_HEAD) = 0;
    GREF(uint8_t, BOX + GADGET_COUNT) = 0;
    receive_event(2, 10090);
    receive_event(1, 10060);
    receive_event(2, 10060);
    receive_event(1, 9800);
    receive_event(4, 500000);
    const int stamps[] = {9800, 10000, 10060, 10060, 10090};
    const int types[] = {1, 4, 1, 2, 2};
    gaddr node = GREF(gaddr, BOX + GADGET_HEAD);

    for (int i = 0; i < 5; ++i) {
        CHECK(node);
        CHECK(GREF(int32_t, node + GADGET_EVENT_TIME) == stamps[i] - SHOT_EARLY_MS);
        CHECK(GREF(int32_t, node + GADGET_MESSAGE + GADGET_EVENT_TIME) == stamps[i]);
        CHECK(GREF(uint8_t, node + 3) == types[i]);
        node = GREF(gaddr, node + GADGET_NEXT);
    }

    CHECK(!node && clamps == 1 && !drops);

    for (int i = 0; i < 6; ++i) {
        receive_event(1, 10000);
    }

    CHECK(GREF(uint8_t, BOX + GADGET_COUNT) == 10 && drops == 1 && enqueues == 11);
}

/* Channel 7's pending list, two creates, a group and an active unit's private inbox. */
#define HEAD 0xB000u
#define FIRST 0xC000u
#define SECOND 0xC090u
#define GROUP 0xC120u
#define UNIT 0xD000u
#define MOBY 0xE000u

static int registered;
static int consumed;
static int groups;
static int recycled;

static int find_class(int type) {
    return type == 0x109F || (registered && type == 0x1A1B) ? 1 : -1;
}

static int find_unit(int uid) {
    return uid == 42 ? UNIT : 0;
}

static int allocate_node(int head) {
    return GREF(gaddr, head);
}

/* Simulate the pending and active-unit allocations inside func_L39_0066C110. */
static int receive(int a0, int a1, int a2, int message) {
    (void)a0;
    (void)a1;
    (void)a2;
    fix_unit_allocate(
        find_unit(GREF(int32_t, message + UNIT_UID)) ? UNIT + 0x38 : HEAD, allocate_node
    );
    return 32;
}

static void receive_create(int uid) {
    GREF(int32_t, FIRST + UNIT_UID) = uid;
    CHECK(fix_unit_receive(40, 0, 0, 0, FIRST, receive, find_unit, find_class) == 32);
}

/* A stand-in for func_L39_0066C3C8. Return the successor and overwrite the old next. */
static int recycle(int node, int head) {
    gaddr link = (gaddr)head;

    while (GREF(gaddr, link) != (gaddr)node) {
        CHECK(GREF(gaddr, link));
        link = GREF(gaddr, link) + UNIT_NEXT;
    }

    GREF(gaddr, link) = GREF(gaddr, node + UNIT_NEXT);
    GREF(gaddr, node + UNIT_NEXT) = 0;
    ++recycled;
    return GREF(gaddr, link);
}

/* A visible due create without a handler would spin here in func_L39_0066BBB8. */
static int pending(void) {
    gaddr node = GREF(gaddr, HEAD);

    while (node) {
        const int kind = GREF(int32_t, node + UNIT_TYPE);

        if ((kind != 0 && kind != 3) || GREF(int32_t, node + UNIT_TIME) > GREF(int32_t, NET_TIME)) {
            node = GREF(gaddr, node + UNIT_NEXT);
            continue;
        }

        if (kind == 0) {
            CHECK(find_class(GREF(int32_t, node + UNIT_CLASS)) >= 0);
            ++consumed;
        } else {
            ++groups;
        }

        node = recycle(node, HEAD);
    }

    return 7;
}

/* Simulate the decoded parameters and the active entry after attaching a level moby. */
static gaddr attach(int type, int uid, int owner, int local, gaddr index) {
    CHECK((type == SHOCK_DROID || type == BALL_BOT) && uid == 123 && owner == 3 && index == 100);
    GREF(uint16_t, MOBY + MOBY_OCLASS) = type;
    GREF(gaddr, MOBY + MOBY_UNIT) = local ? UNIT + UNIT_STRIDE : UNIT;
    const gaddr unit = GREF(gaddr, MOBY + MOBY_UNIT);
    GREF(int32_t, unit) = uid;
    GREF(int32_t, unit + UNIT_OWNER) = owner;
    GREF(uint8_t, unit + UNIT_ACTIVE) = 1;
    return MOBY;
}

static void destroy(gaddr moby) {
    CHECK(moby == MOBY);
    GREF(uint8_t, UNIT + UNIT_ACTIVE) = 0;
}

/* Verify deferral, later registration, expiration, and traversal past both kinds of node. */
static void check_units(void) {
    drops = 0;
    GREF(gaddr, HEAD) = FIRST;
    GREF(gaddr, FIRST + UNIT_NEXT) = GROUP;
    GREF(gaddr, GROUP + UNIT_NEXT) = SECOND;
    GREF(int32_t, GROUP + UNIT_TYPE) = 3;
    GREF(int32_t, FIRST + UNIT_TIME) = 1000;
    GREF(int32_t, FIRST + UNIT_CLASS) = 0x1A1B;
    GREF(int32_t, SECOND + UNIT_CLASS) = 0x109F;
    GREF(int32_t, NET_TIME) = 1000;
    GREF(gaddr, UNIT + 0x38) = SECOND;
    receive_create(123);
    receive_create(42);
    CHECK(waits == 1);
    GREF(int32_t, FIRST + UNIT_UID) = 123;
    CHECK(create_stamp(40, 123) == 1000);
    CHECK(fix_unit_pending(40, pending, find_class, recycle) == 7);
    CHECK(consumed == 1 && groups == 1 && recycled == 2 && !drops);
    CHECK(GREF(gaddr, HEAD) == FIRST && !GREF(int32_t, FIRST + UNIT_TYPE));
    registered = 1;
    CHECK(fix_unit_attach(40, 0x1A1B, 123, 3, 0, 100, attach) == MOBY);
    fix_unit_destroy(40, MOBY, destroy);
    CHECK(!GREF(uint8_t, UNIT + UNIT_ACTIVE));
    CHECK(spawns == 1 && destroys == 1);
    CHECK(fix_unit_pending(40, pending, find_class, recycle) == 7);
    CHECK(consumed == 2 && !GREF(gaddr, HEAD) && !drops);

    registered = 0;
    GREF(gaddr, HEAD) = SECOND;
    GREF(gaddr, SECOND + UNIT_NEXT) = FIRST;
    GREF(int32_t, SECOND + UNIT_TIME) = 6001;
    GREF(int32_t, NET_TIME) = 6000;
    CHECK(fix_unit_pending(40, pending, find_class, recycle) == 7);
    CHECK(GREF(gaddr, HEAD) == SECOND && !GREF(gaddr, SECOND + UNIT_NEXT));
    CHECK(drops == 1 && consumed == 2 && recycled == 4);
    GREF(int32_t, NET_TIME) = 6001;
    CHECK(fix_unit_pending(40, pending, find_class, recycle) == 7);
    CHECK(consumed == 3 && !GREF(gaddr, HEAD));
    receive_create(123);
    CHECK(drops == 2);
}

#define VARS 0xF000u

/* Stand in for the first consumer of the hover phase. */
static void motion(gaddr moby) {
    CHECK(moby == MOBY);
    GREF(float, VARS + DROID_PHASE) += 0.25f;
}

static int draws;
static int range_low;
static int ball_ticks;

static int range_draw(int low, int high) {
    ++draws;
    return draws & 1 ? low : high;
}

/* Reproduce the caller's timer store on each disc. */
static void ball_update(gaddr moby) {
    CHECK(moby == MOBY);
    const int value = fix_ball_timer(40, range_low, 600, range_draw);
#ifdef RAC3_PAL
    ball_ticks = (value * 5 + 2) / 6;
#else
    ball_ticks = value;
#endif
}

/* Same create on two consoles with different local slots, times and unrelated RNG draws. */
static void check_movement(void) {
    GREF(gaddr, HEAD) = FIRST;
    GREF(gaddr, MOBY + MOBY_VARS) = VARS;
    float phase = 0;
    int timers[32];

    for (int local = 0; local < 2; ++local) {
        GREF(int32_t, NET_TIME) = 1010 + 200 * local;
        CHECK(fix_unit_attach(40, SHOCK_DROID, 123, 3, local, 100, attach) == MOBY);
        GREF(float, VARS + DROID_PHASE) = local ? -0.1f : 0.7f;
        fix_droid_motion(40, MOBY, motion);

        if (!local) {
            phase = GREF(float, VARS + DROID_PHASE);
        }

        CHECK(GREF(float, VARS + DROID_PHASE) == phase);
        fix_droid_motion(40, MOBY, motion);
        CHECK(GREF(float, VARS + DROID_PHASE) == phase + 0.25f);
        CHECK(fix_unit_attach(40, BALL_BOT, 123, 3, local, 100, attach) == MOBY);
        draws = local;

        for (int i = 0; i < 32; ++i) {
            range_low = i & 1 ? 480 : 580;
            fix_ball_update(MOBY, ball_update);
            const int ticks = ball_ticks;
            CHECK(ticks >= range_low && ticks <= 600);

            if (!local) {
                timers[i] = ticks;
            }

            CHECK(ticks == timers[i]);
        }

        CHECK(draws == local + 32);
        CHECK(fix_ball_timer(40, 480, 600, range_draw) == (local ? 600 : 480));
    }

    GREF(int32_t, NET_NO_WAIT) = 1;
    GREF(float, VARS + DROID_PHASE) = 1.0f;
    CHECK(fix_unit_attach(40, SHOCK_DROID, 123, 3, 0, 100, attach) == MOBY);
    fix_droid_motion(40, MOBY, motion);
    CHECK(GREF(float, VARS + DROID_PHASE) == 1.25f);
    GREF(int32_t, NET_NO_WAIT) = 0;
}

/* The guest query would overwrite the hit record even on a clipped ray. */
static int cast(int from, int to, int flags, int moby, int x) {
    CHECK(from == 0x100 && to == 0x110 && !flags && moby == 42 && x == 7);
    GREF(int, 0x120) = 1;
    return 1;
}

static void check_collision(void) {
    GREF(float, 0x110) = 500;
    GREF(float, 0x114) = -492;
    CHECK(rac3_coll_line(40, cast, 0x100, 0x110, 0, 42, 7));
    GREF(int, 0x120) = 23;
    GREF(float, 0x118) = 0.25f;
    CHECK(!rac3_coll_line(40, cast, 0x100, 0x110, 0, 42, 7));
    CHECK(GREF(int, 0x120) == 23);
}

#define MINE 0x30000u
#define MINE_VARS 0x30100u
#define MINE_EVENT 0x30200u
#define RAY 0x30300u
#define RAY_VARS 0x30400u

static gaddr thrown; /* the mine the shot list holds, 0 for none */
static int game_mine_events;

static gaddr find_mine(int player, int shot) {
    CHECK(player == 2 && shot == 77);
    return thrown;
}

static void game_mine_event(gaddr event) {
    CHECK(event == MINE_EVENT);
    ++game_mine_events;
}

/* A mine of player 2 at x, in the given state. */
static void put_mine(float x, int state) {
    memset(openrac_guest_base + MINE, 0, 0x200);
    GREF(gaddr, MINE + MOBY_VARS) = MINE_VARS;
    GREF(float, MINE + MOBY_POSITION) = x;
    GREF(uint8_t, MINE + MOBY_STATE) = (uint8_t)state;
    GREF(float, MINE_VARS + 8u) = -0.1f;
    GREF(int16_t, MINE_VARS + MINE_ARM_TIMER) = 9;
}

static void mine_event(int type, float x) {
    GREF(float, MINE_EVENT) = x;
    GREF(int32_t, MINE_EVENT + MINE_EVENT_TYPE) = type;
    GREF(uint32_t, MINE_EVENT + MINE_EVENT_KEY) = 2u << 16 | 77u;
    fix_mine_event(40, MINE_EVENT, game_mine_event, find_mine);
}

/* Whether the mine was put at x, at rest and with its time to land started again. */
static int put_down_at(float x) {
    return GREF(float, MINE + MOBY_POSITION) == x && GREF(float, MINE_VARS + 8u) == 0.0f
           && GREF(uint8_t, MINE + MOBY_STATE) == MINE_FLYING
           && GREF(int16_t, MINE_VARS + MINE_ARM_TIMER) == MINE_ARM_TICKS
           && GREF(uint8_t, MINE + MOBY_EXPLODE) == 0;
}

static void game_mine_flight(gaddr moby) {
    CHECK(moby == MINE);
}

/* The mine's ticks left to land after its update, from one. */
static int flight(int state) {
    put_mine(9.0f, state);
    GREF(int16_t, MINE_VARS + MINE_ARM_TIMER) = 1;
    fix_mine_flight(40, MINE, game_mine_flight);
    return GREF(int16_t, MINE_VARS + MINE_ARM_TIMER);
}

/* Only another player's mine in the air is kept flying. */
static void check_mine_flight(void) {
    wide_player = HERO;
    GREF(uint8_t, HERO + PLAYER_IS_LOCAL) = 0;
    CHECK(flight(MINE_FLYING) == MINE_FLIGHT_HELD);
    CHECK(flight(0) == 1 && flight(MINE_FLYING | MINE_SETTLED) == 1);
    GREF(uint8_t, HERO + PLAYER_IS_LOCAL) = 1;
    CHECK(flight(MINE_FLYING) == 1);
    wide_player = 0;
    CHECK(flight(MINE_FLYING) == 1);
}

/* A copy goes where its thrower's mine landed, now or once it is thrown. */
static void check_mines(void) {
    thrown = MINE;
    GREF(int32_t, NET_TIME) = 10000;

    /* In the air and far away, armed at rest a little off, then at rest close by. */
    put_mine(9.0f, MINE_FLYING);
    mine_event(MINE_LANDED, 20.0f);
    CHECK(put_down_at(20.0f));
    put_mine(18.0f, MINE_FLYING | MINE_SETTLED | 2);
    mine_event(MINE_LANDED, 20.0f);
    CHECK(put_down_at(20.0f));
    put_mine(19.75f, MINE_FLYING | MINE_SETTLED);
    mine_event(MINE_LANDED, 20.0f);
    CHECK(GREF(float, MINE + MOBY_POSITION) == 19.75f);

    /* After a target, carried, exploding or being removed: left alone. */
    put_mine(9.0f, MINE_FLYING | MINE_SETTLED | MINE_HOMING);
    mine_event(MINE_LANDED, 20.0f);
    put_mine(9.0f, MINE_FLYING | MINE_SETTLED);
    GREF(gaddr, MINE_VARS + MINE_CARRIER) = HERO;
    mine_event(MINE_LANDED, 20.0f);
    CHECK(GREF(float, MINE + MOBY_POSITION) == 9.0f);
    put_mine(9.0f, MINE_FLYING);
    GREF(uint8_t, MINE + MOBY_EXPLODE) = 1;
    mine_event(MINE_LANDED, 20.0f);
    CHECK(GREF(float, MINE + MOBY_POSITION) == 9.0f);
    put_mine(9.0f, MINE_FLYING);
    GREF(int32_t, MINE_VARS + MINE_LAUNCH_TICK) = -2;
    mine_event(MINE_LANDED, 20.0f);
    CHECK(GREF(float, MINE + MOBY_POSITION) == 9.0f);

    /* The game's own code takes every other event of a mine that is here. */
    CHECK(game_mine_events == 0);
    mine_event(MINE_EXPLODED, 20.0f);
    mine_event(0x20, 20.0f);
    CHECK(game_mine_events == 2);

    /* An explosion far from the mine at rest counts only from its thrower's console. */
    wide_player = HERO;
    GREF(int32_t, NET + NET_PLAYER_CLIENT) = 3;
    put_mine(9.0f, MINE_FLYING | MINE_SETTLED);
    dme.sender = 1;
    mine_event(MINE_EXPLODED, 20.0f);
    CHECK(game_mine_events == 2);
    mine_event(MINE_EXPLODED, 11.0f);
    dme.sender = 3;
    mine_event(MINE_EXPLODED, 20.0f);
    dme.sender = 1;
    put_mine(9.0f, MINE_FLYING | MINE_SETTLED | MINE_HOMING);
    mine_event(MINE_EXPLODED, 20.0f);
    CHECK(GREF(float, MINE + MOBY_POSITION) == 9.0f);

    /* One in the air explodes in the place of the event, unless it is only taken away. */
    put_mine(9.0f, MINE_FLYING);
    mine_event(MINE_EXPLODED, 20.0f);
    CHECK(GREF(float, MINE + MOBY_POSITION) == 20.0f && GREF(float, MINE_VARS + 8u) == 0.0f);
    put_mine(9.0f, MINE_FLYING);
    GREF(int32_t, MINE_EVENT + MINE_EVENT_QUIET) = 1;
    mine_event(MINE_EXPLODED, 20.0f);
    CHECK(GREF(float, MINE + MOBY_POSITION) == 9.0f && game_mine_events == 7);
    dme.sender = -1;

    /* Landed before it was thrown here. */
    thrown = 0;
    mine_event(MINE_LANDED, 30.0f);
    early_mines_due(40, find_mine);
    thrown = MINE;
    put_mine(9.0f, MINE_FLYING);
    early_mines_due(40, find_mine);
    CHECK(put_down_at(30.0f));
    put_mine(9.0f, MINE_FLYING);
    early_mines_due(40, find_mine);
    CHECK(GREF(float, MINE + MOBY_POSITION) == 9.0f);

    /* Landed and exploded before it was thrown here: the last word counts. */
    for (int quiet = 0; quiet < 2; ++quiet) {
        thrown = 0;
        GREF(int32_t, MINE_EVENT + MINE_EVENT_QUIET) = 0;
        mine_event(MINE_LANDED, 30.0f);
        GREF(int32_t, MINE_EVENT + MINE_EVENT_QUIET) = quiet;
        mine_event(MINE_EXPLODED, 32.0f);
        thrown = MINE;
        put_mine(9.0f, MINE_FLYING);
        early_mines_due(40, find_mine);
        CHECK(GREF(int32_t, MINE_VARS + MINE_LAUNCH_TICK) == (quiet ? MINE_REMOVE_QUIETLY : 0));
        CHECK(GREF(uint8_t, MINE + MOBY_EXPLODE) == !quiet);
        CHECK(GREF(float, MINE + MOBY_POSITION) == (quiet ? 9.0f : 32.0f));
    }

    /* Too old, and from a match before (the clock started again). */
    for (int i = 0; i < 2; ++i) {
        thrown = 0;
        GREF(int32_t, NET_TIME) = 10000;
        mine_event(MINE_LANDED, 30.0f);
        GREF(int32_t, NET_TIME) = i ? 100 : 10001 + EARLY_MINE_MS;
        thrown = MINE;
        put_mine(9.0f, MINE_FLYING);
        early_mines_due(40, find_mine);
        GREF(int32_t, NET_TIME) = 10000;
        early_mines_due(40, find_mine);
        CHECK(GREF(float, MINE + MOBY_POSITION) == 9.0f);
    }

    /* A full table lets its oldest go. */
    memset(g_early_mines, 0, sizeof g_early_mines);

    for (int i = 0; i <= EARLY_MINE_EVENTS; ++i) {
        GREF(int32_t, NET_TIME) = 10000 + i;
        GREF(uint32_t, MINE_EVENT + MINE_EVENT_KEY) = (uint32_t)i;
        keep_mine_event(MINE_EVENT);
    }

    CHECK(g_early_mines[0].key == EARLY_MINE_EVENTS && g_early_mines[1].key == 1);
    memset(g_early_mines, 0, sizeof g_early_mines);
}

static int sounds_played;
static gaddr ray_next_target;

static int play_sound(int sound, int flags, gaddr moby) {
    CHECK(flags == 0 && moby != 0 && sound >= 0);
    return ++sounds_played;
}

/* The ray's update as the game's: at zero it plays the end sound. */
static void ray_update(gaddr ray) {
    if (ray_next_target != 0) {
        GREF(gaddr, RAY_VARS + MORPH_TARGET) = ray_next_target;
        GREF(float, RAY_VARS + MORPH_LEFT) = 0.0f;
        ray_next_target = 0;
    }

    fix_moby_sound(40, 1, 0, ray, play_sound);
    fix_moby_sound(40, MORPH_END_SOUND, 0, MINE, play_sound);

    if (GREF(gaddr, RAY_VARS + MORPH_TARGET) != 0 && GREF(float, RAY_VARS + MORPH_LEFT) <= 0.0f) {
        fix_moby_sound(40, MORPH_END_SOUND, 0, ray, play_sound);
    }
}

/* Runs one update and returns whether the end sound played: two others always do. */
static int end_sound(void) {
    sounds_played = 0;
    fix_morph_ray(RAY, ray_update);
    CHECK(sounds_played >= 2);
    return sounds_played - 2;
}

/* The end sound plays once a target. */
static void check_morph_sound(void) {
    GREF(gaddr, RAY + MOBY_VARS) = RAY_VARS;
    GREF(uint8_t, RAY + MOBY_STATE) = 1;
    CHECK(end_sound() == 0);
    ray_next_target = HERO;
    CHECK(end_sound() == 1);
    CHECK(end_sound() == 0);
    CHECK(end_sound() == 0);
    ray_next_target = NET;
    CHECK(end_sound() == 1);
    CHECK(end_sound() == 0);

    /* Let go of, then drained again. */
    GREF(gaddr, RAY_VARS + MORPH_TARGET) = 0;
    CHECK(end_sound() == 0);
    ray_next_target = NET;
    CHECK(end_sound() == 1);

    /* Outside the ray's update nothing is held back. */
    sounds_played = 0;
    fix_moby_sound(40, MORPH_END_SOUND, 0, RAY, play_sound);
    CHECK(sounds_played == 1);
}

/* ---- A flag's carrier ---- */
void rac3_mp_playback_update(int map, gaddr player, void (*game)(gaddr), void (*apply_pad)(gaddr)) {
    (void)map;
    (void)apply_pad;
    game(player);
}

static int told_in_update;

static void read_told(gaddr player) {
    (void)player;
    told_in_update = GREF(int32_t, RAY_VARS + DATA_HELD);
}

/* What the game is told a remote player holds. Its data keeps what the packet said. */
static int told(int flag, int held, int said) {
    GREF(gaddr, HERO + PLAYER_NET) = NET;
    GREF(gaddr, NET + NET_PLAYER_DATA) = RAY_VARS;
    GREF(int32_t, RAY_VARS + DATA_HELD) = said;
    GREF(gaddr, HERO + PLAYER_FLAG) = flag ? RAY : 0;
    GREF(int32_t, HERO + PLAYER_HELD) = held;
    GREF(uint8_t, HERO + PLAYER_WANTS_WRENCH) = 0;
    fix_remote_update(40, HERO, read_told, NULL);
    CHECK(GREF(int32_t, RAY_VARS + DATA_HELD) == said);
    return told_in_update;
}

static void check_flag_hand(void) {
    const int gun = 1;

    CHECK(told(0, GADGET_WRENCH, gun) == gun);
    CHECK(!GREF(uint8_t, HERO + PLAYER_WANTS_WRENCH));

    /* An old packet names the gun. */
    CHECK(told(1, GADGET_WRENCH, gun) == GADGET_WRENCH);
    CHECK(!GREF(uint8_t, HERO + PLAYER_WANTS_WRENCH));

    /* An empty hand takes the wrench out. */
    CHECK(told(1, 0, GADGET_WRENCH) == 0);
    CHECK(GREF(uint8_t, HERO + PLAYER_WANTS_WRENCH) == 1);

    CHECK(told(1, GADGET_WRENCH, GADGET_HYPERSHOT) == GADGET_HYPERSHOT);
    CHECK(!GREF(uint8_t, HERO + PLAYER_WANTS_WRENCH));
}

/* ---- Vehicles ---- */
static int vehicle_sends, vehicle_off_path;

/* The game's own rule: off the path, and 67 ms after the last send. */
static void move_vehicle(gaddr vehicle, int now) {
    if (vehicle_off_path && now >= GREF(int32_t, vehicle + VEHICLE_SENT) + 0x43) {
        GREF(int32_t, vehicle + VEHICLE_SENT) = now;
        vehicle_sends++;
    }
}

static int vehicle_second(void) {
    vehicle_sends = 0;

    for (int i = 0; i < 60; i++) {
        fix_vehicle_motion(RAY, 100000 + i * 1000 / 60, move_vehicle);
    }

    return vehicle_sends;
}

static void check_vehicle_sends(void) {
    GREF(int32_t, RAY + VEHICLE_SENT) = 99990;
    CHECK(vehicle_second() == 0);
    CHECK(GREF(int32_t, RAY + VEHICLE_SENT) == 99990);

    vehicle_off_path = 1;
    CHECK(vehicle_second() >= 19 && vehicle_sends <= 30);
}

/* ---- Node turrets ---- */
static float turret_damage;
static int turret_thinks, turret_destroyed;

static void turret_update(gaddr turret) {
    (void)turret;
}

static int turret_think(gaddr turret, int skip) {
    const gaddr vars = GREF(gaddr, turret + MOBY_VARS);
    float* const health = &GREF(float, vars + TURRET_HEALTH);

    CHECK(!skip && GREF(int32_t, vars + TURRET_NEXT_LOOK) == INT32_MAX);
    turret_thinks++;
    *health = fmaxf(*health - turret_damage, 0);
    turret_destroyed += *health == 0;

    return 0;
}

static gaddr turret_guber(gaddr turret) {
    (void)turret;
    return NET;
}

static float turret_after(float damage) {
    turret_damage = damage;
    fix_turret_update(40, RAY, turret_update, turret_think, turret_guber);

    return GREF(float, RAY_VARS + TURRET_HEALTH);
}

/* A console that is not in charge counts the hits and never destroys the turret. */
static void check_turret(void) {
    GREF(gaddr, RAY + MOBY_VARS) = RAY_VARS;
    GREF(uint8_t, RAY + MOBY_STATE) = 1;
    GREF(float, RAY_VARS + TURRET_HEALTH) = 20;
    GREF(int32_t, RAY_VARS + TURRET_NEXT_LOOK) = 77;
    GREF(int32_t, RAY_VARS + TURRET_DEAD) = 0;
    GREF(int32_t, NET_ME) = 1;
    GREF(int32_t, NET + GUBER_IN_CHARGE) = 0;

    CHECK(turret_after(0) == 20);
    CHECK(turret_after(5) == 15);
    CHECK(turret_after(500) == TURRET_LEAST);
    CHECK(turret_after(5) == TURRET_LEAST);
    CHECK(turret_destroyed == 0 && turret_thinks == 4);
    CHECK(GREF(int32_t, RAY_VARS + TURRET_NEXT_LOOK) == 77);

    /* In charge, and destroyed: the game's own code alone. */
    GREF(int32_t, NET + GUBER_IN_CHARGE) = 1;
    turret_after(5);
    GREF(int32_t, NET + GUBER_IN_CHARGE) = 0;
    GREF(int32_t, RAY_VARS + TURRET_DEAD) = 1;
    turret_after(5);
    CHECK(turret_thinks == 4);
}

int main(void) {
    openrac_guest_base = calloc(1, GUEST_RAM_SIZE);
    CHECK(openrac_guest_base != NULL);
    GREF(gaddr, HERO + PLAYER_NET) = NET;
    GREF(gaddr, NET + NET_PLAYER_DATA) = DATA;
    check_collision();
    check_equip();
    check_hit();
    check_input();
    check_put_away();
    check_membership();
    check_events();
    check_units();
    check_movement();
    check_mines();
    check_mine_flight();
    check_morph_sound();
    check_flag_hand();
    check_vehicle_sends();
    check_turret();
    free(openrac_guest_base);
    return 0;
}
