/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The level modules of Size Matters (NTSC-U): the front end and each level are relocatable files
 * (LVL/FRONTEND.REL, LVL/LEVEL_NN.REL) that the game loads into its heap, one at a time, relocates and
 * runs in a thread. The game's own loader does all of that here too. Three things are left for the port:
 *
 * - which module is loaded: a code address then means that module's function (overlay_hook);
 * - where it is: the port's C has the addresses of the console's place for each module, so the heap has
 *   to give the same place, which is checked;
 * - its main function: on the console, linking the module writes the address of lib_main into two
 *   instructions of MODULE_LoadModule. Compiled C cannot be changed so; the module's own table of
 *   symbols has the address. */
#include <string.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

/* The original (libraries.tsv `wrap`). */
int game_MODULE_LoadModule__FPCc__game(gaddr path);
int game_MODULE_UnloadModule__Fi__game(int id);
void func_01E67040__game(void);

/* The game's table of loaded modules: eight of 0x418 bytes. */
#define MODULE_TABLE 0x01FBE750u
#define MODULE_ENTRY 0x418u
/* In an entry: the module's address and its main function. */
#define MODULE_BASE 4u
#define MODULE_MAIN 0xCu
/* In a module: the table of symbols and their number; a symbol is {name, address, ...}, 12 bytes. */
#define SYMBOL_TABLE 0xCu
#define SYMBOL_COUNT 0x10u
#define SYMBOL_BYTES 12u

/* g_McpGlobals: the level that the game goes to, and the one that it comes from. */
#define LEVEL_NEXT 0x01F4A744u
#define LEVEL_BEFORE 0x01F4A748u
/* The levels: the front end, the first one of a new game, and the last. */
#define LEVEL_MENU 0
#define LEVEL_FIRST 1
#define LEVEL_LAST 24

/* The module that is loaded: 0 for the front end, NN for LEVEL_NN. */
static int loaded = OPENRAC_OVERLAY_EXE;

int openrac_game_loaded_overlay(void) {
    return loaded;
}

void openrac_game_restore_overlay(int overlay) {
    loaded = overlay;
    openrac_guest_set_overlay(overlay);
}

/* The number of the module in the file `path`: 0 for FRONTEND.REL, NN for LEVEL_NN.REL, else the
 * executable's. */
static int number_of(const char* path) {
    const char* level = strstr(path, "LEVEL_");

    /* Two digits follow. */
    if (level != NULL && level[6] >= '0' && level[6] <= '9' && level[7] >= '0' && level[7] <= '9') {
        return (level[6] - '0') * 10 + (level[7] - '0');
    }

    return strstr(path, "FRONTEND") != NULL ? 0 : OPENRAC_OVERLAY_EXE;
}

/* The address of the module's symbol `name`, 0 when it has none. */
static gaddr symbol(gaddr module, const char* name) {
    const gaddr table = GREF(gaddr, module + SYMBOL_TABLE);
    const uint32_t count = GREF(uint32_t, module + SYMBOL_COUNT);

    for (uint32_t i = 0; i < count; i++) {
        const gaddr entry = table + i * SYMBOL_BYTES;

        /* The loader has made the names' addresses whole. */
        if (strcmp((const char*)G(GREF(gaddr, entry)), name) == 0) {
            return GREF(gaddr, entry + 4);
        }
    }

    return 0;
}

/* MODULE_LoadModule: loads the module file `path`. Its place in the table, or an error below 0. */
int game_MODULE_LoadModule__FPCc(gaddr path) {
    const int before = loaded;
    const int number = number_of((const char*)G(path));

    /* The module's constructors run before the loader returns. */
    openrac_game_restore_overlay(number);
    const int id = game_MODULE_LoadModule__FPCc__game(path);

    /* It was not loaded. */
    if (id < 0) {
        openrac_game_restore_overlay(before);
        return id;
    }

    const gaddr entry = MODULE_TABLE + (gaddr)id * MODULE_ENTRY;
    const gaddr base = GREF(gaddr, entry + MODULE_BASE);

    /* The port's C for the module knows one place only. */
    if (openrac_guest_module_base(number) != base) {
        openrac_game_crash("a level module is not where the console loads it");
    }

    GREF(gaddr, entry + MODULE_MAIN) = symbol(base, "lib_main__FiPPc");

    return id;
}

/* MODULE_UnloadModule: gives module `id` back. 0, or an error below 0. */
int game_MODULE_UnloadModule__Fi(int id) {
    const int result = game_MODULE_UnloadModule__Fi__game(id);

    /* Its destructors have run. */
    if (result == 0) {
        openrac_game_restore_overlay(OPENRAC_OVERLAY_EXE);
    }

    return result;
}

/* The start of the flight to a level: its module is loaded meanwhile. With --level N, a new game, which goes to the first
 * level from the menu, goes to level N. */
void func_01E67040(void) {
    if (openrac_game_start_level > LEVEL_FIRST && openrac_game_start_level <= LEVEL_LAST
        && GREF(int32_t, LEVEL_NEXT) == LEVEL_FIRST && GREF(int32_t, LEVEL_BEFORE) <= LEVEL_MENU) {
        GREF(int32_t, LEVEL_NEXT) = openrac_game_start_level;
    }

    func_01E67040__game();
}
