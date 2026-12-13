/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The games' printf conversions (game/common/lib/guest_format.c) on a small game memory: the
 * conversions the menus and message boxes use, and a %s argument that is no game address. Up Your
 * Arsenal's message box (func_L01_004CDF20) can pass sprintf leftovers where a string should be,
 * such as 0xFFFFFFC0 (seen in game code); that prints as "(null)". */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openrac/guest.h"

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "guest format test failed at line %d: %s\n", __LINE__, #condition);    \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* The game's memory: the console's 32 MiB, of which the test writes the first kilobyte. */
static uint8_t* memory;
/* The console's scratchpad, mapped at GUEST_SCRATCHPAD. */
static uint8_t scratchpad[GUEST_SCRATCHPAD_SIZE];

/* Returns the host pointer of the game address `address`, in the scratchpad or main memory. */
static void* test_guest(gaddr address) {
    /* The scratchpad sits apart from main memory. */
    if (address >= GUEST_SCRATCHPAD && address - GUEST_SCRATCHPAD < GUEST_SCRATCHPAD_SIZE) {
        return scratchpad + (address - GUEST_SCRATCHPAD);
    }

    CHECK(address < GUEST_RAM_SIZE);

    return memory + address;
}

#undef G
#define G(address) test_guest((gaddr)(address))
#include "../game/common/lib/guest_format.c"

/* Formats `f` and its arguments into `out` as the game's printf would; returns the length. */
static int format(char* out, size_t size, const char* f, ...) {
    va_list args;
    int n;

    va_start(args, f);
    n = openrac_guest_vformat(out, size, f, args);
    va_end(args);

    return n;
}

/* Formats `f` and its arguments into the game's memory at `buffer`; returns the length. */
static int sprint(gaddr buffer, const char* f, ...) {
    va_list args;
    int n;

    va_start(args, f);
    n = openrac_guest_vsprintf(buffer, f, args);
    va_end(args);

    return n;
}

/* Runs the conversion checks of the file comment. */
int main(void) {
    char out[64];

    memory = calloc(GUEST_RAM_SIZE, 1);
    CHECK(memory != NULL);
    openrac_guest_ram_size = GUEST_RAM_SIZE;
    strcpy((char*)memory + 0x100, "Yes");

    CHECK(format(out, sizeof out, "%s%c%s%c%d", 0x100, '-', 0x100, ' ', 42) == 10);
    CHECK(strcmp(out, "Yes-Yes 42") == 0);
    CHECK(format(out, sizeof out, "[%5.2f|%-4d|%04x|%%]", 1.5, 7, 0xAB) == 19);
    CHECK(strcmp(out, "[ 1.50|7   |00ab|%]") == 0);

    /* The same string by its uncached alias. */
    CHECK(format(out, sizeof out, "%s", GUEST_RAM_UNCACHED + 0x100) == 3);
    CHECK(strcmp(out, "Yes") == 0);

    /* No string: 0, and addresses that are no memory (such leftovers). */
    CHECK(format(out, sizeof out, "<%s>", 0) == 8);
    CHECK(strcmp(out, "<(null)>") == 0);
    CHECK(format(out, sizeof out, "<%s>", (int)0xFFFFFFC0u) == 8);
    CHECK(strcmp(out, "<(null)>") == 0);
    CHECK(format(out, sizeof out, "<%s>", (int)0x7FFFFFF0) == 8);
    CHECK(strcmp(out, "<(null)>") == 0);

    /* Text in the scratchpad, where the save notice of Up Your Arsenal's message box is built. */
    strcpy((char*)scratchpad + 0x10, "Progress is saving.");
    CHECK(format(out, sizeof out, "%s%c%s", GUEST_SCRATCHPAD + 0x10, '\n', 0x100) == 23);
    CHECK(strcmp(out, "Progress is saving.\nYes") == 0);

    /* A star's width or precision comes from the next argument: Up Your Arsenal's online game name
     * ("%.*s's"); a negative precision counts as none, a negative width pads on the right. */
    memcpy(memory + 0x140, "Tester", sizeof "Tester");
    CHECK(format(out, sizeof out, "%.*s's", 4, 0x140) == 6);
    CHECK(strcmp(out, "Test's") == 0);
    CHECK(format(out, sizeof out, "%.*s's", 15, 0x140) == 8);
    CHECK(strcmp(out, "Tester's") == 0);
    CHECK(format(out, sizeof out, "[%.*s]", -1, 0x140) == 8);
    CHECK(strcmp(out, "[Tester]") == 0);
    CHECK(format(out, sizeof out, "[%*d|%*d]", 4, 7, -3, 5) == 10);
    CHECK(strcmp(out, "[   7|5  ]") == 0);

    /* The output is cut to the buffer and terminated. */
    CHECK(format(out, 5, "%s%s", 0x100, 0x100) == 4);
    CHECK(strcmp(out, "YesY") == 0);

    /* sprintf: the text lands in the game's memory, terminated over what was there. */
    memset(memory + 0x200, 'x', 16);
    CHECK(sprint(0x200, "%s %d", 0x100, 7) == 5);
    CHECK(strcmp((const char*)memory + 0x200, "Yes 7") == 0);
    CHECK(memory[0x206] == 'x');
    free(memory);

    return 0;
}
