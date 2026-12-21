/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The on-screen keyboard's delete key (port/game/rac3-pal/host/mp_keyboard.c) on a keyboard in test
 * memory. The game's own delete is the test's, as L39_006AB8A8 does it, and the pointer before the
 * text is one of the port's stack, whose top byte has the bit of half a letter. No disc data. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp/game_protos.h"
#include "openrac/guest.h"

/* Prints the line of a failed check and ends the test with 1. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* The keyboard, and its pointer to the caller's buffer, its text and the text's length. */
#define KEYBOARD 0x1000u
#define POINTER (KEYBOARD + 0x2C4u)
#define TEXT (KEYBOARD + 0x2C8u)
#define LENGTH (KEYBOARD + 0x390u)
#define STACK_POINTER 0xE00FFF00u

uint8_t* openrac_guest_base;

/* The game's delete: the last byte, then the first half of a two-byte letter. */
void mp_func_L39_006AB8A8__game(gaddr keyboard) {
    uint8_t* text = G((gaddr)keyboard + 0x2C8u);
    int32_t* length = G((gaddr)keyboard + 0x390u);

    /* An empty text has nothing to delete. */
    if (*length == 0) {
        return;
    }

    text[--*length] = 0;

    /* The first half of a two-byte letter goes with its second. */
    if ((text[*length - 1] & 0x80) != 0) {
        text[--*length] = 0;
    }
}

/* Puts `text` in the keyboard, with a port stack address in front of it. */
static void set_text(const char* text) {
    GREF(uint32_t, POINTER) = STACK_POINTER;
    memset(G(TEXT), 0, 0xC8);
    memcpy(G(TEXT), text, strlen(text));
    GREF(int32_t, LENGTH) = (int32_t)strlen(text);
}

/* Deletes once and checks what is left, and that the pointer stays. */
static void check_delete(const char* before, const char* after) {
    set_text(before);
    mp_func_L39_006AB8A8((gaddr)KEYBOARD);
    CHECK(strcmp((const char*)G(TEXT), after) == 0);
    CHECK(GREF(int32_t, LENGTH) == (int32_t)strlen(after));
    CHECK(GREF(uint32_t, POINTER) == STACK_POINTER);
}

int main(void) {
    openrac_guest_base = calloc(1, 0x2000u);
    CHECK(openrac_guest_base != NULL);

    /* The game's delete alone shows the fault the hook is for. */
    set_text("k");
    mp_func_L39_006AB8A8__game((gaddr)KEYBOARD);
    CHECK(GREF(int32_t, LENGTH) == -1);

    check_delete("k", "");
    check_delete("", "");
    check_delete("ab", "a");
    check_delete("a\x82\xA0", "a");
    check_delete("\x82\xA0", "");

    free(openrac_guest_base);

    return 0;
}
