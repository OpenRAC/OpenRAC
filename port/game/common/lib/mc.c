/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The memory card library (libmc). A card is a folder (card_dir for the
 * first port, card_dir.slot2 for the second, which counts as inserted only if the
 * folder exists), and the game's save folder and files are ordinary files in
 * it, so saves can be copied to and from other tools.
 *
 * The library's calls start a command and sceMcSync reports its result; here
 * every command finishes when it is issued, and sceMcSync hands back its
 * result the first time it is polled; the command and its result stay where
 * the game's own library kept them, when its host C says where
 * (openrac_game_mc_state). The structures and codes are the
 * library's public interface as the game uses them
 * (docs/port/RAC1_PAL_SURVEY.md, section 7).
 *
 * Why the port answers the library and not the games' own save code above it: in each game that
 * code is one state machine that drives libmc a step a frame (Ratchet & Clank's
 * memcard_update_state func_00209E68, Going Commando's func_00298F00, Up Your Arsenal's
 * func_0039C7F0 with frontbin's and the levels' copies), its states interleaved with the card
 * screens' messages, prompts and checksums. It is the game's own logic, written against libmc's
 * start-then-sync calls; the rest of their card calls are its start-up (sceMcInit) and, in Ratchet &
 * Clank, the boot check (func_00209BB8: a card's info and its save folder's entries, synced at
 * once). Answered here, the save bytes and the folders are the game's own, so players' cards load.
 *
 * While a party plays, a filter stands between the game and its saves (the end of "The save mark"
 * below says how): whatever the game believes it writes, a player's own saves stay as they were.
 *
 * A console's card holds every game's saves, and a game may look at another's: Going Commando
 * reads Ratchet & Clank's saves for the Barlow vendor's free weapons. Here each game's card is its
 * own folder, so the first card also shows the other games' save folders, read only ("The other
 * games' saves" below). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#define make_dir(p) _mkdir(p)
#else
#include <dirent.h>
#include <unistd.h>
#define make_dir(p) mkdir((p), 0755)
#endif

#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#endif

#include "guest_span.h"
#include "openrac/game_host.h"
#include "openrac/game_lib.h"
#include "openrac/host_env.h"

/* The command numbers sceMcSync reports. */
enum {
    MC_GET_INFO = 0x01,
    MC_OPEN = 0x02,
    MC_CLOSE = 0x03,
    MC_SEEK = 0x04,
    MC_READ = 0x05,
    MC_WRITE = 0x06,
    MC_MKDIR = 0x0B,
    MC_CHDIR = 0x0C,
    MC_GET_DIR = 0x0D,
    MC_DELETE = 0x0F,
    MC_FORMAT = 0x10,
    MC_UNFORMAT = 0x11,
};

/* Results. */
#define MC_OK 0
#define MC_NO_CARD (-10)
#define MC_NOT_FOUND (-4)
#define MC_EXISTS (-4)
#define MC_FAILED (-5)
/* A missing or empty name: the library refuses it before it starts a command
 * (sceMcOpen func_001238B0, and through it sceMcMkdir, sceMcGetDir
 * func_001241F0, sceMcDelete func_00124410 test it once they hold the
 * library's semaphore), so sceMcSync has nothing new to report. */
#define MC_NO_NAME (-210)

/* Directory entry attributes. */
#define MC_ATTR_FILE 0x8497
#define MC_ATTR_DIR 0x8427

/* The command that has finished and its result, for sceMcSync: in the game's memory where the game
 * says the console's library kept them (openrac_game_mc_state), else here. */
static int pending_cmd;
static int pending_result;
static int have_pending;
static gaddr state_command, state_result;

void openrac_game_mc_state(gaddr command, gaddr result) {
    state_command = command;
    state_result = result;
}

/* Whether the game passed no name or an empty one, which the library refuses (MC_NO_NAME). */
static int no_name(gaddr name) {
    return name == 0 || *(const char*)G(name) == 0;
}

/* OPENRAC_TRACE_MC: each command on stderr with its file or folder, its mode or size and its
 * result, to follow a game's card code in a hidden run. */
static int tracing(void) {
    static int on = -1;

    /* The variable is read once, on the first command. */
    if (on < 0) {
        on = openrac_env_string("OPENRAC_TRACE_MC") != NULL;
    }

    return on;
}

/* The file or folder and the mode or size of the command under way, for the trace line. */
static const char* traced_name;
static int traced_arg;

/* Keeps the name and the number the trace line of the next finish() prints. */
static void trace(const char* name, int arg) {
    traced_name = name;
    traced_arg = arg;
}

/* Ends command `cmd` with `result` for sceMcSync to report; 0, the library's "command started". */
static int finish(int cmd, int result) {
    /* With OPENRAC_TRACE_MC set, the command and its result go to stderr. */
    if (tracing()) {
        fprintf(
            stderr,
            "[debug] MC %02x %s %d -> %d\n",
            cmd,
            traced_name != NULL ? traced_name : "",
            traced_arg,
            result
        );
        traced_name = NULL;
        traced_arg = 0;
    }

    /* Where the game's host C keeps the library's state, the command and result go into game
     * memory. */
    if (state_command != 0) {
        GREF(int, state_command) = cmd;
        GREF(int, state_result) = result;
        return 0;
    }

    pending_cmd = cmd;
    pending_result = result;
    have_pending = 1;
    return 0; /* the command was started */
}

/* Each card's current folder (sceMcChdir), relative to its root without
 * slashes at either end: "" is the root. A name that does not start with '/'
 * is in it. */
static char current_dir[2][512];

/* ---- The other games' saves ---- */

/* The launcher keeps each game's card in a folder named after its disc's serial, all of them side
 * by side (<data home>/memcard/SCUS_971.99, SCUS_972.68, ...; launcher/core/src/saves.rs). On a
 * console they would be one card, and Going Commando looks on it for Ratchet & Clank's saves:
 * when the Barlow vendor is first visited it opens BASCUS-97199RATCHET/save0.bin to save4.bin,
 * then BESCES-50916RATCHET's and BISCPS-15037RATCHET's (every disc looks for all three regions,
 * func_00298F00 states 24 to 27), reads their first 0x2800 bytes and takes the weapons Ratchet
 * had from their unlock block; the vendor then gives those weapons away (func_002FAE68,
 * func_002FADB0).
 *
 * So the first card shows, besides its own folders, every folder at the top of another game's
 * card that it does not have itself, from the serial folders beside it, as a console's card would
 * list them. They are read only: a game may list them, enter them and read their files, but
 * opening one of their files to write or create, making one of their folders, deleting from
 * them, all fail and change nothing on the disk. Nothing is ever added to them either (a stray
 * file in a save folder makes its game take the card for a damaged one). The second card is a
 * card of its own and shows only its own folders. */

/* Whether `name` is a disc serial as the card folders are named: SCUS_972.68, or SCES-50916 as
 * older launchers wrote it. */
static int is_serial_folder(const char* name) {
    /* A serial starts with four capital letters, the disc's prefix (SCUS, SCES). */
    for (int i = 0; i < 4; i++) {
        /* Any other character there means the folder is not a card folder. */
        if (name[i] < 'A' || name[i] > 'Z') {
            return 0;
        }
    }

    /* The prefix is followed by '_', or by '-' as older launchers wrote it. */
    if (name[4] != '_' && name[4] != '-') {
        return 0;
    }

    int digits = 0, dots = 0;

    /* Five digits follow, with one dot allowed after the third (972.68). */
    for (const char* p = name + 5; *p; p++) {
        /* Each digit counts toward the five. */
        if (*p >= '0' && *p <= '9') {
            digits++;
        } else if (*p == '.' && digits == 3 && dots == 0) {
            /* One dot, after the third digit. */
            dots++;
        } else {
            return 0;
        }
    }

    return digits == 5;
}

/* The folder the card folders are in, and the first card's own folder name in it. */
static int card_parent(char* parent, size_t size, char* own, size_t own_size) {
    const char* root = openrac_game_card_dir != NULL ? openrac_game_card_dir : "memcard";
    char path[1024];

    /* A card path too long for the buffer has no parent to give. */
    if (snprintf(path, sizeof path, "%s", root) >= (int)sizeof path) {
        return 0;
    }

    size_t length = strlen(path);

    /* Trailing separators are dropped, so the last part is the card folder's name. */
    while (length > 1 && (path[length - 1] == '/' || path[length - 1] == '\\')) {
        path[--length] = '\0';
    }

    char* slash = strrchr(path, '/');
    char* back = strrchr(path, '\\');

    /* On Windows the last separator may be a backslash. */
    if (back != NULL && (slash == NULL || back > slash)) {
        slash = back;
    }

    const char* name = slash != NULL ? slash + 1 : path;

    /* A path that ends in no name, or a name too long for `own`, names no card folder. */
    if (*name == '\0' || snprintf(own, own_size, "%s", name) >= (int)own_size) {
        return 0;
    }

    /* A bare card folder name is in the working folder. */
    if (slash == NULL) {
        return snprintf(parent, size, "%s", ".") < (int)size;
    }

    /* A card folder at the top of the file system has the root as its parent. */
    if (slash == path) {
        return snprintf(parent, size, "%s", "/") < (int)size;
    }

    *slash = '\0';

    return snprintf(parent, size, "%s", path) < (int)size;
}

/* Calls `each` with every name in the folder `dir`, "." and ".." too; 0 when it cannot be read. */
static int each_name(
    const char* dir, void (*each)(const char* dir, const char* name, void* data), void* data
) {
#if defined(_WIN32)
    char query[1100];

    struct _finddata_t found;
    snprintf(query, sizeof query, "%s/*", dir);
    intptr_t h = _findfirst(query, &found);

    /* A folder that cannot be listed gives 0. */
    if (h == -1) {
        return 0;
    }

    /* One name a turn, until the search finds no more. */
    do {
        each(dir, found.name, data);
    } while (_findnext(h, &found) == 0);

    _findclose(h);
#else
    DIR* d = opendir(dir);

    /* A folder that cannot be opened gives 0. */
    if (d == NULL) {
        return 0;
    }

    struct dirent* ent;

    /* One name a turn, until the folder has no more. */
    while ((ent = readdir(d)) != NULL) {
        each(dir, ent->d_name, data);
    }

    closedir(d);
#endif

    return 1;
}

/* Whether `path` is a folder. */
static int is_dir(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* The search for another card holding a folder: the first serial folder by name that has it. */
typedef struct {
    const char* own; /* The first card's own folder name, never a match. */
    const char* top; /* The top folder looked for. */
    char found[256]; /* The card folder found so far; "" for none. */
} neighbour_search;

/* Keeps `name`, a folder beside the first card's, when it holds the top folder and sorts first. */
static void consider_card(const char* parent, const char* name, void* data) {
    neighbour_search* search = (neighbour_search*)data;
    char path[1200];

    /* Skip what is not another card with the folder, and any card later by name than the one
     * found. */
    if (!is_serial_folder(name) || strcmp(name, search->own) == 0
        || (search->found[0] != '\0' && strcmp(name, search->found) >= 0)
        || snprintf(path, sizeof path, "%s/%s/%s", parent, name, search->top) >= (int)sizeof path
        || !is_dir(path) || strlen(name) >= sizeof search->found) {
        return;
    }

    snprintf(search->found, sizeof search->found, "%s", name);
}

/* The card folder (`parent`/<serial>) whose top folder `top` the first card shows; 0 for none. */
static int neighbour_card(const char* top, char* out, size_t size) {
    char parent[1024], own[256];
    neighbour_search search;

    /* The root, a dot name, or no card parent leaves nothing to look for. */
    if (*top == '\0' || top[0] == '.' || !card_parent(parent, sizeof parent, own, sizeof own)) {
        return 0;
    }

    search.own = own;
    search.top = top;
    search.found[0] = '\0';

    /* An unreadable parent folder, or no card holding the folder, gives no card. */
    if (!each_name(parent, consider_card, &search) || search.found[0] == '\0') {
        return 0;
    }

    return snprintf(out, size, "%s/%s", parent, search.found) < (int)size;
}

/* Whether every part of `relative` names something inside its folder on every system. The game's own
 * names always do; one made up by bad level data must not reach a file outside the card. */
static int stays_on_card(const char* relative) {
    /* One part at a time, between the slashes. */
    for (const char* p = relative; *p;) {
        const size_t length = strcspn(p, "/");
        size_t dots = 0;

        for (size_t i = 0; i < length; i++) {
            const unsigned char c = (unsigned char)p[i];

            /* Windows reads '\\' as a slash and ':' as a drive or a stream. */
            if (c < 0x20 || c == '\\' || c == ':') {
                return 0;
            }

            dots += c == '.' || c == ' ';
        }

        /* ".." climbs out, and Windows drops dots and spaces at a name's end. */
        if (length > 1 && dots == length) {
            return 0;
        }

        p += length;

        /* Separators between parts are skipped. */
        while (*p == '/') {
            p++;
        }
    }

    return 1;
}

/* A file or folder of the card, as the game names it (from the root with a leading '/', else in
 * the current folder), on the disk: in the card's own folder, or for the first card in another
 * game's when that is where its top folder is (`foreign` set). The first port's card is card_dir
 * itself, the folder the launcher's save manager shows (launcher/core/src/saves.rs); the second
 * port's is beside it, card_dir.slot2, and counts as inserted only if it exists. */
static int card_path_of(int port, const char* name, char* out, size_t size, int* foreign) {
    const char* root = openrac_game_card_dir != NULL ? openrac_game_card_dir : "memcard";
    const char* dir = *name == '/' ? "" : current_dir[port != 0];
    char relative[1024];

    /* Any number of leading slashes name the root. */
    while (*name == '/') {
        name++;
    }

    /* A card's own path is assumed until another game's folder is found. */
    if (foreign != NULL) {
        *foreign = 0;
    }

    /* A name too long for the buffer has no path. */
    if (snprintf(relative, sizeof relative, "%s%s%s", dir, *dir && *name ? "/" : "", name)
        >= (int)sizeof relative) {
        return 0;
    }

    /* A name that leaves the card has no path. */
    if (!stays_on_card(relative)) {
        return 0;
    }

    /* A full path too long for `out` has no path. */
    if (snprintf(
            out, size, "%s%s%s%s", root, port == 0 ? "" : ".slot2", *relative ? "/" : "", relative
        )
        >= (int)size) {
        return 0;
    }

    /* Only the first card shows other games' folders, and the root itself is never another
     * game's. */
    if (foreign == NULL || port != 0 || *relative == '\0') {
        return 1;
    }
    /* Another game's folder: its top folder is not on this card. */
    char top[256];
    const size_t top_length = strcspn(relative, "/");

    /* A top folder name too long to copy cannot be another game's folder. */
    if (top_length >= sizeof top) {
        return 1;
    }

    memcpy(top, relative, top_length);
    top[top_length] = '\0';
    char own_top[1200];

    snprintf(own_top, sizeof own_top, "%s/%s", root, top);
    struct stat st;

    /* A top folder on this card is this card's own, never another game's. */
    if (stat(own_top, &st) == 0) {
        return 1;
    }

    char other[1024];

    /* No other card has this top folder, so the path stays on this card. */
    if (!neighbour_card(top, other, sizeof other)) {
        return 1;
    }

    /* Another game's path too long for `out` has no path. */
    if (snprintf(out, size, "%s/%s", other, relative) >= (int)size) {
        return 0;
    }

    *foreign = 1;

    return 1;
}

/* The path of a card's own file or folder, never another game's. */
static int card_path(int port, const char* name, char* out, size_t size) {
    return card_path_of(port, name, out, size, NULL);
}

/* Whether the card in `port` is inserted; the first card's folder is made when missing. */
static int card_present(int port) {
    char path[1024];

    /* On a mod's planet the card is out: the save stays the original's, the planet never in it. */
    if (openrac_game_no_card || openrac_game_active_destination >= 0) {
        return 0;
    }

    struct stat st;

    /* The card's root, whatever its current folder: after a sceMcChdir "" is that folder. */
    if (!card_path(port, "/", path, sizeof path)) {
        return 0;
    }

    /* The first card is always inserted, so its folder is made when it is missing. */
    if (port == 0) {
        make_dir(path); /* the first card is always inserted */
    }

    return stat(path, &st) == 0;
}

/* sceMcInit */
int openrac_lib_sceMcInit(void) {
    return 0;
}

/* sceMcGetInfo(port, slot, type, free, format): a formatted 8 MB card. */
int openrac_lib_sceMcGetInfo(int port, int slot, gaddr type, gaddr free_clusters, gaddr format) {
    (void)slot;

    /* No card in the port is the library's "no card". */
    if (!card_present(port)) {
        return finish(MC_GET_INFO, MC_NO_CARD);
    }

    /* The game may leave out the outputs it does not want. */
    if (type != 0) {
        GREF(int, type) = 2; /* a PS2 memory card */
    }

    /* The free space is a fixed number of clusters (assumed: enough for any game's save). */
    if (free_clusters != 0) {
        GREF(int, free_clusters) = 7000;
    }

    /* A formatted card reports 1 (assumed). */
    if (format != 0) {
        GREF(int, format) = 1;
    }

    return finish(MC_GET_INFO, MC_OK);
}

/* ---- Files ---- */

/* The files the game may hold open at once; an open past them fails with -7. */
#define MAX_FILES 8
/* The open files, by the descriptor the game was handed; NULL for a free one. */
static FILE* files[MAX_FILES];
/* Each open file's path and whether the game wrote to it, for the save mark below. */
static char file_paths[MAX_FILES][1024];
static int file_written[MAX_FILES];
/* What the card filter made of the open (below): 0 as asked. */
static int file_fate[MAX_FILES];
/* The bytes the game read from each open file: a save read whole is a save loaded. */
static long file_read[MAX_FILES];
/* Whether each open file is another game's (read only, "The other games' saves"). */
static int file_foreign[MAX_FILES];
/* The save each file held when the game opened it to write, while it held a player's game; NULL
 * otherwise ("A save the game clears"). */
static uint8_t* file_before[MAX_FILES];
/* The length of each kept save. */
static long file_before_size[MAX_FILES];

/* The save the game in progress came from or last went to (game_host.h). */
int openrac_game_save_in_use = -1;
int32_t openrac_game_save_in_use_seconds;

/* Tells the mods' loader of a save the game has written, beside its mark. */
static void tell_written(const char* path);

/* ---- The save mark ---- */

/* A save the game wrote keeps a small file of its own beside it, `<save>.mods`, saying which
 * mods changed its game (openrac_game_loaded_mods). The save file itself is never touched: its
 * 8-byte header has no room and every section carries a CRC (assets/disc/save_game.h), and a real
 * memory card must still take the file. The launcher reads it (core/src/saves.rs) and so does the
 * game's own memory card page (openrac_game_save_modded).
 *
 * A game continued from a modded save stays modded: the mods of the save it was loaded from, or
 * last written to, carry into the next save, even with no mods loaded now. A save with fewer
 * seconds played than that one is another game (a new one), so nothing carries into it. A save
 * nothing modded has no mark, so an overwritten save never keeps the one before it. Only marks of
 * MARK_FORMAT count: older ones also named the port's built-ins and input mods. */

/* The mark's format: 2 names only the mods that change a game (game_host.h). */
#define MARK_FORMAT 2

/* The most text of a mark's mod list kept: a mark names a few ids and versions. */
#define MARK_LIST_MAX 4096

/* How a mod object names its id, as mods.cpp writes it, and that text's length. */
#define MARK_ID "\"id\": \""
#define MARK_ID_LENGTH (sizeof MARK_ID - 1)

/* What joining one more object costs past its own text: ", " and the closing NUL. */
#define MARK_JOIN_BYTES 3

/* The mods the game in progress carries from its save ("{...}, {...}", no brackets), and that
 * save's seconds played; -1 while the game in progress came from no save. */
static char carried_mods[MARK_LIST_MAX];
static int32_t carried_seconds = -1;

/* Which of the game's save files `name` is (a file name without its folder), -1 for none. The host
 * says what they are called (openrac_game_play_host->save_file, "save%d.bin"). */
static int save_slot_of(const char* name) {
    /* Without the host's file name pattern, no file is a save. */
    if (openrac_game_play_host == NULL || openrac_game_play_host->save_file == NULL) {
        return -1;
    }

    /* The name is compared with each slot's file name. */
    for (int slot = 0; slot < openrac_game_play_host->save_slots; slot++) {
        char expected[64];

        /* A pattern that does not fit the buffer matches no name. */
        if (snprintf(expected, sizeof expected, openrac_game_play_host->save_file, slot)
                < (int)sizeof expected
            && strcmp(expected, name) == 0) {
            return slot;
        }
    }

    return -1;
}

/* The mark's own name for a save's path, "" when it does not fit. */
static void mark_path(const char* save_path, char* out, size_t size) {
    /* A mark path that does not fit is left empty, so no mark is written. */
    if (snprintf(out, size, "%s.mods", save_path) >= (int)size) {
        *out = '\0';
    }
}

/* The whole file at `path` in a buffer the caller frees, its length in `size_out`; NULL for a file
 * that is missing, empty or cannot be read whole. */
static uint8_t* read_whole(const char* path, long* size_out) {
    FILE* f = fopen(path, "rb");

    /* A file that cannot be opened has nothing to read. */
    if (f == NULL) {
        return NULL;
    }

    /* A file that cannot be measured is not read. */
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }

    const long size = ftell(f);

    /* An empty file, or one that cannot be rewound, is not read. */
    if (size <= 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }

    uint8_t* bytes = (uint8_t*)malloc((size_t)size);

    /* Out of memory: nothing is read. */
    if (bytes == NULL) {
        fclose(f);
        return NULL;
    }

    const size_t read = fread(bytes, 1, (size_t)size, f);

    fclose(f);

    /* A short read is no whole file. */
    if (read != (size_t)size) {
        free(bytes);
        return NULL;
    }

    *size_out = size;

    return bytes;
}

/* Whether the file at `path` holds a game the player saved, rather than one of the blank slots the
 * game writes when it makes its folder on a fresh card. The host answers it: save_info reads the
 * save and says whether it is one the game would load (game_host.h, rac1/host/play.c). Without a
 * host answer nothing is marked, which leaves a save plain rather than marking every slot. */
static int players_save(const char* path, long* size_out, int32_t* seconds_out) {
    /* Without the host's answer no save counts as a player's. */
    if (openrac_game_play_host == NULL || openrac_game_play_host->save_info == NULL) {
        return 0;
    }

    long size = 0;
    uint8_t* bytes = read_whole(path, &size);

    /* A file that cannot be read whole is no player's save. */
    if (bytes == NULL) {
        return 0;
    }

    int32_t level = 0, bolts = 0, gold_bolts = 0, seconds = 0;

    const int real = openrac_game_play_host
                         ->save_info(bytes, (uint32_t)size, &level, &bolts, &gold_bolts, &seconds)
                     != 0;
    free(bytes);

    /* The caller may leave out the size. */
    if (size_out != NULL) {
        *size_out = size;
    }

    /* The caller may leave out the play time. */
    if (seconds_out != NULL) {
        *seconds_out = seconds;
    }

    return real;
}

/* Whether the file at `path` holds a player's game (players_save, without the size or the time). */
static int is_a_players_save(const char* path) {
    return players_save(path, NULL, NULL);
}

/* Adds to the mod list `list` (of `size` bytes) each mod object of `text` whose id it lacks. The
 * objects are the ones this file and mods.cpp write, `{"id": "...", "version": "..."}`, with no
 * braces inside; one that does not fit is left out whole. */
static void add_mods(char* list, size_t size, const char* text) {
    const char* open = strchr(text, '{');

    /* Each object in turn, to the end of the text. */
    while (open != NULL) {
        const char* close = strchr(open, '}');
        const char* id = strstr(open, MARK_ID);

        /* An object cut short ends the list. */
        if (close == NULL) {
            return;
        }

        char key[128]; /* `"id": "<id>"`: an id is at most 64 characters */
        const char* id_end = id != NULL && id < close ? strchr(id + MARK_ID_LENGTH, '"') : NULL;
        const size_t used = strlen(list);
        const size_t length = (size_t)(close - open + 1);

        /* An object with an id, not in the list yet, and room for it: it joins the list. */
        if (id_end != NULL && id_end < close
            && snprintf(key, sizeof key, "%.*s\"", (int)(id_end - id), id) < (int)sizeof key
            && strstr(list, key) == NULL && used + length + MARK_JOIN_BYTES < size) {
            snprintf(list + used, size - used, "%s%.*s", used > 0 ? ", " : "", (int)length, open);
        }

        open = strchr(close, '{');
    }
}

/* Reads the mod list of the mark at `mark` into `list` ("" for none): only a mark of MARK_FORMAT
 * counts. Returns 1 when it names a mod. */
static int read_mark(const char* mark, char* list, size_t size) {
    char text[MARK_LIST_MAX + 128];
    FILE* f = fopen(mark, "rb");
    size_t read = 0;

    *list = '\0';

    /* No mark: the save is plain. */
    if (f == NULL) {
        return 0;
    }

    read = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[read] = '\0';

    char format[32];
    const char* mods = strstr(text, "\"mods\":");

    snprintf(format, sizeof format, "\"format\": %d,", MARK_FORMAT);

    /* A mark of another format, or one with no list, says nothing this build trusts. */
    if (strstr(text, format) == NULL || mods == NULL) {
        return 0;
    }

    add_mods(list, size, mods);

    return *list != '\0';
}

int openrac_game_save_modded(int slot) {
    const openrac_game_play* play = openrac_game_play_host;
    const char* cards = openrac_game_card_dir != NULL ? openrac_game_card_dir : "memcard";
    char file[64];
    char save[1024];
    char mark[1100];
    char list[MARK_LIST_MAX];

    /* Without the host's save names, or out of its slots, there is no save to look at. */
    if (play == NULL || play->save_folder == NULL || play->save_file == NULL || slot < 0
        || slot >= play->save_slots) {
        return 0;
    }

    /* A path that does not fit its buffer is not looked at. */
    if (snprintf(file, sizeof file, play->save_file, slot) >= (int)sizeof file
        || snprintf(save, sizeof save, "%s/%s/%s", cards, play->save_folder, file)
               >= (int)sizeof save) {
        return 0;
    }

    mark_path(save, mark, sizeof mark);

    /* The mark is read first, as most slots have none; a blank slot shows nothing whatever. */
    return *mark != '\0' && read_mark(mark, list, sizeof list) && is_a_players_save(save);
}

/* The draws of a card page between two looks for its marks: about a second. */
#define DRAWS_BETWEEN_LOOKS 60

void openrac_game_save_marks_follow(int* marks, int slots, int* draws_left) {
    /* Between looks the slots keep what the last look found. */
    if ((*draws_left)-- > 0) {
        return;
    }

    *draws_left = DRAWS_BETWEEN_LOOKS;

    /* Each slot asks the card whether its save has mods in it. */
    for (int s = 0; s < slots; ++s) {
        marks[s] = openrac_game_save_modded(s);
    }
}

/* The game in progress now comes from a save `seconds` played with the mods of `list`: they
 * carry into the saves it writes from now on. */
static void carry_mods(const char* list, int32_t seconds) {
    snprintf(carried_mods, sizeof carried_mods, "%s", list);
    carried_seconds = seconds;
}

/* The save at `path` was read whole (Load Game), `seconds` played: its mark's mods carry on. */
static void carry_from_save(const char* path, int32_t seconds) {
    char mark[1100];
    char list[MARK_LIST_MAX] = "";

    mark_path(path, mark, sizeof mark);

    /* A save path too long for its mark has none to carry. */
    if (*mark != '\0') {
        read_mark(mark, list, sizeof list);
    }

    carry_mods(list, seconds);
}

/* Writes or removes the mark beside the save at `path`, which the game has written. An empty
 * slot never keeps one: the game writes all five files when it makes its folder on a fresh card,
 * and only the ones the player saved into are marked. */
static void mark_save(const char* path) {
    const char* mods = openrac_game_loaded_mods != NULL ? openrac_game_loaded_mods : "[]";
    char mark[1100];
    char list[MARK_LIST_MAX] = "";
    int32_t seconds = 0;

    mark_path(path, mark, sizeof mark);

    /* A save path too long for its mark has no mark. */
    if (*mark == '\0') {
        return;
    }

    /* A slot with no game in it: the save is plain. */
    if (!players_save(path, NULL, &seconds)) {
        remove(mark);
        return;
    }

    add_mods(list, sizeof list, mods);

    /* The game that came from a modded save goes on with its mods; a newer game does not. */
    if (carried_seconds >= 0 && seconds >= carried_seconds) {
        add_mods(list, sizeof list, carried_mods);
    }

    carry_mods(list, seconds);

    /* Nothing modded this game: the save is plain. */
    if (*list == '\0') {
        remove(mark);
        return;
    }

    char when[32];
    const time_t now = time(NULL);

    struct tm parts;
#if defined(_WIN32)
    const int ok = localtime_s(&parts, &now) == 0;
#else
    const int ok = localtime_r(&now, &parts) != NULL;
#endif
    /* A clock that cannot be read leaves the time empty. */
    if (!ok || strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S", &parts) == 0) {
        snprintf(when, sizeof when, "%s", "");
    }

    FILE* f = fopen(mark, "wb");

    /* A mark that cannot be written is left out; the save is still there. */
    if (f == NULL) {
        return;
    }

    fprintf(f, "{\"format\": %d, \"saved\": \"%s\", \"mods\": [%s]}\n", MARK_FORMAT, when, list);
    fclose(f);
}

/* Tells the mods' loader, when one listens, of the save at `path` and whether it holds a game. */
static void tell_written(const char* path) {
    /* The mods' loader may not have asked to be told. */
    if (openrac_game_save_written != NULL) {
        openrac_game_save_written(path, is_a_players_save(path));
    }
}

/* ---- The card filter ---- */

/* A party's game must never reach a player's own saves. The game writes its saves two ways, and a
 * filter has to take both as they are (memcard_update_state):
 *   - a save of the game's own (a gold bolt, a story moment, leaving by ship) opens save<N>.bin for
 *     writing without creating it and writes only the game part and its level's part, in place;
 *   - the pause menu's Save opens it the same way and writes the whole file.
 * So a redirected write needs the whole save underneath. It goes to a private copy, `<save>.tmp`,
 * of the folder's save (the party's, which the mod wrote there first: openrac_game_card_write),
 * and only a close that leaves a save the game would load puts it in place. A crash or a lost
 * party in the middle of a write leaves the save as it was: the copy is only ever replaced, the
 * previous save stays as `<save>.bak` (read_save in common/mod_play.cpp falls back to it), and a
 * write without a save under it (a new game's, before the first copy) comes to nothing.
 *
 * What a write becomes is settled at the open and stays with its file, so the filter going off in
 * the middle of a write cannot send the rest of it to the player's save. The game is always told
 * it worked: its state machine and its menus go on as they do with a card.
 *
 * Besides a save: making the folder on a fresh card creates files that are not there, which takes
 * nothing from anyone and passes (the game finds its folder later); a file that is there is left
 * alone, and sceMcDelete (the game clearing a folder it finds damaged) deletes nothing. */

/* What the filter does with the game's writes (openrac_game_card_filter's `mode`). */
#define CARD_PASS 0
#define CARD_DISCARD 1
#define CARD_REDIRECT 2

/* What became of one open file's writes: as the game asked, dropped, or sent to the private
 * copy. */
#define FATE_ASKED 0
#define FATE_DROPPED 1
#define FATE_REDIRECTED 2

static int card_mode = CARD_PASS; /* What the filter does with writes now. */
static char card_folder[256];     /* The redirect folder under the card's root; "" otherwise. */
static int card_slot = -1;        /* The slot the mod named; -1: the game's own. */
static uint32_t card_saves;       /* The redirected saves put in place so far. */

int openrac_game_card_filter(int mode, const char* folder) {
    /* An unknown mode is refused and the filter stays as it was. */
    if (mode != CARD_PASS && mode != CARD_DISCARD && mode != CARD_REDIRECT) {
        return 0;
    }

    /* A redirect needs a folder name that fits. */
    if (mode == CARD_REDIRECT
        && (folder == NULL || *folder == '\0' || strlen(folder) >= sizeof card_folder)) {
        return 0;
    }

    card_mode = mode;
    snprintf(card_folder, sizeof card_folder, "%s", mode == CARD_REDIRECT ? folder : "");

    /* Passing writes forgets the slot the mod named. */
    if (mode == CARD_PASS) {
        card_slot = -1;
    }

    return 1;
}

void openrac_game_card_slot(int slot) {
    card_slot = slot;
}

uint32_t openrac_game_card_saves(void) {
    return card_saves;
}

/* The file of `slot` in the redirect folder, the folder made; 0 when it does not fit or there is
 * no host to name it. */
static int redirect_path(int slot, char* out, size_t size) {
    const char* root = openrac_game_card_dir != NULL ? openrac_game_card_dir : "memcard";
    char name[64];

    /* Without the host's file name pattern, or with a name too long, there is no file. */
    if (openrac_game_play_host == NULL || openrac_game_play_host->save_file == NULL
        || snprintf(name, sizeof name, openrac_game_play_host->save_file, slot)
               >= (int)sizeof name) {
        return 0;
    }

    /* A folder path too long for `out` has no file. */
    if (snprintf(out, size, "%s/%s", root, card_folder) >= (int)size) {
        return 0;
    }

    make_dir(out);

    return snprintf(out, size, "%s/%s/%s", root, card_folder, name) < (int)size;
}

/* A sibling of `path`: `path` with `suffix` after it. */
static int sibling(const char* path, const char* suffix, char* out, size_t size) {
    return snprintf(out, size, "%s%s", path, suffix) < (int)size;
}

/* Copies the file at `from` to `to`; 0 when it cannot be read or written. */
static int copy_file(const char* from, const char* to) {
    FILE* in = fopen(from, "rb");

    /* A file that cannot be opened is not copied. */
    if (in == NULL) {
        return 0;
    }

    FILE* out = fopen(to, "wb");

    /* A target that cannot be made is not written. */
    if (out == NULL) {
        fclose(in);
        return 0;
    }

    char block[4096];
    size_t n;
    int ok = 1;

    /* Block by block until the source ends. */
    while ((n = fread(block, 1, sizeof block, in)) > 0) {
        /* A short write fails the copy, though the rest is still tried. */
        if (fwrite(block, 1, n, out) != n) {
            ok = 0;
        }
    }

    /* A read error, or a target that cannot be closed, fails the copy. */
    if (ferror(in) || fclose(out) != 0) {
        ok = 0;
    }

    fclose(in);

    return ok;
}

/* The bytes on their way to the disk before anything counts on them. */
static void settle(FILE* f) {
    fflush(f);
#if defined(_WIN32)
    _commit(_fileno(f));
#else
    fsync(fileno(f));
#endif
}

/* Puts the finished copy `temp` in place of the save `target`, which stays as `<target>.bak`; 0
 * (and the save as it was) for a copy the game would not load. */
static int put_in_place(const char* temp, const char* target) {
    char previous[1100];

    /* A copy the game would not load never replaces the save. */
    if (!sibling(target, ".bak", previous, sizeof previous) || !is_a_players_save(temp)) {
        remove(temp);
        return 0;
    }

    FILE* there = fopen(target, "rb");

    /* The save that is there now becomes the `.bak`. */
    if (there != NULL) {
        fclose(there);
        remove(previous);
        rename(target, previous);
    }

    /* When the copy cannot take the save's name, the `.bak` goes back to it. */
    if (rename(temp, target) != 0) {
        rename(previous, target);
        remove(temp);
        return 0;
    }

    return 1;
}

/* Writes a whole save as `slot` of the redirect folder (coop_save_write), in place at once. */
int openrac_game_card_write(int slot, const uint8_t* bytes, uint32_t size) {
    char target[1024], temp[1100];

    /* Only the redirect mode with a whole save to write and a path for it writes anything. */
    if (card_mode != CARD_REDIRECT || bytes == NULL || size == 0
        || !redirect_path(slot, target, sizeof target)
        || !sibling(target, ".tmp", temp, sizeof temp)) {
        return 0;
    }

    FILE* f = fopen(temp, "wb");

    /* A copy that cannot be made leaves the save as it was. */
    if (f == NULL) {
        return 0;
    }

    const int written = fwrite(bytes, 1, size, f) == size;

    settle(f);
    fclose(f);

    /* A short write, or a copy the game would not load, leaves the save as it was. */
    if (!written || !put_in_place(temp, target)) {
        remove(temp);
        return 0;
    }

    mark_save(target);

    return 1;
}

/* Starts the private copy of the redirect folder's save the game's write goes to; the game's own
 * `slot` unless the mod named one. Fills `target` and `temp`; 0 when there can be no copy. */
static int start_redirect(
    int slot, char* target, size_t target_size, char* temp, size_t temp_size
) {
    char previous[1100];

    /* No path for the save, its copy or its `.bak` means no copy. */
    if (!redirect_path(card_slot >= 0 ? card_slot : slot, target, target_size)
        || !sibling(target, ".tmp", temp, temp_size)
        || !sibling(target, ".bak", previous, sizeof previous)) {
        return 0;
    }

    /* The copy starts from the save, or from its `.bak` when the save is missing. */
    if (copy_file(target, temp) || copy_file(previous, temp)) {
        return 1;
    }
    /* Nothing yet: a whole save written over it is a save, a part of one comes to nothing. */
    FILE* f = fopen(temp, "wb");

    /* A copy that cannot be made means no copy. */
    if (f == NULL) {
        return 0;
    }

    fclose(f);

    return 1;
}

/* Whether a file is at `path`. */
static int is_there(const char* path) {
    FILE* f = fopen(path, "rb");

    /* A file that cannot be opened is not there. */
    if (f == NULL) {
        return 0;
    }

    fclose(f);

    return 1;
}

/* ---- A save the game clears ----
 *
 * The game can empty a slot that holds a player's game: its card page's "create a new save" writes
 * every slot blank (Going Commando offers it when its folder lists a file it does not know), and it
 * deletes a folder it takes for damaged. Before the first such loss of a run, the game's folder is
 * copied into `.backup_<seconds>_before_the_game_cleared_a_save` on its card, the form the
 * launcher's save manager lists and restores (launcher/core/src/saves.rs, backup_card). The game
 * still does what it asked; the backup only keeps a way back. */

/* This run's backup folder, "" until the game first clears a save. */
static char backup_dir[1024];

/* The part of `path` after its last separator. */
static const char* base_name(const char* path) {
    const char* slash = strrchr(path, '/');
    const char* back = strrchr(path, '\\');

    /* On Windows the last separator may be a backslash. */
    if (back != NULL && (slash == NULL || back > slash)) {
        slash = back;
    }

    return slash != NULL ? slash + 1 : path;
}

/* The folder `path` is in: `path` up to the separator before its last part; 0 when it has no
 * folder or the folder does not fit `out`. */
static int folder_of(const char* path, char* out, size_t size) {
    const size_t length = (size_t)(base_name(path) - path);

    /* A separator and at least one character before it. */
    if (length < 2 || length > size) {
        return 0;
    }

    memcpy(out, path, length - 1);
    out[length - 1] = '\0';

    return 1;
}

/* Copies each file of the folder `dir` into the folder `data` names. */
static void copy_into_backup(const char* dir, const char* name, void* data) {
    char from[1100], to[1100];

    /* Paths too long for the buffers are skipped. */
    if (snprintf(from, sizeof from, "%s/%s", dir, name) >= (int)sizeof from
        || snprintf(to, sizeof to, "%s/%s", (const char*)data, name) >= (int)sizeof to) {
        return;
    }

    /* Only files: "." and ".." and any folder inside are no part of a save. */
    if (!is_dir(from)) {
        copy_file(from, to);
    }
}

/* Makes this run's backup of the game's folder `folder` (the folder of the save being cleared, as
 * it is now); 0 when it cannot be made. */
static int start_backup(const char* folder) {
    char card[1024], copy[1100];

    /* The card is the folder the game's folder is in. */
    if (!folder_of(folder, card, sizeof card)
        || snprintf(
               backup_dir,
               sizeof backup_dir,
               "%s/.backup_%lld_before_the_game_cleared_a_save",
               card,
               (long long)time(NULL)
           ) >= (int)sizeof backup_dir
        || snprintf(copy, sizeof copy, "%s/%s", backup_dir, base_name(folder))
               >= (int)sizeof copy) {
        backup_dir[0] = '\0';
        return 0;
    }

    make_dir(backup_dir);
    make_dir(copy);

    /* A folder that cannot be listed leaves no backup to restore from. */
    if (!is_dir(copy) || !each_name(folder, copy_into_backup, copy)) {
        backup_dir[0] = '\0';
        return 0;
    }

    fprintf(stderr, "[info] the game cleared a save; the card before it is in %s\n", backup_dir);

    return 1;
}

/* Puts `bytes`, the player's save the game is clearing at `path`, into this run's backup. */
static void keep_cleared_save(const char* path, const uint8_t* bytes, long size) {
    char folder[1024], kept[1300];

    /* A save with no folder has no backup to go in. */
    if (!folder_of(path, folder, sizeof folder)) {
        return;
    }

    /* One backup a run: a new game written over all slots is one loss, not four. */
    if (backup_dir[0] == '\0' && !start_backup(folder)) {
        return;
    }

    /* A path too long for the buffer is not kept. */
    if (snprintf(kept, sizeof kept, "%s/%s/%s", backup_dir, base_name(folder), base_name(path))
        >= (int)sizeof kept) {
        return;
    }

    FILE* f = fopen(kept, "wb");

    /* A copy that cannot be made is left out; the game's clear goes on. */
    if (f == NULL) {
        return;
    }

    fwrite(bytes, 1, (size_t)size, f);
    fclose(f);
}

/* The player's save at `path` in a buffer the caller frees, before the game writes over it; NULL
 * for a slot that holds no game. */
static uint8_t* players_save_bytes(const char* path, long* size_out) {
    /* Without the host's answer, or for a file that is no save, there is nothing to keep. */
    if (openrac_game_play_host == NULL || openrac_game_play_host->save_info == NULL
        || save_slot_of(base_name(path)) < 0) {
        return NULL;
    }

    uint8_t* bytes = read_whole(path, size_out);
    int32_t level = 0, bolts = 0, gold_bolts = 0, seconds = 0;

    /* A blank slot has nothing to lose. */
    if (bytes != NULL
        && openrac_game_play_host->save_info(
               bytes, (uint32_t)*size_out, &level, &bolts, &gold_bolts, &seconds
           ) == 0) {
        free(bytes);
        return NULL;
    }

    return bytes;
}

/* Starts this run's backup before the game deletes the file at `path`, when a save beside it
 * holds a player's game. */
static void keep_folder_before_delete(const char* path) {
    char folder[1024], save[1300], name[64];

    /* Without the host's save names no slot can be read. */
    if (openrac_game_play_host == NULL || openrac_game_play_host->save_file == NULL
        || !folder_of(path, folder, sizeof folder)) {
        return;
    }

    /* Any slot with a game in it is worth the copy. */
    for (int slot = 0; slot < openrac_game_play_host->save_slots; slot++) {
        /* A slot file name and path that fit, holding a game, start the backup. */
        if (snprintf(name, sizeof name, openrac_game_play_host->save_file, slot) < (int)sizeof name
            && snprintf(save, sizeof save, "%s/%s", folder, name) < (int)sizeof save
            && is_a_players_save(save)) {
            start_backup(folder);
            return;
        }
    }
}

/* What the filter makes of opening `path` with `mode`. */
static int fate_of(const char* path, int mode) {
    /* Without the filter, or for an open that reads only, the open goes as asked. */
    if (card_mode == CARD_PASS || (mode & (2 | 0x200)) == 0) {
        return FATE_ASKED;
    }
    /* A save's file goes where the filter says, created or written: a create-mode open of a save
     * not on the card yet would otherwise make it there. */
    const char* slash = strrchr(path, '/');

    /* A file that is not a save: a write over one that is there is dropped, a new one made. */
    if (save_slot_of(slash != NULL ? slash + 1 : path) < 0) {
        return is_there(path) ? FATE_DROPPED : FATE_ASKED;
    }

    return card_mode == CARD_REDIRECT ? FATE_REDIRECTED : FATE_DROPPED;
}

/* sceMcOpen(port, slot, name, mode): mode 1 read, 2 write, 3 both, 0x200 create. */
int openrac_lib_sceMcOpen(int port, int slot, gaddr name, int mode) {
    (void)slot;
    char path[1024];
    int foreign = 0;

    /* A missing name is refused before a command starts, so sceMcSync reports nothing new. */
    if (no_name(name)) {
        return MC_NO_NAME;
    }

    trace((const char*)G(name), mode);

    /* No card, or a path too long, is the library's "no card". */
    if (!card_present(port)
        || !card_path_of(port, (const char*)G(name), path, sizeof path, &foreign)) {
        return finish(MC_OPEN, MC_NO_CARD);
    }

    /* Another game's file is only ever read. */
    if (foreign && (mode & (2 | 0x200)) != 0) {
        return finish(MC_OPEN, MC_FAILED);
    }

    int fd = -1;

    /* The first free descriptor is the file's. */
    for (int i = 0; i < MAX_FILES; i++) {
        /* A free one is taken. */
        if (files[i] == NULL) {
            fd = i;
            break;
        }
    }

    /* All files open: the open fails (-7, assumed to be the library's "too many open files"). */
    if (fd < 0) {
        return finish(MC_OPEN, -7);
    }

    FILE* f = NULL;
    int fate = foreign ? FATE_ASKED : fate_of(path, mode);

    /* Another game's file is opened to read. */
    if (foreign) {
        f = fopen(path, "rb");
    } else if (fate == FATE_REDIRECTED) {
        const char* slash = strrchr(path, '/');
        char temp[1100];

        /* The write goes to a private copy of the save in the redirect folder. */
        if (start_redirect(
                save_slot_of(slash != NULL ? slash + 1 : path), path, sizeof path, temp, sizeof temp
            )) {
            f = fopen(temp, "r+b");
        }

        /* No copy can be made (a full disk): the write comes to nothing, never to the save. */
        if (f == NULL) {
            /* No copy can be made (a full disk): the write comes to nothing, never to the save. */
            fate = FATE_DROPPED;
            f = fopen(path, "rb");
        }
    } else if (fate == FATE_DROPPED) {
        f = fopen(path, "rb");

        /* A dropped write opens the file to read, or a temporary file for a save not there yet. */
        if (f == NULL && (mode & 0x200) != 0) {
            /* A save the card does not have, created while writes are dropped: the game writes
             * to nothing and is told it went well, as for any dropped write. */
            f = tmpfile();
        }
    } else if (mode & 0x200) {
        f = fopen(path, "r+b");

        /* A create-mode open makes the file when it is missing. */
        if (f == NULL) {
            f = fopen(path, "w+b");
        }
    } else if (mode & 2) {
        /* A write-mode open without create needs the file there already. */
        f = fopen(path, "r+b");
    } else {
        /* A read-mode open. */
        f = fopen(path, "rb");
    }

    /* A file that could not be opened is "not found". */
    if (f == NULL) {
        return finish(MC_OPEN, MC_NOT_FOUND);
    }

    files[fd] = f;
    snprintf(file_paths[fd], sizeof file_paths[fd], "%s", path);
    file_before[fd] = NULL;

    /* A player's save opened to be written as asked: kept until the close shows what it became. */
    if (fate == FATE_ASKED && !foreign && (mode & (2 | 0x200)) != 0) {
        file_before[fd] = players_save_bytes(path, &file_before_size[fd]);
    }

    file_written[fd] = 0;
    file_fate[fd] = fate;
    file_read[fd] = 0;
    file_foreign[fd] = foreign;

    return finish(MC_OPEN, fd);
}

/* sceMcClose(fd) */
int openrac_lib_sceMcClose(int fd) {
    trace(fd >= 0 && fd < MAX_FILES ? file_paths[fd] : "", fd);

    /* A descriptor out of range or not open fails. */
    if (fd < 0 || fd >= MAX_FILES || files[fd] == NULL) {
        return finish(MC_CLOSE, MC_FAILED);
    }

    /* A redirected copy's bytes go to the disk before the close. */
    if (file_fate[fd] == FATE_REDIRECTED) {
        settle(files[fd]);
    }

    fclose(files[fd]);
    files[fd] = NULL;

    /* A player's game the write left a blank slot: the card page's new save. */
    if (file_before[fd] != NULL && file_written[fd] && !is_a_players_save(file_paths[fd])) {
        keep_cleared_save(file_paths[fd], file_before[fd], file_before_size[fd]);
    }

    free(file_before[fd]);
    file_before[fd] = NULL;

    /* Another game's save read: nothing of this game's to mark or take as the game in progress. */
    if (file_foreign[fd]) {
        file_foreign[fd] = 0;
        file_read[fd] = 0;
        return finish(MC_CLOSE, MC_OK);
    }

    /* The party's save the game wrote: in place now, whole, or not at all. */
    if (file_fate[fd] == FATE_REDIRECTED) {
        char temp[1100];

        /* The copy is the `.tmp` beside the redirect folder's save. */
        if (sibling(file_paths[fd], ".tmp", temp, sizeof temp)) {
            /* A copy the game never wrote to is dropped. */
            if (!file_written[fd]) {
                remove(temp);
            } else if (put_in_place(temp, file_paths[fd])) {
                mark_save(file_paths[fd]);
                tell_written(file_paths[fd]);
                card_saves++;
            }
        }

        file_written[fd] = 0;
        file_fate[fd] = FATE_ASKED;
        return finish(MC_CLOSE, MC_OK);
    }

    const char* slash = strrchr(file_paths[fd], '/');
    const int slot = save_slot_of(slash != NULL ? slash + 1 : file_paths[fd]);

    /* A save the game wrote: its mark is set or removed now, never half way through the write. */
    if (file_written[fd] && slot >= 0) {
        mark_save(file_paths[fd]);
        tell_written(file_paths[fd]);
    }

    /* A game saved, or a save read whole (Load Game: the slot list reads only each save's head):
     * the game in progress is that slot's. */
    if (slot >= 0 && (file_written[fd] || file_read[fd] > 0)) {
        long size = 0;
        int32_t seconds = 0;

        /* A player's save that was written, or read to its end, is the game in progress. */
        if (players_save(file_paths[fd], &size, &seconds)
            && (file_written[fd] || file_read[fd] >= size)) {
            openrac_game_save_in_use = slot;
            openrac_game_save_in_use_seconds = seconds;

            /* Read whole: its mark's mods carry into the game to come. */
            if (!file_written[fd]) {
                carry_from_save(file_paths[fd], seconds);
            }

            /* Read whole: the mods' data beside it is the game's to come. */
            if (!file_written[fd] && openrac_game_save_read != NULL) {
                openrac_game_save_read(file_paths[fd], slot);
            }
        }
    }

    file_written[fd] = 0;
    file_read[fd] = 0;

    return finish(MC_CLOSE, MC_OK);
}

/* sceMcSeek(fd, offset, whence) */
int openrac_lib_sceMcSeek(int fd, int offset, int whence) {
    /* A bad descriptor, or a seek that fails, fails the command. */
    if (fd < 0 || fd >= MAX_FILES || files[fd] == NULL || fseek(files[fd], offset, whence) != 0) {
        return finish(MC_SEEK, MC_FAILED);
    }

    return finish(MC_SEEK, (int)ftell(files[fd]));
}

/* sceMcRead(fd, buffer, size) */
int openrac_lib_sceMcRead(int fd, gaddr buffer, int size) {
    trace(fd >= 0 && fd < MAX_FILES ? file_paths[fd] : "", size);

    /* A descriptor out of range or not open fails. */
    if (fd < 0 || fd >= MAX_FILES || files[fd] == NULL) {
        return finish(MC_READ, MC_FAILED);
    }

    /* A negative size reads nothing. */
    const size_t wanted = size > 0 ? openrac_guest_span(buffer, (size_t)size) : 0;
    const size_t n = fread(G(buffer), 1, wanted, files[fd]);

    file_read[fd] += (long)n;

    return finish(MC_READ, (int)n);
}

/* sceMcWrite(fd, buffer, size) */
int openrac_lib_sceMcWrite(int fd, gaddr buffer, int size) {
    trace(fd >= 0 && fd < MAX_FILES ? file_paths[fd] : "", size);

    /* A descriptor out of range or not open fails. */
    if (fd < 0 || fd >= MAX_FILES || files[fd] == NULL) {
        return finish(MC_WRITE, MC_FAILED);
    }

    /* Another game's file is never written. */
    if (file_foreign[fd]) {
        return finish(MC_WRITE, MC_FAILED);
    }

    /* A dropped write moves on as if written, and the game is told it worked. */
    if (file_fate[fd] == FATE_DROPPED) {
        fseek(files[fd], size, SEEK_CUR);
        return finish(MC_WRITE, size);
    }

    /* A negative size writes nothing. */
    const size_t wanted = size > 0 ? openrac_guest_span(buffer, (size_t)size) : 0;
    const size_t n = fwrite(G(buffer), 1, wanted, files[fd]);

    fflush(files[fd]);
    file_written[fd] = 1;

    return finish(MC_WRITE, (int)n);
}

/* sceMcMkdir(port, slot, name) */
int openrac_lib_sceMcMkdir(int port, int slot, gaddr name) {
    (void)slot;
    char path[1024];

    struct stat st;
    int foreign = 0;

    /* A missing name is refused before a command starts, so sceMcSync reports nothing new. */
    if (no_name(name)) {
        return MC_NO_NAME;
    }

    trace((const char*)G(name), port);

    /* No card, or a path too long, is the library's "no card". */
    if (!card_present(port)
        || !card_path_of(port, (const char*)G(name), path, sizeof path, &foreign)) {
        return finish(MC_MKDIR, MC_NO_CARD);
    }

    /* Inside another game's folder, nothing is made; its own top folder is there already. */
    if (foreign) {
        return finish(MC_MKDIR, stat(path, &st) == 0 ? MC_EXISTS : MC_FAILED);
    }

    /* A folder that is there already is the library's "exists". */
    if (stat(path, &st) == 0) {
        return finish(MC_MKDIR, MC_EXISTS);
    }

    return finish(MC_MKDIR, make_dir(path) == 0 ? MC_OK : MC_FAILED);
}

/* sceMcDelete(port, slot, name): a file, or an empty folder. */
int openrac_lib_sceMcDelete(int port, int slot, gaddr name) {
    (void)slot;
    char path[1024];
    int foreign = 0;

    /* A missing name is refused before a command starts, so sceMcSync reports nothing new. */
    if (no_name(name)) {
        return MC_NO_NAME;
    }

    trace((const char*)G(name), port);

    /* No card, or a path too long, is the library's "no card". */
    if (!card_present(port)
        || !card_path_of(port, (const char*)G(name), path, sizeof path, &foreign)) {
        return finish(MC_DELETE, MC_NO_CARD);
    }

    /* Another game's saves are never deleted. */
    if (foreign) {
        return finish(MC_DELETE, MC_FAILED);
    }

    /* While a party plays nothing is deleted, and the game is told it worked. */
    if (card_mode != CARD_PASS) {
        return finish(MC_DELETE, MC_OK);
    }

    /* A file of a folder that holds a player's game: the card, and the file if it is a game, are
     * kept before it goes. */
    if (!is_dir(path)) {
        long size = 0;
        uint8_t* bytes = players_save_bytes(path, &size);

        /* The first file the game deletes may be its icon: the whole folder is copied then. */
        if (backup_dir[0] == '\0') {
            keep_folder_before_delete(path);
        }

        /* A game deleted after the run's backup was made is added to it. */
        if (bytes != NULL) {
            keep_cleared_save(path, bytes, size);
            free(bytes);
        }
    }

    /* A file goes with remove; a folder is tried with rmdir after. */
    if (remove(path) == 0) {
        return finish(MC_DELETE, MC_OK);
    }
#if defined(_WIN32)
    return finish(MC_DELETE, _rmdir(path) == 0 ? MC_OK : MC_NOT_FOUND);
#else
    return finish(MC_DELETE, rmdir(path) == 0 ? MC_OK : MC_NOT_FOUND);
#endif
}

/* sceMcFormat, sceMcUnformat: a folder is always formatted. */
int openrac_lib_sceMcFormat(int port, int slot) {
    (void)slot;
    return finish(MC_FORMAT, card_present(port) ? MC_OK : MC_NO_CARD);
}

int openrac_lib_sceMcUnformat(int port, int slot) {
    (void)slot;
    return finish(MC_UNFORMAT, card_present(port) ? MC_OK : MC_NO_CARD);
}

/* ---- Directories ---- */

/* One entry of sceMcGetDir's table, 64 bytes. */
typedef struct {
    uint8_t created[8];  /* reserved, second, minute, hour, day, month, year (16 bits) */
    uint8_t modified[8]; /* the same, for the last change */
    uint32_t size;       /* bytes; 0 for a folder */
    uint16_t attributes; /* MC_ATTR_FILE or MC_ATTR_DIR */
    uint16_t reserved1;
    uint32_t reserved2;
    uint32_t pda;
    char name[32];
} mc_entry;

/* The entries the listing hands out, at most MAX_ENTRIES; their count, and the next to hand out. */
#define MAX_ENTRIES 64
static mc_entry listing[MAX_ENTRIES];
static int listing_count, listing_next;

/* Writes `t` as local time in the card's 8-byte date form. */
static void stamp(uint8_t out[8], time_t t) {
    struct tm local;
#if defined(_WIN32)
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    out[0] = 0;
    out[1] = (uint8_t)local.tm_sec;
    out[2] = (uint8_t)local.tm_min;
    out[3] = (uint8_t)local.tm_hour;
    out[4] = (uint8_t)local.tm_mday;
    out[5] = (uint8_t)(local.tm_mon + 1);
    out[6] = (uint8_t)((local.tm_year + 1900) & 0xFF);
    out[7] = (uint8_t)((local.tm_year + 1900) >> 8);
}

/* Adds `name` of the folder `dir` to the listing, with its dates, size and attributes. */
static void add_entry(const char* dir, const char* name) {
    char path[1200];

    struct stat st;

    /* A full listing takes no more names. */
    if (listing_count >= MAX_ENTRIES) {
        return;
    }

    snprintf(path, sizeof path, "%s/%s", dir, name);
    mc_entry* e = &listing[listing_count++];

    memset(e, 0, sizeof *e);

    /* A name that cannot be read is listed with no dates, size or attributes. */
    if (stat(path, &st) == 0) {
        stamp(e->created, st.st_mtime);
        stamp(e->modified, st.st_mtime);
        e->size = S_ISDIR(st.st_mode) ? 0 : (uint32_t)st.st_size;
        e->attributes = S_ISDIR(st.st_mode) ? MC_ATTR_DIR : MC_ATTR_FILE;
    }

    snprintf(e->name, sizeof e->name, "%s", name);
}

/* Whether `name` is a file the computer keeps in a card's folders rather than one of the card's:
 * the port's save marks (`.mods`) and the mods' data beside the saves (`.moddata`, written through
 * a hidden temporary file), and what file browsers and other tools leave behind, all hidden
 * files (Finder's .DS_Store, the launcher's .backup_ folders) and Explorer's Thumbs.db and
 * desktop.ini, and PCSX2's folder cards' own files (_pcsx2_index in every folder,
 * _pcsx2_superblock at the top). A real card holds none of them, and the games count the entries
 * of their save folder: Going Commando takes its folder for no save at all unless it lists exactly
 * its own nine (func_00298F00, state 8), and then offers to create a new one, which writes every
 * slot empty. */
static int host_only(const char* name) {
    const size_t length = strlen(name);

    /* PCSX2's folder card files. */
    if (strncmp(name, "_pcsx2_", 7) == 0) {
        return 1;
    }

    /* The port's save marks. */
    if (length > 5 && strcmp(name + length - 5, ".mods") == 0) {
        return 1;
    }

    /* The mods' data beside the saves. */
    if (length > 8 && strcmp(name + length - 8, ".moddata") == 0) {
        return 1;
    }

    /* Hidden files, but not the "." and ".." every folder lists. */
    if (name[0] == '.') {
        return strcmp(name, ".") != 0 && strcmp(name, "..") != 0;
    }

    static const char* const clutter[] = {"Thumbs.db", "desktop.ini"};

    /* Explorer's files, compared without case. */
    for (size_t i = 0; i < sizeof clutter / sizeof clutter[0]; i++) {
        const char* a = name;
        const char* b = clutter[i];

        /* Characters are compared until one differs or a name ends. */
        while (*a && *b && (*a | 0x20) == (*b | 0x20)) {
            a++;
            b++;
        }

        /* Both names ended together: they are the same. */
        if (*a == 0 && *b == 0) {
            return 1;
        }
    }

    return 0;
}

/* Whether `name` is listed for `pattern`, "*" or an exact name; never a file of the computer's. */
static int matches(const char* pattern, const char* name) {
    /* Files of the computer's, not the card's: the game never sees them. */
    if (host_only(name)) {
        return 0;
    }

    /* "*" lists every name. */
    if (strcmp(pattern, "*") == 0) {
        return 1;
    }

    return strcmp(pattern, name) == 0;
}

/* Whether the listing has an entry called `name` already. */
static int listed(const char* name) {
    /* The listing is searched name by name. */
    for (int i = 0; i < listing_count; i++) {
        /* A name listed already is found. */
        if (strcmp(listing[i].name, name) == 0) {
            return 1;
        }
    }

    return 0;
}

/* What a listing collects: the names in one folder matching its pattern; `folders_only` for the
 * other cards' tops, which give only their save folders. */
typedef struct {
    const char* pattern; /* The pattern a name must match: "*" or the name. */
    int folders_only;    /* Set for another card's top: only its folders are listed. */
} listing_filter;

/* Adds `name` to the listing when it passes the filter `data` and is not listed yet. */
static void list_name(const char* dir, const char* name, void* data) {
    const listing_filter* filter = (const listing_filter*)data;

    /* A name the pattern does not take, or one listed already, is skipped. */
    if (!matches(filter->pattern, name) || listed(name)) {
        return;
    }

    /* Another card's top gives only its folders. */
    if (filter->folders_only) {
        char path[1200];

        /* Dot names of another card are skipped. */
        if (name[0] == '.') {
            return; /* another card's "." and "..": the root's own are listed already */
        }

        /* A path too long for the buffer, or a file, is skipped. */
        if (snprintf(path, sizeof path, "%s/%s", dir, name) >= (int)sizeof path || !is_dir(path)) {
            return;
        }
    }

    add_entry(dir, name);
}

/* The other cards in name order, as neighbour_card takes the first by name that has a folder. */
typedef struct {
    char names[32][64]; /* The card folder names, at most 32. */
    int count;          /* The names held. */
} card_names;

/* Adds `name` to the card list when it is a card folder and there is room. */
static void collect_card(const char* parent, const char* name, void* data) {
    (void)parent;
    card_names* cards = (card_names*)data;

    /* At most 32 card folders, with names that fit, are kept. */
    if (cards->count < 32 && is_serial_folder(name) && strlen(name) < sizeof cards->names[0]) {
        snprintf(cards->names[cards->count++], sizeof cards->names[0], "%s", name);
    }
}

/* Orders two card names for qsort. */
static int by_name(const void* a, const void* b) {
    return strcmp((const char*)a, (const char*)b);
}

/* Fills the listing for `spec` (a folder and a pattern; "/name" from the root) on `port`'s card. */
static void list(int port, const char* spec) {
    char dir_part[512], pattern[64], path[1024], root[1024];
    const char* slash = strrchr(spec, '/');
    int foreign = 0;

    listing_count = listing_next = 0;

    /* A spec with no folder lists the current folder. */
    if (slash == NULL) {
        snprintf(dir_part, sizeof dir_part, "%s", "");
        snprintf(pattern, sizeof pattern, "%s", spec);
    } else {
        /* A spec from the root ("/name") lists the root, whatever the current folder. */
        snprintf(dir_part, sizeof dir_part, "%.*s", (int)(slash == spec ? 1 : slash - spec), spec);
        snprintf(pattern, sizeof pattern, "%s", slash + 1);
    }

    /* A folder path too long for the buffer lists nothing. */
    if (!card_path_of(port, dir_part, path, sizeof path, &foreign)) {
        return;
    }

    listing_filter filter = {pattern, 0};

    each_name(path, list_name, &filter);

    /* The first card's root also holds the other games' save folders it does not have itself. */
    if (port != 0 || foreign || !card_path(port, "/", root, sizeof root)
        || strcmp(path, root) != 0) {
        return;
    }

    char parent[1024], own[256];

    /* No card parent, no other cards to show. */
    if (!card_parent(parent, sizeof parent, own, sizeof own)) {
        return;
    }

    card_names cards;

    cards.count = 0;
    each_name(parent, collect_card, &cards);
    qsort(cards.names, (size_t)cards.count, sizeof cards.names[0], by_name);
    listing_filter folders = {pattern, 1};

    /* Each other card's save folders are listed, in name order. */
    for (int i = 0; i < cards.count; i++) {
        char card[1200];

        /* The first card's own folder is listed already. */
        if (strcmp(cards.names[i], own) != 0
            && snprintf(card, sizeof card, "%s/%s", parent, cards.names[i]) < (int)sizeof card) {
            each_name(card, list_name, &folders);
        }
    }
}

/* sceMcGetDir(port, slot, name, mode, max entries, table): mode 0 starts a
 * listing, otherwise it continues one. */
int openrac_lib_sceMcGetDir(
    int port, int slot, gaddr name, unsigned int mode, int max, gaddr table
) {
    (void)slot;

    /* A missing name is refused before a command starts, so sceMcSync reports nothing new. */
    if (no_name(name)) {
        return MC_NO_NAME;
    }

    trace((const char*)G(name), (int)mode);

    /* No card in the port is the library's "no card". */
    if (!card_present(port)) {
        return finish(MC_GET_DIR, MC_NO_CARD);
    }

    /* Mode 0 starts a new listing; any other mode continues the last one. */
    if (mode == 0) {
        list(port, (const char*)G(name));
    }

    int n = 0;

    /* Entries go into the game's table until it is full or the listing ends. */
    while (n < max && listing_next < listing_count) {
        memcpy(G(table + (gaddr)n * sizeof(mc_entry)), &listing[listing_next++], sizeof(mc_entry));
        n++;
    }

    return finish(MC_GET_DIR, n);
}

/* sceMcChdir(port, slot, path, old path): enters a folder of the card, from
 * its root when the path starts with '/'; "." and ".." work as usual. A folder
 * that does not exist leaves the current one and reports not found. The old
 * path, when asked for, is written as an absolute one. */
int openrac_lib_sceMcChdir(int port, int slot, gaddr path, gaddr old_path) {
    (void)slot;
    trace(path != 0 ? (const char*)G(path) : "", port);

    /* No card in the port is the library's "no card". */
    if (!card_present(port)) {
        return finish(MC_CHDIR, MC_NO_CARD);
    }

    char* cur = current_dir[port != 0];

    /* The game may ask for the folder it is leaving. */
    if (old_path != 0) {
        snprintf((char*)G(old_path), 1024, "/%s", cur);
    }

    const char* p = (const char*)G(path);
    char next[512];

    snprintf(next, sizeof next, "%s", *p == '/' ? "" : cur);

    /* The path is taken one part at a time. */
    while (*p) {
        /* Separators between parts are skipped. */
        while (*p == '/') {
            p++;
        }

        size_t len = strcspn(p, "/");

        /* An empty part or "." stays in the folder. */
        if (len == 0 || (len == 1 && p[0] == '.')) {
            /* nothing */
        } else if (len == 2 && p[0] == '.' && p[1] == '.') {
            char* slash = strrchr(next, '/');

            /* ".." goes up one folder, to the root at most. */
            if (slash != NULL) {
                *slash = '\0';
            } else {
                next[0] = '\0';
            }
        } else {
            /* A folder name goes on the end of the path. */
            size_t used = strlen(next);

            /* A path too long for the buffer fails, and the folder stays. */
            if (used + len + 2 > sizeof next) {
                return finish(MC_CHDIR, MC_FAILED);
            }

            snprintf(next + used, sizeof next - used, "%s%.*s", used ? "/" : "", (int)len, p);
        }

        p += len;
    }

    char full[1024];

    struct stat st;
    char saved[512];

    snprintf(saved, sizeof saved, "%s", cur);
    snprintf(cur, sizeof current_dir[0], "%s", next);
    int foreign = 0;

    /* A folder that is not on the disk is "not found", and the old folder comes back. */
    if (!card_path_of(port, "", full, sizeof full, &foreign) || stat(full, &st) != 0
        || !S_ISDIR(st.st_mode)) {
        snprintf(cur, sizeof current_dir[0], "%s", saved);
        return finish(MC_CHDIR, MC_NOT_FOUND);
    }

    return finish(MC_CHDIR, MC_OK);
}

/* sceMcSync(mode, command, result): 1 when a command has finished (always,
 * once), -1 when none is running. With the library's state in the game's
 * memory, as the console's sceMcSync once the IOP has answered: the command
 * word handed out and cleared, the result word handed out. */
int openrac_lib_sceMcSync(int mode, gaddr cmd, gaddr result) {
    (void)mode;

    /* With the library's state in game memory, the result is read from there. */
    if (state_command != 0) {
        /* No command word: no command has finished. */
        if (GREF(int, state_command) == 0) {
            return -1;
        }

        /* The game may leave out the command it does not want. */
        if (cmd != 0) {
            GREF(int, cmd) = GREF(int, state_command);
        }

        GREF(int, state_command) = 0;

        /* The game may leave out the result it does not want. */
        if (result != 0) {
            GREF(int, result) = GREF(int, state_result);
        }

        return 1;
    }

    /* No finished command to report. */
    if (!have_pending) {
        return -1;
    }

    have_pending = 0;

    /* The game may leave out the command it does not want. */
    if (cmd != 0) {
        GREF(int, cmd) = pending_cmd;
    }

    /* The game may leave out the result it does not want. */
    if (result != 0) {
        GREF(int, result) = pending_result;
    }

    return 1;
}
