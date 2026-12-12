/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game/rac2/host/options_language.h"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

int openrac_game_language = 1;
static int remembered_console = -1;

void openrac_game_set_option(const char* key, int value) {
    CHECK(strcmp(key, "game_language") == 0);
    remembered_console = value;
}

/* The language switch in PAL InitOnce (func_PAL_002914E0), which runs after ResetSoundState.
 * This models that switch; it does not run the game or its menus. */
static int pal_boot_language(void) {
    switch (openrac_game_language) {
        case 2:
            return 2;
        case 4:
            return 3;
        case 3:
            return 4;
        case 5:
            return 5;
        default:
            return 0;
    }
}

int main(void) {
    const int indexes[] = {0, 2, 3, 4, 5};
    const int console_codes[] = {1, 2, 4, 3, 5};

    for (unsigned i = 0; i < sizeof(indexes) / sizeof(indexes[0]); ++i) {
        /* The saved game index restored at the first sound reset must survive PAL InitOnce. */
        openrac_game_language = 1;
        rac2_remember_console_language(indexes[i]);
        CHECK(openrac_game_language == console_codes[i]);
        CHECK(remembered_console == console_codes[i]);
        CHECK(pal_boot_language() == indexes[i]);
        /* A restart starts with the remembered console code, even without an index setting. */
        openrac_game_language = remembered_console;
        CHECK(pal_boot_language() == indexes[i]);

        /* Every other menu choice must also survive the title's next InitOnce. */
        for (unsigned j = 0; j < sizeof(indexes) / sizeof(indexes[0]); ++j) {
            rac2_remember_console_language(indexes[j]);
            CHECK(pal_boot_language() == indexes[j]);
        }
    }

    const int invalid[] = {-1, 1, 6, 255};

    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        openrac_game_language = 5;
        remembered_console = -1;
        rac2_remember_console_language(invalid[i]);
        CHECK(openrac_game_language == 5);
        CHECK(remembered_console == -1);
    }

    return 0;
}
