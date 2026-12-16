/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The save mark (lib/mc.c, "The save mark") on a real folder: a save is marked only when a mod
 * changed its game, a game continued from a marked save stays marked, a newer game does not, and
 * only marks of the current format count (openrac_game_save_modded). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#define make_dir(p) mkdir((p), 0755)
#endif

#include "openrac/game_host.h"
#include "openrac/game_lib.h"

/* The number of failed checks; main returns nonzero when there is one. */
static int failures;
/* Prints the file and line of a failed check, counts it and goes on. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c);                                \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* A save here is SAVE_SIZE bytes: 'S', then its seconds played in every other byte. */
#define SAVE_SIZE 3000
/* A mod that changes the game, as mods.cpp lists it. */
#define RANDOMIZER "[{\"id\": \"randomizer\", \"version\": \"1.0.0\"}]"

/* What the port's main has. */
const char* openrac_game_card_dir;
int openrac_game_no_card;
int openrac_game_active_destination = -1; /* the campaign, not an added planet */
const char* openrac_game_loaded_mods = "[]";
void (*openrac_game_save_written)(const char* path, int players);
void (*openrac_game_save_read)(const char* path, int slot);

/* No environment: OPENRAC_TRACE_MC stays off. */
const char* openrac_env_string(const char* name) {
    (void)name;
    return NULL;
}

/* Stands in for the host's save check: a save starts with 'S', its second byte is its seconds. */
static int host_save_info(
    const uint8_t* save, uint32_t size, int32_t* level, int32_t* bolts, int32_t* gold, int32_t* secs
) {
    *level = *bolts = *gold = 0;
    *secs = size == SAVE_SIZE ? save[1] : 0;
    return size == SAVE_SIZE && save[0] == 'S';
}

/* The host's save folder, files and slots. */
static const openrac_game_play host = {
    .save_folder = "GAME", .save_file = "save%d.bin", .save_slots = 5, .save_info = host_save_info
};
const openrac_game_play* openrac_game_play_host = &host;

/* The guest memory: names and buffers the game hands the library. */
static uint8_t guest[0x10000];
uint8_t* openrac_guest_base = guest;
#define NAME 0x100
#define BUFFER 0x1000

/* The card's folder and the game's folder on it. */
static char root[512], folder_path[600];

/* The result of the last command, as sceMcSync gives it. */
static int result(void) {
    GREF(int, 0x40) = GREF(int, 0x44) = 0;
    CHECK(openrac_lib_sceMcSync(1, 0x40, 0x44) == 1);
    return GREF(int, 0x44);
}

/* Opens save `slot` on the card in `mode`, as sceMcOpen; the file's descriptor or an error. */
static int open_slot(int slot, int mode) {
    snprintf((char*)guest + NAME, 64, "save%d.bin", slot);
    openrac_lib_sceMcOpen(0, 0, NAME, mode);
    return result();
}

/* The pause menu's Save into `slot`: a whole save of `seconds` played, or a blank with 'B'. */
static void game_saves(int slot, uint8_t seconds, char first) {
    const int fd = open_slot(slot, 0x203);

    CHECK(fd >= 0);
    memset(guest + BUFFER, seconds, SAVE_SIZE);
    guest[BUFFER] = (uint8_t)first;
    openrac_lib_sceMcWrite(fd, BUFFER, SAVE_SIZE);
    CHECK(result() == SAVE_SIZE);
    openrac_lib_sceMcClose(fd);
    CHECK(result() == 0);
}

/* Load Game from `slot`: the whole save read. */
static void game_loads(int slot) {
    const int fd = open_slot(slot, 1);

    CHECK(fd >= 0);
    openrac_lib_sceMcRead(fd, BUFFER, SAVE_SIZE);
    CHECK(result() == SAVE_SIZE);
    openrac_lib_sceMcClose(fd);
    CHECK(result() == 0);
}

/* The text of slot `slot`'s mark in `out`; 0 when it has none. */
static int mark_of(int slot, char* out, size_t size) {
    char path[800];

    snprintf(path, sizeof path, "%s/save%d.bin.mods", folder_path, slot);
    FILE* f = fopen(path, "rb");

    /* No mark. */
    if (f == NULL) {
        *out = '\0';
        return 0;
    }

    const size_t n = fread(out, 1, size - 1, f);

    out[n] = '\0';
    fclose(f);

    return 1;
}

/* Returns how often `needle` is in `text`. */
static int count_of(const char* text, const char* needle) {
    int n = 0;

    /* Each match, past the one before. */
    for (const char* at = strstr(text, needle); at != NULL; at = strstr(at + 1, needle)) {
        n++;
    }

    return n;
}

/* Checks that a save played with no mod that changes the game gets no mark. */
static void a_plain_game_has_no_mark(void) {
    char mark[512];

    openrac_game_loaded_mods = "[]";
    game_saves(0, 10, 'S');
    CHECK(!mark_of(0, mark, sizeof mark));
    CHECK(!openrac_game_save_modded(0));
}

/* Checks that a save written with a mod that changes the game is marked, in format 2. */
static void a_modded_game_is_marked(void) {
    char mark[512];

    openrac_game_loaded_mods = RANDOMIZER;
    game_saves(0, 20, 'S');
    CHECK(mark_of(0, mark, sizeof mark));
    CHECK(strstr(mark, "\"format\": 2,") != NULL);
    CHECK(count_of(mark, "\"id\": \"randomizer\"") == 1);
    CHECK(openrac_game_save_modded(0));
}

/* Checks that a game loaded from a marked save keeps the mark, with no mods loaded now. */
static void a_continued_game_stays_marked(void) {
    char mark[512];

    openrac_game_loaded_mods = "[]";
    game_loads(0);
    game_saves(1, 30, 'S');
    CHECK(mark_of(1, mark, sizeof mark));
    CHECK(count_of(mark, "\"id\": \"randomizer\"") == 1);
    CHECK(openrac_game_save_modded(1));
}

/* Checks that a game with fewer seconds than the loaded save (a new one) is not marked. */
static void a_new_game_is_not_marked(void) {
    char mark[512];

    openrac_game_loaded_mods = "[]";
    game_loads(1);
    game_saves(2, 5, 'S');
    CHECK(!mark_of(2, mark, sizeof mark));
    CHECK(!openrac_game_save_modded(2));
    /* The new game goes on plain: a later save of it has no mark either. */
    game_saves(3, 40, 'S');
    CHECK(!openrac_game_save_modded(3));
}

/* Checks that a mod in both the loaded save and this run is named once. */
static void a_mod_is_named_once(void) {
    char mark[512];

    openrac_game_loaded_mods = RANDOMIZER;
    game_loads(1);
    game_saves(1, 50, 'S');
    CHECK(mark_of(1, mark, sizeof mark));
    CHECK(count_of(mark, "\"id\": \"randomizer\"") == 1);
}

/* Checks that an older mark (format 1 also named the port's built-ins) does not count. */
static void an_older_mark_does_not_count(void) {
    char path[800];

    openrac_game_loaded_mods = "[]";
    game_saves(4, 10, 'S');
    snprintf(path, sizeof path, "%s/save4.bin.mods", folder_path);
    FILE* f = fopen(path, "wb");

    CHECK(f != NULL);
    fputs("{\"format\": 1, \"mods\": [{\"id\": \"keyboard-mouse\", \"version\": \"1.0.0\"}]}\n", f);
    fclose(f);
    CHECK(!openrac_game_save_modded(4));
    /* Loading it carries nothing either. */
    game_loads(4);
    game_saves(4, 20, 'S');
    CHECK(!openrac_game_save_modded(4));
}

/* Writes `text` as slot `slot`'s mark. */
static void write_mark(int slot, const char* text) {
    char path[800];

    snprintf(path, sizeof path, "%s/save%d.bin.mods", folder_path, slot);
    FILE* f = fopen(path, "wb");

    CHECK(f != NULL);
    fputs(text, f);
    fclose(f);
}

/* Checks that broken, cut or odd marks never count, and a huge one is read without harm. */
static void a_broken_mark_does_not_count(void) {
    static char big[20000];
    const char* bad[] = {
        "",
        "{ not json",
        "{\"format\": 2, \"mods\": []}\n",
        "{\"format\": 20, \"mods\": [{\"id\": \"a\", \"version\": \"1\"}]}\n",
        "{\"format\": 2, \"mods\": [{\"id\": \"a\", \"vers",
        "{\"format\": 2, \"mods\": [{\"version\": \"1\"}]}\n",
        "{\"format\": 2, \"saved\": \"x\"}\n",
    };

    openrac_game_loaded_mods = "[]";
    game_saves(4, 10, 'S');

    /* Each broken mark in turn beside a real save. */
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        write_mark(4, bad[i]);
        CHECK(!openrac_game_save_modded(4));
    }

    /* A mark far past the list's room: the first mods fit, the rest are left out whole. */
    size_t at = (size_t)snprintf(big, sizeof big, "{\"format\": 2, \"mods\": [");

    for (int i = 0; at + 64 < sizeof big; i++) {
        at += (size_t)snprintf(
            big + at,
            sizeof big - at,
            "%s{\"id\": \"mod-%d\", \"version\": \"1.0.0\"}",
            i > 0 ? ", " : "",
            i
        );
    }

    snprintf(big + at, sizeof big - at, "]}\n");
    write_mark(4, big);
    CHECK(openrac_game_save_modded(4));
    game_loads(4);
    game_saves(4, 20, 'S');

    char mark[8192];

    CHECK(mark_of(4, mark, sizeof mark));
    CHECK(strstr(mark, "\"id\": \"mod-0\"") != NULL);
    CHECK(strstr(mark, "]}") != NULL);
    CHECK(count_of(mark, "{") == count_of(mark, "}"));
    CHECK(openrac_game_save_modded(4));
}

/* Checks that a slot the game blanks loses its mark, and a slot out of range is never modded. */
static void a_blank_slot_is_not_marked(void) {
    char mark[512];

    openrac_game_loaded_mods = RANDOMIZER;
    game_saves(0, 20, 'B');
    CHECK(!mark_of(0, mark, sizeof mark));
    CHECK(!openrac_game_save_modded(0));
    CHECK(!openrac_game_save_modded(-1));
    CHECK(!openrac_game_save_modded(5));
}

int main(int argc, char** argv) {
    snprintf(root, sizeof root, "%s", argc > 1 ? argv[1] : "mc_mark_card");
    make_dir(root);
    openrac_game_card_dir = root;
    snprintf(folder_path, sizeof folder_path, "%s/GAME", root);
    make_dir(folder_path);
    snprintf((char*)guest + NAME, 64, "%s", "/GAME");
    openrac_lib_sceMcChdir(0, 0, NAME, 0);
    CHECK(result() == 0);

    a_plain_game_has_no_mark();
    a_modded_game_is_marked();
    a_continued_game_stays_marked();
    a_new_game_is_not_marked();
    a_mod_is_named_once();
    an_older_mark_does_not_count();
    a_broken_mark_does_not_count();
    a_blank_slot_is_not_marked();

    /* The count, so a log shows how many checks failed. */
    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
    }

    return failures != 0;
}
