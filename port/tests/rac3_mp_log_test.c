/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's online lines (rac3-pal/host/mp_log.c) as the port's log takes them: a line
 * written in parts goes once its newline comes, "[warning]" ones as warnings and the rest as
 * notable events, each without its "[...] ", and one longer than the buffer goes in pieces. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp_log.h"
#include "openrac/game_host.h"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static char said[8][2048];
static char kind[8];
static int count;

static void take(char k, const char* message) {
    CHECK(count < 8);
    kind[count] = k;
    snprintf(said[count], sizeof said[count], "%s", message);
    count++;
}

void openrac_game_warn(const char* message) {
    take('w', message);
}

void openrac_game_note(const char* message) {
    take('i', message);
}

int main(void) {
    rac3_mp_log("[info] rac3: online: session %d\n", 7);
    CHECK(count == 1 && kind[0] == 'i' && strcmp(said[0], "rac3: online: session 7") == 0);

    rac3_mp_log("[warning] rac3: online: lost the game server%s\n", " and its party");
    CHECK(count == 2 && kind[1] == 'w');
    CHECK(strcmp(said[1], "rac3: online: lost the game server and its party") == 0);

    /* A dump written a byte at a time is one line. */
    rac3_mp_log("[info] rac3: online: channel 5 from client %d:", 1);
    for (int i = 0; i < 3; i++) {
        rac3_mp_log(" %02x", 0xA0 + i);
    }
    CHECK(count == 2);
    rac3_mp_log("\n");
    CHECK(count == 3 && strcmp(said[2], "rac3: online: channel 5 from client 1: a0 a1 a2") == 0);

    /* Two lines in one call, and a line with no prefix. */
    rac3_mp_log("[info] a\nplain\n");
    CHECK(
        count == 5 && strcmp(said[3], "a") == 0 && kind[4] == 'i' && strcmp(said[4], "plain") == 0
    );

    /* A line past the buffer goes in pieces, none lost. */
    char long_line[1500];
    memset(long_line, 'x', sizeof long_line - 1);
    long_line[sizeof long_line - 1] = 0;
    rac3_mp_log("%s\n", long_line);
    CHECK(count == 7);
    CHECK(strlen(said[5]) + strlen(said[6]) == sizeof long_line - 1);
    return 0;
}
