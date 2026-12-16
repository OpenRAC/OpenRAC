/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Tests Up Your Arsenal's presence line (rac3-pal/host/mp_presence.c) on a made-up settings object
 * and staging screen: the stage, the map, the mode and the players it says for each place in
 * multiplayer. The modes' and maps' numbers are the ones the staging screen names (L39_006C20B0);
 * the rest follows from what the file says it reads. No data of the game's. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "exec.h"
#include "mp_room.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* Checks that the presence line now is `expected`. */
#define SAYS(expected)                                                                             \
    do {                                                                                           \
        char line[160] = "unwritten";                                                              \
        CHECK(rac3_mp_presence(line, sizeof line) == 1);                                           \
        if (strcmp(line, expected) != 0) {                                                         \
            fprintf(stderr, "%d: said \"%s\"\n", __LINE__, line);                                  \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* Where this test's settings object and screen are. */
#define SETTINGS_OBJECT 0x00300000u
#define SCREEN_OBJECT 0x00310000u

int rac3_mp_presence(char* out, int size);

uint8_t* openrac_guest_base;
uint32_t openrac_guest_ram_size = GUEST_RAM_SIZE;

/* ---- What the host C asks, as each case sets it ---- */

static int g_executable, g_program, g_wide, g_room_count;
static int32_t g_screen, g_session;
static gaddr g_settings;

int rac3_exec_program(void) {
    return g_executable;
}

int openrac_game_loaded_overlay(void) {
    return g_program;
}

int32_t rac3_mp_net_session(void) {
    return g_session;
}

int32_t rac3_mp_net_host(void) {
    return g_session;
}

int32_t rac3_mp_ui_screen(gaddr* object) {
    *object = SCREEN_OBJECT;
    return g_screen;
}

/* The room is the port's own only on a disc whose tables can grow. */
int rac3_room_active(void) {
    return g_wide && g_session != 0;
}

int rac3_room_count(void) {
    return g_room_count;
}

gaddr rac3_mp_ui_settings(void) {
    return g_settings;
}

/* ---- The cases ---- */

/* Puts the player in the multiplayer menus, outside a room, with no settings object. */
static void start(void) {
    char line[160];

    memset(openrac_guest_base + SETTINGS_OBJECT, 0, 0x1000);
    memset(openrac_guest_base + SCREEN_OBJECT, 0, 0x1000);
    g_executable = RAC3_EXEC_BOOT;
    /* What an earlier case left is forgotten in the single-player executable. */
    CHECK(rac3_mp_presence(line, sizeof line) == 1 && line[0] == 0);
    g_executable = RAC3_EXEC_MULTIPLAYER;
    g_settings = 0;
    g_program = 39;
    g_wide = 1;
    g_room_count = 0;
    g_session = 0;
    g_screen = 24;
}

/* Puts the player in an online room for `map` and `mode`: `players` of `most`. */
static void room(int map, int mode, int players, int most) {
    g_settings = SETTINGS_OBJECT;
    GREF(int16_t, SETTINGS_OBJECT + 0x17Cu) = (int16_t)map;
    GREF(int32_t, SETTINGS_OBJECT + 0x180u) = mode;
    GREF(int32_t, SETTINGS_OBJECT + 0x178u) = players;
    GREF(int32_t, SCREEN_OBJECT + 0x2F8u) = most;
    g_session = 7;
    g_room_count = players;
    g_screen = 33;
}

/* Each menu page has its stage, and no game's details. */
static void test_the_menus_stages(void) {
    start();
    SAYS("multiplayer stage=menus");
    g_screen = 25;
    SAYS("multiplayer stage=lobby");
    g_screen = 12;
    SAYS("multiplayer stage=creating");
    g_screen = 21;
    SAYS("multiplayer stage=creating-local");
    g_screen = 18;
    SAYS("multiplayer stage=results");
}

/* A room goes from staging through START and the match to its results with its size kept. */
static void test_a_room_to_its_results(void) {
    start();
    room(41, 1, 3, 8);
    SAYS("multiplayer stage=staging map=41 mode=ctf players=3 max=8");

    /* Slot 0's state 7 is the host's START. */
    GREF(int16_t, SETTINGS_OBJECT + 0xF0u) = 7;
    SAYS("multiplayer stage=starting map=41 mode=ctf players=3 max=8");

    g_program = 41;
    g_room_count = 2;
    SAYS("multiplayer stage=match map=41 mode=ctf players=2 max=8");

    g_program = 39;
    g_screen = 18;
    SAYS("multiplayer stage=results map=41 mode=ctf players=2 max=8");
}

/* Deathmatch in teams has a name of its own, and a mode the game lacks has none. */
static void test_the_modes(void) {
    start();
    room(40, 0, 2, 4);
    SAYS("multiplayer stage=staging map=40 mode=siege players=2 max=4");
    GREF(int32_t, SETTINGS_OBJECT + 0x180u) = 2;
    SAYS("multiplayer stage=staging map=40 mode=deathmatch players=2 max=4");
    GREF(uint8_t, SETTINGS_OBJECT + 0x19Du) = 1;
    SAYS("multiplayer stage=staging map=40 mode=team-deathmatch players=2 max=4");
    GREF(int32_t, SETTINGS_OBJECT + 0x180u) = 3;
    SAYS("multiplayer stage=staging map=40 players=2 max=4");
}

/* A value out of its range is left out: the map, the count, the size. */
static void test_values_that_cannot_be_are_left_out(void) {
    start();
    room(0, 0, 0, 0);
    SAYS("multiplayer stage=staging mode=siege");
    room(40, 0, 5, 4);
    SAYS("multiplayer stage=staging map=40 mode=siege players=5");
}

/* Without the port's own room the settings' count is the players'. */
static void test_a_disc_without_the_ports_room(void) {
    start();
    g_wide = 0;
    room(40, 0, 6, 8);
    g_room_count = 0;
    SAYS("multiplayer stage=staging map=40 mode=siege players=6 max=8");
}

/* LOCAL PLAY's match has the settings' mode and count, and no room size. */
static void test_a_local_match(void) {
    start();
    room(50, 2, 2, 8);
    g_session = 0;
    g_program = 50;
    SAYS("multiplayer stage=local-match map=50 mode=deathmatch players=2");
}

/* Nothing is said while the stage cannot be told, so the last line stands. */
static void test_no_answer_between_screens(void) {
    char line[160];

    start();
    g_screen = -1;
    CHECK(rac3_mp_presence(line, sizeof line) == 0);

    /* Back from a match, before the scoreboard is up. */
    room(40, 0, 2, 8);
    GREF(int16_t, SETTINGS_OBJECT + 0xF0u) = 7;
    g_screen = -1;
    CHECK(rac3_mp_presence(line, sizeof line) == 0);

    /* The executable's own start. */
    g_program = OPENRAC_OVERLAY_EXE;
    CHECK(rac3_mp_presence(line, sizeof line) == 0);
}

/* A line too long for its buffer is cut, its end kept. */
static void test_a_small_buffer(void) {
    char line[32];

    start();
    room(40, 2, 2, 8);
    memset(line, 'x', sizeof line);
    CHECK(rac3_mp_presence(line, 24) == 1);
    CHECK(strlen(line) == 23 && line[24] == 'x');
}

int main(void) {
    openrac_guest_base = calloc(1, GUEST_RAM_SIZE);
    CHECK(openrac_guest_base != NULL);
    test_the_menus_stages();
    test_a_room_to_its_results();
    test_the_modes();
    test_values_that_cannot_be_are_left_out();
    test_a_disc_without_the_ports_room();
    test_a_local_match();
    test_no_answer_between_screens();
    test_a_small_buffer();
    free(openrac_guest_base);

    return 0;
}
