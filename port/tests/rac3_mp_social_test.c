/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Drive the same Medius reply generator used by both discs, with no game or socket. */
#include "mp_social.h"
#include "openrac/game_host.h"
#include "openrac/player_login.h"

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "%d: %s\n", __LINE__, #condition);                                     \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

struct openrac_online_session openrac_online;
int lobby_queued;
static const char* names;
static const char* result;
static char last[128];
static uint8_t replies[32][LOBBY_REPLY_MAX];

/* The environment hook used by the existing menu walk. */
const char* openrac_env_string(const char* name) {
    CHECK(!strcmp(name, "OPENRAC_RAC3_MP_BUDDIES"));
    return names;
}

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

int main(void) {
    names = "One,Two,Three,Four,Five,Six,Seven,Eight,Nine";
    run(0xD6, 21, 0xD0, 1);
    CHECK(!last[0] && lobby_queued == 8 && get32(replies[7] + 0x1C) == 0x7007);
    names = NULL;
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
    CHECK(!strcmp(last, "invite 19"));
    result = NULL;
    run(0xC2, 0x2C, 0x1C, 0);
    CHECK(!strcmp(last, "block 19") && get32(replies[0] + M_STATUS) < 0);
    run(0x41, 21, 0x1C, 0);
    CHECK(!last[0] && get32(replies[0] + M_STATUS) < 0);
    return 0;
}
