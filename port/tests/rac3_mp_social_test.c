/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Drive the same Medius reply generator used by both discs, with no game or socket. */
#include "mp_social.h"
#include "openrac/game_host.h"
#include "openrac/player_login.h"
#include "openrac/social.h"

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "%d: %s\n", __LINE__, #condition);                                     \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

struct openrac_online_session openrac_online;
int lobby_queued;
static const char* result;
static char last[128];
static uint8_t replies[32][LOBBY_REPLY_MAX];

int openrac_player_social(const char* command, char* answer, size_t capacity) {
    snprintf(last, sizeof last, "%s", command);
    if (!result) {
        return 0;
    }
    CHECK(strlen(result) < capacity);
    strcpy(answer, result);
    return 1;
}

int mp_net_log(void) {
    return 0;
}

void rac3_mp_log(const char* fmt, ...) {
    (void)fmt;
}

int32_t mp_net_login_id(void) {
    return 42;
}

/* Keep the list terminator and default status as in mp_lobby.c. */
void mp_net_lobby_start(uint8_t* reply, const lobby_reply* r, const uint8_t* req, int32_t status) {
    memset(reply, 0, r->size);
    memcpy(reply, req, 21);
    put32(reply + M_STATUS, status);
    if (r->list) {
        put32(reply + r->size - 4, 1);
    }
}

void mp_net_lobby_push(int cls, int type, const uint8_t* body, size_t size) {
    CHECK(cls == 1 && type != 0 && size <= LOBBY_REPLY_MAX && lobby_queued < 32);
    memcpy(replies[lobby_queued++], body, size);
}

static int refreshed;

/* The game list hides rooms by the new block list (mp_filters.c). */
void mp_filters_refresh_blocks(void) {
    refreshed++;
}

static uint8_t request[256] = "message";

/* Dispatch a single disc request with the sizes in MP_PROTOCOL. */
static void run(int type, int length, int reply_size, int is_list) {
    const lobby_reply entry = {1, type, 1, type + 1, reply_size, is_list};
    lobby_queued = 0;
    last[0] = 0;
    CHECK(mp_social_request(&entry, request, length));
    CHECK(lobby_queued > 0 && !strcmp((const char*)replies[0], "message"));
    if (is_list) {
        for (int i = 0; i < lobby_queued; i++) {
            CHECK(get32(replies[i] + reply_size - 4) == (i == lobby_queued - 1));
        }
    }
}

/* Decode a full v2 page. No truncated prefix may replace a good snapshot. */
static void test_profile(void) {
    char page[] = "42 1 "
                  "02abababababababababababababababababababababababababababababababab04004e69636b01"
                  "01000032000000000000003c0000000000000046000000000000006400000000000000010c003132"
                  "33343536616263646566010101010101010101010101010101010101010101010101010101010101"
                  "010101010600506c61796572010000005a0000000000000001010800496e206c6f62627909006369"
                  "74793a37373730010306000001020202020202020202020202020202020202020202020202020202"
                  "02020202020600506c61796572020000000103030303030303030303030303030303030303030303"
                  "030303030303030303030600506c6179657203000000010404040404040404040404040404040404"
                  "0404040404040404040404040404040600506c617965720400000005050505050505050505050505"
                  "050505050505050505050505050505050505059600000000000000020900636974793a3737373006"
                  "00414243443233010500426f6c747302005233050048656c6c6f0600000001010101010101010101"
                  "01010101010101010101010101010101010101010101010101010101010101010101010101010101"
                  "0101010101010101010101010101010600506c617965720100000000010202020202020202020202"
                  "0202020202020202020202020202020202020202020600506c617965720b00486f76656e20476f72"
                  "67653c0000000000000004000000020000000105006661763a31010800726563656e743a32010202"
                  "0202020202020202020202020202020202020202020202020202020202028c01";
    result = page;
    CHECK(openrac_social_refresh());
    const openrac_social_profile* p = openrac_social_read();
    CHECK(p && !strcmp(p->tag, "ABAB") && p->backup && p->devices[0].current);
    CHECK(p->friends[0].platform == 2 && p->friends[0].input == 5 && p->friends[0].joinable);
    CHECK(p->inbox[0].kind == OPENRAC_SOCIAL_GAME && !strcmp(p->inbox[0].code, "ABCD23"));
    CHECK(!strcmp(p->clan.tag, "R3") && p->clan.message_id == 6);
    CHECK(p->players[0].games == 4 && p->players[0].wins == 2 && p->players[0].played == 60);
    CHECK(!strcmp(p->recent[0], "recent:2") && !strcmp(p->favourites[0], "fav:1"));
    openrac_social_bind(23, p->blocks[0].key);
    CHECK(openrac_social_blocked(openrac_social_key(23)));
    CHECK(openrac_social_settings(p->outgoing[0].key)->volume == 140);
    CHECK(!openrac_social_set_voice("bad", 201, 0));
    CHECK(!openrac_social_add("bad\n"));
    for (size_t i = strlen(page); i; i--) {
        page[i - 1] = 0;
        CHECK(!openrac_social_refresh());
        CHECK(openrac_social_read()->players[0].wins == 2);
    }
    openrac_social_clear();
    CHECK(!openrac_social_read() && !*openrac_social_key(23));
    result = "";
    CHECK(openrac_social_activity("Lobby", "h:1", 1, 2, 5, ""));
    CHECK(!strcmp(last, "activity2 4c6f626279 683a31 1 3 6 0"));
    CHECK(openrac_social_activity("Lobby", "", 0, -1, -1, ""));
    CHECK(!strcmp(last, "activity2 4c6f626279 0 0 0 0 0"));
    CHECK(!openrac_social_activity("Lobby", "", 1, 2, 5, ""));
    CHECK(!openrac_social_activity("Lobby", "", 0, -1, 5, ""));
    CHECK(!openrac_social_activity("Lobby", "", 0, -1, -1, "Linux"));
    CHECK(!openrac_social_activity("Lobby", "", 0, 4, 1, ""));
    result = NULL;
    last[0] = 0;
}

int main(void) {
    test_profile();
    result = "19 1 4e69636b,20 0 412042";
    run(0xD6, 21, 0xD0, 1);
    CHECK(!strcmp(last, "buddies") && lobby_queued == 2);
    CHECK(get32(replies[0] + 0x40) == 1 && get32(replies[1] + 0x40) == 0);
    CHECK(!strcmp((char*)replies[1] + 0x20, "A B"));
    run(0xC0, 0x26, 0x48, 1);
    CHECK(!strcmp(last, "ignored") && get32(replies[1] + 0x1C) == 20);
    run(0xDA, 0x24, 0x1DC, 1);
    CHECK(!strcmp(last, "members 42") && get32(replies[0] + 0x1C) == 19);
    result = "9 0 426f6c7473";
    run(0x64, 0x30, 0x118, 1);
    CHECK(!strcmp((char*)replies[0] + 0x28, "Bolts"));
    result = "1 1 41,2 0 3";
    run(0xD6, 21, 0xD0, 1);
    CHECK(lobby_queued == 1 && get32(replies[0] + M_STATUS) == M_NO_RESULT);
    result = "11 77 426f6c7473 4e69636b 1";
    run(0x7C, 0x30, 0x170, 1);
    CHECK(get32(replies[0] + 0x44) == 42 && get32(replies[0] + 0x1C) == 11);
    CHECK(!strcmp((char*)replies[0] + 0x48, "Nick"));
    put32(request + 0x2C, 11);
    run(0x58, 0x30, 0x168, 0);
    CHECK(!strcmp(last, "clanId 11") && !strcmp((char*)replies[0] + 0x20, "Bolts"));
    result = "51 3 11 11 77 426f6c7473 4e69636b 0,92 12 3 12 41 41 42 0";
    put32(request + 0x28, 3);
    run(0x82, 0x3C, 0x1C4, 0);
    CHECK(lobby_queued == 2 && !strcmp(last, "challenges 0"));
    CHECK(get32(replies[0] + 0x1BC) == 0 && get32(replies[0] + 0x1C0) == 51);
    CHECK(get32(replies[1] + 0x1BC) == 1 && get32(replies[1] + 0x1C0) == 92);
    result = NULL;
    run(0x58, 0x30, 0x168, 0);
    CHECK(!last[0] && !strcmp((char*)replies[0] + 0x20, "Bolts"));
    result = "19 0 4e69636b";
    run(0x7A, 0x30, 0x114, 1);
    CHECK(!strcmp(last, "clanSent") && !strcmp((char*)replies[0] + 0x20, "Nick"));
    result = "13 6869";
    run(0x7E, 0x30, 0xF0, 1);
    CHECK(get32(replies[0] + 0x1C) == 13 && !strcmp((char*)replies[0] + 0x20, "hi"));
    put32(request + 0x28, 13);
    memcpy(request + 0x2C, "go", 3);
    run(0x70, 0xF4, 0x1C, 0);
    CHECK(!strcmp(last, "edit 13 676f"));
    run(0x70, 0x30, 0x1C, 0);
    CHECK(!last[0] && get32(replies[0] + M_STATUS) < 0);
    result = "19 4e69636b";
    memcpy(request + 0x26, "Nick", 5);
    run(0x17, 0x46, 0x20, 0);
    CHECK(!strcmp(last, "lookup 4e69636b"));
    CHECK(get32(replies[0] + 0x18) == 19 && get32(replies[0] + 0x1C) == 0);
    openrac_online.count = 1;
    openrac_online.members[0].game_id = MEMBER_SESSION_IDS | 5;
    openrac_online.members[0].account = 19;
    put32(request + 0x28, MEMBER_SESSION_IDS | 5);
    run(0x3F, 0x2C, 0x1C, 0);
    CHECK(!strcmp(last, "invite 19") && !refreshed);
    run(0xC2, 0x2C, 0x1C, 0);
    CHECK(!strcmp(last, "block 19") && refreshed == 1);
    result = NULL;
    run(0xC2, 0x2C, 0x1C, 0);
    CHECK(!strcmp(last, "block 19") && get32(replies[0] + M_STATUS) < 0 && refreshed == 1);
    run(0x41, 21, 0x1C, 0);
    CHECK(!last[0] && get32(replies[0] + M_STATUS) < 0);
    return 0;
}
