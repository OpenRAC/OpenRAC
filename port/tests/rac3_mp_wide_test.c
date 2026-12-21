/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Run mp_wide.c against guest memory without loading the game. See MP_ROOMS.md section 5. */
#include <stdarg.h>
#include <stdlib.h>

#include "../game/rac3-pal/host/mp_wide.c"

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "%d: %s\n", __LINE__, #condition);                                     \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static uint8_t memory[GUEST_RAM_SIZE];
uint8_t* openrac_guest_base = memory;
static int overlay = 40;

/* Put the guest statics above all the game's tables in this small address space. */
gaddr openrac_guest_static(uint32_t bytes) {
    static gaddr next = 0x1000000;
    const gaddr data = next;

    next += (bytes + 15) & ~15u;
    CHECK(next < sizeof memory);
    return data;
}

/* Allow a test to replay a load of the exact same map. */
int openrac_game_loaded_overlay(void) {
    return overlay;
}

static int trace;
static int log_count;
static char last_log[160];

/* Capture membership changes under the game's logging switch. */
const char* openrac_env_string(const char* name) {
    return trace && !strcmp(name, "OPENRAC_RAC3_NET_LOG") ? "1" : NULL;
}

void rac3_mp_log(const char* format, ...) {
    va_list args;

    va_start(args, format);
    vsnprintf(last_log, sizeof last_log, format, args);
    va_end(args);
    log_count++;
}

/* Replay func_00199050 including the backwards pointer step across slot 8. */
static void check_leave(int slots) {
    const gaddr table = wide_base(WIDE_NET_PLAYERS);
    const uint32_t stride = 0xC70;
    const gaddr after = table + WIDE_GAME * stride + 4;
    gaddr cursor = table + rac3_mp_wide_span(0x5714);

    GREF(int, after) = 123;
    for (int i = rac3_mp_wide_bound(7); i >= 0; i--, cursor -= stride) {
        CHECK(cursor == table + i * stride + 4);
        const gaddr field = rac3_mp_wide_address(cursor, WIDE_NET_PLAYERS);

        CHECK(field == (i < 8 ? cursor : wide_ext[WIDE_NET_PLAYERS] + (i - 8) * stride + 4));
        GREF(int, field) = 0;
    }

    CHECK(cursor == table + 4 - stride);
    CHECK(GREF(int, after) == 123);
    CHECK(rac3_mp_wide_span(0x6380) == slots * (int)stride);
}

/* A reconnect, a same-map reload and a return to the results screen reset different tables. */
static void check_resets(void) {
    const gaddr request = wide_extension(WIDE_NET_SLOT_REQUESTS);
    const gaddr player = wide_extension(WIDE_NET_PLAYERS);
    const gaddr score = rac3_mp_wide_results(RES_SCORE, 8);
    const gaddr table = wide_base(WIDE_MAP_PLAYERS);
    const gaddr hero = rac3_mp_wide_address(table + 8 * 4, WIDE_MAP_PLAYERS);

    CHECK(GREF(int, request) == -1 && GREF(int, player) == -1);
    GREF(int, request) = 3;
    GREF(int, player) = 4;
    rac3_mp_wide_reset();
    CHECK(GREF(int, request) == -1 && GREF(int, player) == -1);

    GREF(int, score) = 1;
    GREF(int, hero) = 2;
    rac3_mp_wide_program_reset(overlay);
    CHECK(!GREF(int, score) && !GREF(int, hero));
    GREF(int, hero) = 2;
    overlay = -1;
    CHECK(!wide_base(WIDE_MAP_PLAYERS));
    overlay = 40;
    CHECK(wide_base(WIDE_MAP_PLAYERS) == table && !GREF(int, hero));
    GREF(int, score) = 3;
    overlay = 39;
    rac3_mp_wide_program_reset(overlay);
    CHECK(GREF(int, score) == 3);
}

/* Check the exact first, last and next row addresses used by the map code. */
static void check_rows(void) {
    const gaddr visible = rac3_mp_wide_address(0x1000, WIDE_VISIBILITY);
    const gaddr second = visible + rac3_mp_wide_address(8, WIDE_VISIBILITY_ROW);

    CHECK(second == visible + WIDE_MAX);
    CHECK(rac3_mp_wide_address(15, WIDE_SLOT_PHASE) == 7);
    CHECK(rac3_mp_wide_span(0x380) == (wide_slots - 1) * 0x80);
    CHECK(rac3_mp_wide_span(0xAB) == 0xA4 + wide_slots - 1);
    CHECK(rac3_mp_wide_span(0xE0) == wide_slots * 0x1C);
    GREF(uint8_t, visible + 8) = 1;
    CHECK(GREF(uint8_t, second) == 0);

    for (uint32_t slot = 0; slot < WIDE_MAX; slot++) {
        const gaddr bank = rac3_mp_wide_rowptr(SENS_TABLES + slot * 4);
        for (uint32_t row = 0; row < 3; row++) {
            CHECK(bank + row * 32 == SENS_TABLES + rac3_mp_wide_rowoff(slot * 4, row * 32));
        }
        GREF(int, bank) = (int)slot;
    }
    for (uint32_t slot = 0; slot < WIDE_MAX; slot++) {
        CHECK(GREF(uint32_t, rac3_mp_wide_rowptr(SENS_TABLES + slot * 4)) == slot);
    }
}

/* The local console leads its list and a removal moves the last entry.
 * Numeric successor selection has to agree between those different orders. */
static void check_owners(void) {
    const gaddr list = wide_base(WIDE_NET_CLIENT_BY_SLOT);
    const int clients[] = {9, 3, 2, 1, 4, 5, 6, 0, 8};

    wide_slots = 16;
    for (int i = 0; i < 9; i++) {
        const gaddr at = rac3_mp_wide_address(list + 4 * i, WIDE_NET_CLIENT_BY_SLOT);
        GREF(int, at) = clients[i];
    }
    GREF(int, NET_CLIENT_COUNT) = 9;
    CHECK(rac3_mp_wide_address(8, WIDE_OWNER_NEXT) == 8);
    CHECK(rac3_mp_wide_address(16, WIDE_OWNER_NEXT) == 0);
    GREF(int, NET_CLIENT_COUNT) = 8;
    CHECK(rac3_mp_wide_address(8, WIDE_OWNER_NEXT) == 9);
    CHECK(sync_turn(7) == 9);
    CHECK(rac3_mp_wide_address(0, WIDE_OWNER_NEXT) == 0);
    GREF(int, NET_CLIENT_COUNT) = 7;
    CHECK(rac3_mp_wide_address(0, WIDE_OWNER_NEXT) == 1);
    trace = 1;
    CHECK(rac3_mp_wide_address(9, WIDE_MEMBER_JOIN) == 9);
    CHECK(strstr(last_log, "wide join client=9 position=7 clients=8"));
    trace = 0;
    GREF(int, NET_CLIENT_COUNT) = 0;
    CHECK(rac3_mp_wide_address(1, WIDE_OWNER_NEXT) == 0);
    CHECK(rac3_mp_wide_address(0, WIDE_OWNER_NEXT) == UINT32_MAX);
}

/* func_L40_0053F7F0 asks the election again for every moby on every frame: one line for each
 * departed owner's answer, and again only once the live clients change. */
static void check_election_log(void) {
    const gaddr list = wide_base(WIDE_NET_CLIENT_BY_SLOT);

    wide_slots = 16;
    GREF(int, list) = 1;
    GREF(int, list + 4) = 9;
    GREF(int, NET_CLIENT_COUNT) = 2;
    GREF(int, NET_LOCAL_CLIENT) = 1;
    trace = 1;
    log_count = 0;
    for (int frame = 0; frame < 30; frame++) {
        CHECK(rac3_mp_wide_address(1, WIDE_OWNER_NEXT) == 1);
        CHECK(rac3_mp_wide_address(3, WIDE_OWNER_NEXT) == 9);
    }
    CHECK(log_count == 2);
    CHECK(strstr(last_log, "wide election owner=2 next=9 local=1 clients=2"));
    GREF(int, NET_CLIENT_COUNT) = 1;
    for (int frame = 0; frame < 30; frame++) {
        CHECK(rac3_mp_wide_address(3, WIDE_OWNER_NEXT) == 1);
    }
    CHECK(log_count == 3);
    CHECK(strstr(last_log, "wide election owner=2 next=1 local=1 clients=1"));
    rac3_mp_wide_program_reset(overlay);
    log_count = 0;
    CHECK(rac3_mp_wide_address(3, WIDE_OWNER_NEXT) == 1);
    CHECK(log_count == 1);
    trace = 0;
    GREF(int, NET_CLIENT_COUNT) = 0;
}

#ifdef RAC3_PAL
/* A match that plays on offline (func_L39_005FBF18) keeps a local player of slot 9: its NetPlayer,
 * profile byte and settings, and the room's width until a program other than level 39 loads. */
static void check_offline(void) {
    const gaddr object = openrac_guest_static(rac3_mp_wide_object_size());
    const gaddr player = rac3_mp_wide_address(
        wide_base(WIDE_NET_PLAYERS) + 9 * wide_table[WIDE_NET_PLAYERS].stride, WIDE_NET_PLAYERS
    );
    const gaddr mode = rac3_mp_wide_address(wide_base(WIDE_PLY_MODE) + 9, WIDE_PLY_MODE);
    const gaddr request =
        rac3_mp_wide_address(wide_base(WIDE_NET_SLOT_REQUESTS) + 9 * 4, WIDE_NET_SLOT_REQUESTS);

    overlay = 40;
    rac3_mp_wide_program_reset(overlay);
    rac3_mp_wide_set_slots(16);
    if (!GREF(gaddr, GS_POINTER)) {
        GREF(gaddr, GS_POINTER) = openrac_guest_static(0x1A4);
    }
    rac3_mp_wide_object_clear(object);
    rac3_mp_wide_object(object);
    strcpy((char*)G(rac3_mp_wide_settings(SETTINGS_NAME, 9)), "nine");
    GREF(int16_t, rac3_mp_wide_settings(SETTINGS_CLIENT, 9)) = 9;
    GREF(int, player) = 9;
    GREF(uint8_t, mode) = 3;
    GREF(int, request) = 5;

    /* The copy, the leave callbacks clearing a departed slot in it, the object's destruction. */
    rac3_mp_wide_keep_settings();
    CHECK(wide_object == kept_object && kept_object != object);
    GREF(int16_t, rac3_mp_wide_settings(SETTINGS_CLIENT, 10)) = -1;
    rac3_mp_wide_object_clear(object);
    rac3_mp_wide_object(0);
    rac3_mp_wide_play_offline();

    CHECK(rac3_mp_wide_offline() && rac3_mp_wide_slots() == 16);
    CHECK(GREF(int, player) == 9 && GREF(uint8_t, mode) == 3 && GREF(int, request) == -1);
    CHECK(rac3_mp_wide_settings(SETTINGS_NAME, 9) == kept_object + 16);
    CHECK(!strcmp((const char*)G(rac3_mp_wide_settings(SETTINGS_NAME, 9)), "nine"));
    CHECK(GREF(int16_t, rac3_mp_wide_settings(SETTINGS_CLIENT, 9)) == 9);

    /* The match's end loads level 39 for the results; the next program ends the hold. */
    overlay = 39;
    rac3_mp_wide_program_reset(overlay);
    CHECK(rac3_mp_wide_offline() && rac3_mp_wide_slots() == 16);
    overlay = 40;
    rac3_mp_wide_program_reset(overlay);
    CHECK(!rac3_mp_wide_offline() && rac3_mp_wide_slots() == 8 && wide_object == 0);

    /* A new room or session ends it too, without touching the new room's width. A teardown
     * that copied nothing never brings back an earlier match's copy. */
    rac3_mp_wide_set_slots(16);
    rac3_mp_wide_object(object);
    rac3_mp_wide_keep_settings();
    rac3_mp_wide_object(0);
    rac3_mp_wide_play_offline();
    CHECK(rac3_mp_wide_offline() && wide_object == kept_object);
    rac3_mp_wide_set_slots(12);
    CHECK(!rac3_mp_wide_offline() && rac3_mp_wide_slots() == 12 && wide_object == 0);
    rac3_mp_wide_set_slots(16);
    rac3_mp_wide_play_offline();
    CHECK(rac3_mp_wide_offline() && wide_object == 0);
    rac3_mp_wide_reset();
    CHECK(!rac3_mp_wide_offline() && rac3_mp_wide_slots() == 16 && GREF(int, player) == -1);

    /* A room of eight has nothing past slot 7 to hold. */
    rac3_mp_wide_set_slots(8);
    rac3_mp_wide_play_offline();
    CHECK(!rac3_mp_wide_offline());
}
#endif

/* Deliver equal low bits in reverse order, including a locally queued event. */
static void check_events(void) {
    const gaddr a = openrac_guest_static(0x5C);
    const gaddr b = openrac_guest_static(0x5C);
    const gaddr c = openrac_guest_static(0x5C);

    GREF(int, NET_LOCAL_CLIENT) = 15;
    rac3_mp_wide_address(8, WIDE_EVENT_SENDER);
    rac3_mp_wide_address(a, WIDE_EVENT_RECEIVE);
    rac3_mp_wide_address(0, WIDE_EVENT_SENDER);
    rac3_mp_wide_address(b, WIDE_EVENT_RECEIVE);
    rac3_mp_wide_address(c, WIDE_EVENT_LOCAL);
    rac3_mp_wide_address(c, WIDE_EVENT_DISPATCH);
    CHECK(rac3_mp_wide_address(7, WIDE_EVENT_CLIENT) == 15);
    rac3_mp_wide_address(b, WIDE_EVENT_DISPATCH);
    CHECK(rac3_mp_wide_address(0, WIDE_EVENT_CLIENT) == 0);
    rac3_mp_wide_address(a, WIDE_EVENT_DISPATCH);
    CHECK(rac3_mp_wide_address(0, WIDE_EVENT_CLIENT) == 8);
    CHECK(rac3_mp_wide_address(0, WIDE_EVENT_CLIENT_WORD) == 32);
}

/* Slots 0 and 8 must be separate in all three parallel tables. */
static void check_sync(void) {
    const gaddr vars = openrac_guest_static(0xB8);
    const gaddr frame = openrac_guest_static(16);

    GREF(uint32_t, frame + 8) = 0x11223344;
    rac3_mp_wide_address(frame, WIDE_PRESENCE_START);
    const gaddr cell = rac3_mp_wide_address(frame + 8, WIDE_PRESENCE);

    GREF(uint8_t, cell) = 1;
    CHECK(GREF(uint32_t, frame + 8) == 0x11223344);
    rac3_mp_wide_address(frame, WIDE_PRESENCE_START);
    CHECK(!GREF(uint8_t, cell));

    rac3_mp_wide_address(vars, WIDE_SYNC_START);
    const gaddr word = rac3_mp_wide_address(vars + 0x30 + 8 * 4, WIDE_SYNC_VALUES);
    const gaddr flag = rac3_mp_wide_address(vars + 0x50 + 8, WIDE_SYNC_FLAGS);
    const gaddr first = rac3_mp_wide_address(vars + 0x58, WIDE_SYNC_ENTRIES);
    const gaddr entry = rac3_mp_wide_address(vars + 8 * 12, WIDE_SYNC_ENTRIES) + 0x58;

    CHECK(first + 8 * 12 == entry);
    GREF(uint32_t, word) = 5;
    GREF(uint8_t, flag) = 1;
    GREF(uint32_t, entry) = 9;
    CHECK(!GREF(uint32_t, first));
    rac3_mp_wide_address(vars, WIDE_SYNC_CLEAR);
    CHECK(!GREF(uint32_t, word) && !GREF(uint8_t, flag));
    CHECK(GREF(uint32_t, entry) == 9);
    rac3_mp_wide_address(vars, WIDE_SYNC_START);
    CHECK(!GREF(uint32_t, entry));
}

/* Reproduce the update order for two push mobys, then reuse the first pVar. */
static void check_push(void) {
    const gaddr a = openrac_guest_static(PUSH_BYTES);
    const gaddr b = openrac_guest_static(PUSH_BYTES);

    GREF(int, a + 0x110) = -1;
    GREF(int, a + 0x130) = 3;
    rac3_mp_wide_address(a, WIDE_PUSH_CREATE);
    rac3_mp_wide_address(b, WIDE_PUSH_CREATE);
    rac3_mp_wide_address(a, WIDE_PUSH_VARS);
    gaddr vars = a;
    for (int i = 0; i < wide_slots; i++) {
        const uint32_t word = rac3_mp_wide_address(4 * i, WIDE_PUSH_INDEX);
        vars = rac3_mp_wide_address(vars, WIDE_PUSH_BANK);
        CHECK(word == 4 * rac3_mp_wide_address(i, WIDE_SLOT_PHASE));
        if (i == 8) {
            CHECK(vars != a && GREF(int, vars + 0x110) == -1 && GREF(int, vars + 0x130) == 3);
        }
        GREF(int, vars + word + 0x190) = i + 1;
    }
    CHECK(GREF(int, a + 0x190) == 1 && GREF(int, vars + 0x190) == 9);
    rac3_mp_wide_address(b, WIDE_PUSH_VARS);
    CHECK(!GREF(int, push_data + 0x190));
    rac3_mp_wide_address(a, WIDE_PUSH_CREATE);
    CHECK(!GREF(int, vars + 0x190));
}

/* The ninth timer would overwrite the count, even in a narrow room with churn. */
static void check_departures(void) {
    const gaddr count = 0x24CFA0;
    const gaddr timers = count - 32;
    const gaddr messages = wide_program[0].mode + 0x218;

    GREF(int, count + 4) = 27;
    for (int i = 0; i < 9; i++) {
        const gaddr mapped = rac3_mp_wide_address(count, WIDE_DEPARTURE_COUNT);
        const int index = GREF(int, mapped)++;

        CHECK(index >= 0 && index < 8);
        GREF(int, timers + index * 4) = i == 3 ? 1 : 100 + i;
        GREF(int, messages + index * 0x30) = i;
    }
    CHECK(GREF(int, count) == 8 && GREF(int, count + 4) == 27);
    CHECK(GREF(int, messages + 3 * 0x30) == 7 && GREF(int, timers + 3 * 4) == 107);
    CHECK(GREF(int, messages + 7 * 0x30) == 8);
}

/* A pair of queued channel 17 requests, separated by a hole. */
static void check_release(void) {
    const gaddr request = wide_base(WIDE_NET_SLOT_REQUESTS);
    const gaddr reply = openrac_guest_static(32);

    CHECK(rac3_mp_wide_bound(6) + 1 == wide_slots - 1);
    for (int i = 1; i >= 0; i--) {
        const gaddr client = request + (7 + i * 2) * 4;
        rac3_mp_wide_address(i, WIDE_RELEASE_ORDINAL);
        GREF(int, rac3_mp_wide_address(client, WIDE_RELEASE_STORE)) = 4;
    }
    for (int i = 0; i <= 1; i++) {
        const gaddr client = request + (7 + i * 2) * 4;
        CHECK(GREF(int, rac3_mp_wide_address(client, WIDE_RELEASE_TARGET)) == 4);
        CHECK(GREF(int, rac3_mp_wide_address(reply, WIDE_RELEASE_REPLY)) == i);
        GREF(int, rac3_mp_wide_address(client, WIDE_NET_SLOT_REQUESTS)) = -1;
    }
}

/* Talkers 0, 8 and 15 coexist without touching the next game option or mute. */
static void check_voice(void) {
    const gaddr settings = openrac_guest_static(0x1A4);
    const gaddr extra = openrac_guest_static(rac3_mp_wide_object_size());
    const gaddr decoder = wide_base(WIDE_VOICE_DECODER);
    const gaddr mute = wide_base(WIDE_VOICE_MUTE);

    GREF(gaddr, GS_POINTER) = settings;
    rac3_mp_wide_object_clear(extra);
    rac3_mp_wide_object(extra);
    CHECK(rac3_mp_wide_span(0x1C) == 60);
    CHECK(wide_object_offset(WIDE_GS_RESERVED) + 16 == 0x210);
    GREF(int, mute) = 1;
    const gaddr at = rac3_mp_wide_address(decoder + 32, WIDE_VOICE_DECODER);
    CHECK(GREF(int, at) == -1);
    GREF(int, at) = 5;
    GREF(uint8_t, settings + 0x19F) = 45;
    CHECK(rac3_mp_wide_address(1, WIDE_TALKING_READ) == 1);
    GREF(uint8_t, settings + 0x19E) = rac3_mp_wide_address(0x8101, WIDE_TALKING_WRITE);
    CHECK(rac3_mp_wide_address(1, WIDE_TALKING_READ) == 0x8101);
    CHECK(GREF(uint8_t, settings + 0x19F) == 45 && GREF(int, mute) == 1);
    const gaddr position = wide_base(WIDE_NET_SLOT_BY_CLIENT) + 8;
    GREF(uint8_t, rac3_mp_wide_address(position, WIDE_NET_SLOT_BY_CLIENT)) = 9;
    GREF(int, NET_CLIENT_COUNT) = 10;
    trace = 1;
    rac3_mp_wide_address(8, WIDE_TALKING_LEAVE);
    CHECK(strstr(last_log, "wide leave client=8 position=9 clients=9"));
    trace = 0;
    CHECK(rac3_mp_wide_address(1, WIDE_TALKING_READ) == 0x8001);
    CHECK(GREF(int, at) == -1 && GREF(int, mute) == 1);
    rac3_mp_wide_object(0);
    GREF(gaddr, GS_POINTER) = 0;
}

/* Check all five channel 5 arrays before and after a short companion. */
static void check_end(void) {
    uint8_t bytes[9 * 8];
    uint8_t snapshot[sizeof bytes];

    overlay = 40;
    rac3_mp_wide_program_reset(overlay);
    for (uint32_t i = 0; i < sizeof bytes; i++) {
        bytes[i] = (uint8_t)(i + 1);
    }
    rac3_mp_wide_end_unpack(bytes, sizeof bytes);
    memset(snapshot, 0, sizeof snapshot);
    rac3_mp_wide_end_unpack(snapshot, sizeof snapshot - 1);
    CHECK(rac3_mp_wide_end_pack(snapshot, sizeof snapshot) == sizeof bytes);
    CHECK(!memcmp(bytes, snapshot, sizeof bytes));

    const gaddr settings = openrac_guest_static(0x1A4);
    GREF(gaddr, GS_POINTER) = settings;
    const gaddr accounts = settings + 0x150;
    GREF(int, accounts + 4) = 7;
    GREF(int, rac3_mp_wide_settings(0x150, 8)) = 7;
    GREF(int, rac3_mp_wide_settings(0x150, 15)) = 8;
    CHECK(GREF(int, rac3_mp_wide_address(accounts + 32, WIDE_REMATCH)) == -1);
    CHECK(GREF(int, rac3_mp_wide_address(accounts + 60, WIDE_REMATCH)) == 8);
    GREF(int, RESULTS + RES_WINNER) = 15;
    CHECK(rac3_mp_wide_address(1, WIDE_WINNER_NAME) == rac3_mp_wide_results(0, 15));
    GREF(int, RESULTS + RES_WINNER) = 16;
    CHECK(!GREF(uint8_t, rac3_mp_wide_address(1, WIDE_WINNER_NAME)));
}

/* func_L39_006C30A0 passes names and clans as pointers. At slot eight
 * their unadjusted addresses overlap the primary clan and skin arrays. */
static void check_staging_strings(void) {
    const gaddr settings = GREF(gaddr, GS_POINTER);
    const gaddr name = settings + 8 * 16;
    const gaddr clan = settings + 0x80 + 8 * 8;
    GREF(int32_t, name) = 71;
    GREF(int32_t, clan) = 72;
    GREF(int32_t, rac3_mp_wide_address(name, WIDE_GS_NAME)) = 73;
    GREF(int32_t, rac3_mp_wide_address(clan, WIDE_GS_CLAN)) = 74;
    CHECK(GREF(int32_t, name) == 71 && GREF(int32_t, clan) == 72);
    CHECK(GREF(int32_t, rac3_mp_wide_settings(0, 8)) == 73);
    CHECK(GREF(int32_t, rac3_mp_wide_settings(0x80, 8)) == 74);
}

/* A ninth member aliases rating A in the game's layout, and FFA team
 * 15 lies beyond the native results. Verify both through the lobby sites. */
static void check_teams(void) {
    const gaddr heroes = wide_base(WIDE_MAP_PLAYERS);
    const gaddr record = RESULTS + RES_TEAMS;
    const gaddr last = record + 15 * RES_TEAM_BYTES;

    for (int i = 0; i < wide_slots; i++) {
        const gaddr player = openrac_guest_static(0x2550);
        GREF(gaddr, rac3_mp_wide_address(heroes + 4 * i, WIDE_MAP_PLAYERS)) = player;
        GREF(int, player + PLAYER_TEAM) = i < 9 ? 0 : i;
        GREF(int16_t, rac3_mp_wide_settings(SETTINGS_CLIENT, i)) = i;
        GREF(float, rac3_mp_wide_settings(SETTINGS_VALUE_A, i)) = 10 + i;
        GREF(float, rac3_mp_wide_settings(SETTINGS_VALUE_B, i)) = 20 + i;
    }
    GREF(int, RESULTS + RES_GAME_TYPE) = 2;
    GREF(int, RESULTS + RES_TEAMS + 8 * RES_TEAM_BYTES) = 19;
    GREF(uint32_t, rac3_mp_wide_address(wide_base(WIDE_MODE_SCORE) + 60, WIDE_MODE_SCORE)) = 30000;
    GREF(int16_t, rac3_mp_wide_address(wide_base(WIDE_MODE_SUICIDES) + 30, WIDE_MODE_SUICIDES)) = 0;
    rac3_mp_wide_end_results(1, NULL);
    CHECK(GREF(int, RESULTS + RES_WINNER) == 15);
    CHECK(GREF(int, RESULTS + RES_TEAMS + 8 * RES_TEAM_BYTES) == 19);
    CHECK(GREF(int, rac3_mp_wide_address(record + 0x8C, WIDE_TEAM_STATS)) == 9);
    CHECK(GREF(int, rac3_mp_wide_address(record + 32, WIDE_TEAM_IDS)) == 8);
    CHECK(GREF(float, rac3_mp_wide_address(record + 32, WIDE_TEAM_A)) == 10);
    CHECK(GREF(float, rac3_mp_wide_address(record + 64, WIDE_TEAM_A)) == 18);
    CHECK(GREF(float, rac3_mp_wide_address(record + 96, WIDE_TEAM_B)) == 28);
    CHECK(GREF(int, rac3_mp_wide_address(last, WIDE_TEAM_IDS)) == 15);
    CHECK(GREF(int, rac3_mp_wide_address(last + 0x8C, WIDE_TEAM_STATS)) == 1);
    overlay = 39;
    rac3_mp_wide_program_reset(overlay);
    CHECK(GREF(int, rac3_mp_wide_address(last, WIDE_TEAM_IDS)) == 15);
}

/* A delta can be coalesced and then replaced by a terminal event. */
static void check_damage(void) {
    const gaddr event = openrac_guest_static(0x5C);
    const gaddr stack = openrac_guest_static(16);
    const gaddr share = wide_extension(WIDE_MODE_SHARE);

    GREF(int, stack + 8) = 123;
    GREF(uint8_t, stack) = 6;
    rac3_mp_wide_address(stack, WIDE_DAMAGE_CLEAR);
    CHECK(rac3_mp_wide_scratch(stack, 0) == stack);
    GREF(uint8_t, rac3_mp_wide_scratch(stack + 8, 8)) = 3;
    const gaddr send = rac3_mp_wide_address(stack, WIDE_DAMAGE_WRITE);
    CHECK(GREF(int, stack + 8) == 123 && GREF(uint8_t, send) == 6);
    GREF(int, event) = (4 + rac3_mp_wide_bound(8)) << 4;
    GREF(uint8_t, event + 0x54) = 4;
    memcpy(G(event + 16), G(send), 16);
    rac3_mp_wide_address(stack, WIDE_DAMAGE_CLEAR);
    rac3_mp_wide_address(event, WIDE_DAMAGE_MERGE);
    GREF(uint8_t, rac3_mp_wide_scratch(stack + 8, 8)) += 4;
    rac3_mp_wide_address(event, WIDE_DAMAGE_APPLY);
    CHECK(GREF(float, share) == 3.0f);

    GREF(int, event) = 16 << 4;
    GREF(uint8_t, event + 0x54) = 0;
    memcpy(G(event + 12), G(rac3_mp_wide_address(stack, WIDE_DAMAGE_WRITE)), 16);
    rac3_mp_wide_address(event, WIDE_DAMAGE_APPLY);
    CHECK(GREF(float, share) == 10.0f && GREF(float, share + 4) == 0.0f);
    GREF(int, event) = 8 << 4;
    CHECK(rac3_mp_wide_address(event, WIDE_DAMAGE_APPLY) == event);
    GREF(int, event) = 9 << 4;
    CHECK(rac3_mp_wide_address(event, WIDE_DAMAGE_APPLY) != event);
    CHECK(GREF(float, share) == 10.0f);
}

/* Exercise the sorted HUD rows without letting a header take widget 17. */
static void check_hud(void) {
    const gaddr frame = openrac_guest_static(0x1A0);
    const gaddr groups = rac3_mp_wide_address(frame, WIDE_HUD_GROUPS);
    const gaddr members = rac3_mp_wide_address(frame + 0xC0, WIDE_HUD_MEMBERS);

    CHECK(groups != frame && members >= groups + 16 * HUD_GROUP_BYTES);
    CHECK(rac3_mp_wide_address(frame + 15 * 24 + 20, WIDE_HUD_ROW) == groups + 15 * 24 + 20);
    for (int i = 0; i < 16; i++) {
        GREF(gaddr, groups + i * HUD_GROUP_BYTES + 20) = members + i * HUD_MEMBER_BYTES;
    }
    rac3_mp_wide_address(8, WIDE_HUD_COUNT);
    CHECK(rac3_mp_wide_address(1, WIDE_HUD_HEADERS) == 1);
    rac3_mp_wide_address(16, WIDE_HUD_COUNT);
    CHECK(rac3_mp_wide_address(1, WIDE_HUD_HEADERS) == 0);

    rac3_mp_wide_address(0x3000B, WIDE_RADAR_LABEL);
    CHECK(rac3_mp_wide_address(9, WIDE_RADAR_NEXT) == 9);
    rac3_mp_wide_address(0x3000C, WIDE_RADAR_LABEL);
    CHECK(rac3_mp_wide_address(10, WIDE_RADAR_NEXT) == 16);

    const gaddr rgb = rac3_mp_wide_address(frame + 1, WIDE_TEAM_RGB) - 1;
    CHECK(rac3_mp_wide_address(frame + 2, WIDE_TEAM_RGB) == rgb + 2);
    CHECK(GREF(uint8_t, rgb + 15 * 3) == 255);
    CHECK(rac3_mp_wide_address(15 * 4, WIDE_TEAM_LABEL) < 32);
}

/* Exercise storage independently of the release's negotiated room limit. */
int main(void) {
    CHECK(rac3_mp_wide_object_size() == 0x2E0);
    rac3_mp_wide_set_slots(24);
#ifdef RAC3_PAL
    CHECK(rac3_mp_wide_slots() == 16 && rac3_mp_wide_limit() == 16);
#else
    CHECK(rac3_mp_wide_slots() == 8 && rac3_mp_wide_limit() == 8);
#endif
    rac3_mp_wide_set_slots(4);
    CHECK(rac3_mp_wide_slots() == 8);
    CHECK(rac3_mp_wide_address(16, WIDE_PENDING_INDEX) == 15);
    for (int i = WIDE_GAME; i <= WIDE_MAX; i++) {
        wide_slots = i;
        check_leave(i);
    }
    check_resets();
    check_rows();
    check_owners();
    check_election_log();
    check_events();
    check_sync();
    check_push();
    check_departures();
    check_release();
    check_voice();
    check_end();
    check_staging_strings();
    check_teams();
    check_damage();
    check_hud();
#ifdef RAC3_PAL
    check_offline();
#endif
    return 0;
}
