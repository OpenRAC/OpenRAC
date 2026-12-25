/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Multiplayer map fixes on guest memory, with stand-ins for the wrapped game functions. Compile
 * this translation unit with the PAL game include paths and dead stripping (-Wl,-dead_strip on
 * macOS, -ffunction-sections -fdata-sections -Wl,--gc-sections on Linux). No game or disc needed. */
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

/* Enable the packet diagnostics and the default pad option. */
int mp_net_log(void) {
    return 1;
}

const unsigned char* openrac_game_fix(const char* key) {
    static const unsigned char enabled = 1;

    CHECK(strcmp(key, "fix_mp_input_delay") == 0);
    return &enabled;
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

/* The server and the game can report departure in different frames. */
static int room_client = 10;
static int session_client = 10;

/* This fixture allocates no live hero table for the unit ownership check. */
gaddr rac3_mp_wide_hero(int slot) {
    (void)slot;
    return 0;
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

/* Check the local lead, reverse and equal remote stamps, outliers, and a full queue. */
static void check_events(void) {
    GREF(gaddr, BOX + GADGET_PLAYER) = HERO;
    GREF(gaddr, HERO + PLAYER_PAD) = PAD;
    GREF(int32_t, NET_TIME) = 10000;
    CHECK(!fix_pad_delay(40, PAD, 5, set_delay));
    CHECK(!fix_pad_delay(40, PAD + 0x800, 2, set_delay));
    CHECK(fix_gadget_event(40, BOX, 1, -1, -1, 0, 0, enqueue) == 3.5f);
    CHECK(!GREF(int32_t, PAD + PAD_DELAY));
    CHECK(GREF(int32_t, GREF(gaddr, BOX + GADGET_HEAD) + GADGET_EVENT_TIME) == 10100);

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
        CHECK(GREF(int32_t, node + GADGET_EVENT_TIME) == stamps[i]);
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

int main(void) {
    openrac_guest_base = calloc(1, GUEST_RAM_SIZE);
    CHECK(openrac_guest_base != NULL);
    GREF(gaddr, HERO + PLAYER_NET) = NET;
    GREF(gaddr, NET + NET_PLAYER_DATA) = DATA;
    check_collision();
    check_equip();
    check_hit();
    check_input();
    check_membership();
    check_events();
    check_units();
    check_movement();
    free(openrac_guest_base);
    return 0;
}
