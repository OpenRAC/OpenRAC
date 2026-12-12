/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The card's backup (lib/mc.c, "A save the game clears") against the game's own calls on a real
 * folder: a slot with a player's game in it that the game writes blank, or a folder it deletes,
 * is kept first in a `.backup_` folder the launcher can restore; a plain save keeps none. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Each host has its own call to make a folder. */
#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#define make_dir(p) _mkdir(p)
#else
#include <dirent.h>
#include <unistd.h>
#define make_dir(p) mkdir((p), 0755)
#endif

#include "openrac/game_host.h"
#include "openrac/game_lib.h"

/* The checks that failed; main returns 1 when there are any. */
static int failures;
/* Records a failure with its file, line and condition when `c` is false, and carries on. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c);                                \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* What the port's main has, and the host's say of a save: a save here is SAVE_SIZE bytes whose
 * first byte is 'S'; a blank slot starts with anything else. */
#define SAVE_SIZE 3000
#define BLANK_SIZE 64
const char* openrac_game_card_dir;
int openrac_game_no_card;
int openrac_game_active_destination = -1;
const char* openrac_game_loaded_mods = "[]";
void (*openrac_game_save_written)(const char* path, int players);
void (*openrac_game_save_read)(const char* path, int slot);

/* No environment: OPENRAC_TRACE_MC stays off. */
const char* openrac_env_string(const char* name) {
    (void)name;
    return NULL;
}

/* Reads a save as the host does: a save is SAVE_SIZE bytes that start with 'S'. */
static int host_save_info(
    const uint8_t* save, uint32_t size, int32_t* level, int32_t* bolts, int32_t* gold, int32_t* secs
) {
    *level = *bolts = *gold = *secs = 0;
    return size == SAVE_SIZE && save[0] == 'S';
}

/* The host's save names, slot count and reader, which the library asks for. */
static const openrac_game_play host =
    {.save_file = "save%d.bin", .save_slots = 4, .save_info = host_save_info};
const openrac_game_play* openrac_game_play_host = &host;

/* The guest memory: names and buffers the game hands the library. */
static uint8_t guest[0x10000];
uint8_t* openrac_guest_base = guest;
#define NAME 0x100
#define BUFFER 0x1000

/* The card's folder and the game's folder inside it. */
static char root[512], folder_path[600];

/* Puts `name` in guest memory where the game's calls read it. */
static void name_is(const char* name) {
    snprintf((char*)guest + NAME, 64, "%s", name);
}

/* The result of the command just issued, as sceMcSync gives it. */
static int result(void) {
    GREF(int, 0x40) = GREF(int, 0x44) = 0;
    CHECK(openrac_lib_sceMcSync(1, 0x40, 0x44) == 1);
    return GREF(int, 0x44);
}

/* The game writes `size` bytes of `value` over `name` from its start (a save when `value` is 'S'
 * padded, else a blank slot), opened as its card page's new save opens it. */
static void game_writes(const char* name, uint8_t value, int size) {
    name_is(name);
    openrac_lib_sceMcOpen(0, 0, NAME, 0x203);
    const int fd = result();

    CHECK(fd >= 0);
    memset(guest + BUFFER, value, (size_t)size);
    openrac_lib_sceMcWrite(fd, BUFFER, size);
    CHECK(result() == size);
    openrac_lib_sceMcClose(fd);
    CHECK(result() == 0);
}

/* The game deletes `name` from its folder. */
static void game_deletes(const char* name) {
    name_is(name);
    openrac_lib_sceMcDelete(0, 0, NAME);
    CHECK(result() == 0);
}

/* Writes `name` in the game's folder: `first`, then `size` - 1 bytes of `value`. */
static void write_file(const char* name, uint8_t first, uint8_t value, size_t size) {
    char path[700];

    snprintf(path, sizeof path, "%s/%s", folder_path, name);
    FILE* f = fopen(path, "wb");

    CHECK(f != NULL);

    /* One byte at a time, the first one different. */
    for (size_t i = 0; i < size; i++) {
        /* The first byte marks a save or a blank. */
        fputc(i == 0 ? first : value, f);
    }

    fclose(f);
}

/* The first byte of the file and its length; -1 for none. */
static long file_size(const char* path, int* first) {
    FILE* f = fopen(path, "rb");

    /* A missing file has no size. */
    if (f == NULL) {
        return -1;
    }

    *first = fgetc(f);
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);

    fclose(f);

    return n;
}

/* The name of the first `.backup_` folder in the card, "" for none. */
static void find_backup(char* out, size_t size) {
    *out = '\0';
/* Each host lists a folder its own way. */
#if defined(_WIN32)
    char query[600];

    struct _finddata_t found;
    snprintf(query, sizeof query, "%s/.backup_*", root);
    intptr_t h = _findfirst(query, &found);

    /* A match gives its name; no match leaves "". */
    if (h != -1) {
        snprintf(out, size, "%s", found.name);
        _findclose(h);
    }
#else
    DIR* d = opendir(root);

    struct dirent* ent;

    /* The card's entries, until the first backup. */
    while (d != NULL && (ent = readdir(d)) != NULL) {
        /* The first `.backup_` entry is the one. */
        if (strncmp(ent->d_name, ".backup_", 8) == 0) {
            snprintf(out, size, "%s", ent->d_name);
            break;
        }
    }

    /* A folder that opened is closed. */
    if (d != NULL) {
        closedir(d);
    }
#endif
}

/* The file `name` of the game's folder in the backup. */
static long backed_up(const char* backup, const char* name, int* first) {
    char path[1200];

    snprintf(path, sizeof path, "%s/%s/GAME/%s", root, backup, name);
    return file_size(path, first);
}

/* Each host has its own call to remove a folder. */
#if defined(_WIN32)
#define remove_dir(p) _rmdir(p)
#else
#define remove_dir(p) rmdir(p)
#endif

/* The card's files this test makes, and every backup, gone: a run starts and ends with none. */
static void clean(void) {
    static const char* const names[] = {"icon.sys", "save0.bin", "save1.bin", "save2.bin"};
    char backup[256], path[1200];

    /* Each of the test's files in the game's folder. */
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", folder_path, names[i]);
        remove(path);
    }

    /* Each pass takes one backup away; the loop ends when none is left. */
    for (find_backup(backup, sizeof backup); backup[0] != '\0';
         find_backup(backup, sizeof backup)) {
        /* Each of the test's files in the backup's game folder. */
        for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
            snprintf(path, sizeof path, "%s/%s/GAME/%s", root, backup, names[i]);
            remove(path);
        }

        snprintf(path, sizeof path, "%s/%s/GAME", root, backup);
        remove_dir(path);
        snprintf(path, sizeof path, "%s/%s", root, backup);

        /* A folder left behind would spoil the next run, so the test fails. */
        if (remove_dir(path) != 0) {
            CHECK(!"a backup folder could not be removed");
            return;
        }
    }
}

/* Makes the card in `argv[1]` or a folder of its own, then checks each save and delete case. */
int main(int argc, char** argv) {
    snprintf(root, sizeof root, "%s", argc > 1 ? argv[1] : "mc_backup_card");
    make_dir(root);
    openrac_game_card_dir = root;
    snprintf(folder_path, sizeof folder_path, "%s/GAME", root);
    make_dir(folder_path);
    clean();
    name_is("/GAME");
    openrac_lib_sceMcChdir(0, 0, NAME, 0);
    CHECK(result() == 0);

    char backup[256];
    int first = 0;

    /* A save over a save, and a blank over a blank: nothing is lost, no backup. */
    write_file("icon.sys", 'I', 'i', 100);
    write_file("save0.bin", 'S', 0x11, SAVE_SIZE);
    write_file("save1.bin", 0, 0, BLANK_SIZE);
    game_writes("save0.bin", 'S', SAVE_SIZE);
    game_writes("save1.bin", 0x22, BLANK_SIZE);
    find_backup(backup, sizeof backup);
    CHECK(backup[0] == '\0');

    /* The new save page writes slot 0 blank: the game does it, the card before it is kept. */
    write_file("save0.bin", 'S', 0x11, SAVE_SIZE);
    game_writes("save0.bin", 0x33, BLANK_SIZE);
    char path[700];

    snprintf(path, sizeof path, "%s/save0.bin", folder_path);
    CHECK(file_size(path, &first) == SAVE_SIZE && first == 0x33);
    find_backup(backup, sizeof backup);
    CHECK(backup[0] != '\0');
    CHECK(backed_up(backup, "save0.bin", &first) == SAVE_SIZE && first == 'S');
    CHECK(backed_up(backup, "icon.sys", &first) == 100 && first == 'I');

    /* The game deletes slot 2, which holds a game: the run's backup gets it too. */
    write_file("save2.bin", 'S', 0x44, SAVE_SIZE);
    game_deletes("save2.bin");
    snprintf(path, sizeof path, "%s/save2.bin", folder_path);
    CHECK(file_size(path, &first) == -1);

    CHECK(backed_up(backup, "save2.bin", &first) == SAVE_SIZE && first == 'S');

    /* One backup a run: the later loss went into the same folder. */
    char again[256];

    find_backup(again, sizeof again);
    CHECK(strcmp(again, backup) == 0);

    clean();

    /* Any failed check fails the program, so CTest marks it failed. */
    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
    }

    return failures != 0;
}
