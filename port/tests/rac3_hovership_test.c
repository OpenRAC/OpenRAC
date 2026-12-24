/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The Hovership's steering step (port/game/rac3-pal/host/hovership.c) on a stack earlier calls left
 * values on. The game's own step is the test's: it reads the push's w and the turn's fourth row where
 * the C has them and where the disc's code has them, whose frame also holds the saved registers. No
 * disc data. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game_protos.h"

/* Prints the line of a failed check and ends the test with 1. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define SHIP 0x1000u
#define STACK_POINTER 0x8000u
/* The step's frame as the C's translation has it, and as the console's code has it. */
#define C_FRAME 0xD0u
#define DISC_FRAME 0x150u
/* In both: the push's w, and the turn's fourth row. */
#define PUSH_W 0x6Cu
#define TURN_ROW_4 0xA0u

int func_L18_00352350(gaddr ship);

uint8_t* openrac_guest_base;
gaddr openrac_guest_sp = STACK_POINTER;

static unsigned step_frame;
static int steps;

/* The game's step: the numbers it reads and never sets are 0. */
int func_L18_00352350__game(gaddr ship) {
    const gaddr frame = openrac_guest_sp - step_frame;

    CHECK(ship == SHIP);
    CHECK(GREF(uint32_t, frame + PUSH_W) == 0);

    /* The row's x, y, z and w. */
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(GREF(uint32_t, frame + TURN_ROW_4 + 4u * i) == 0);
    }

    return ++steps;
}

int main(void) {
    static uint8_t memory[0x10000];
    const unsigned frames[] = {C_FRAME, DISC_FRAME};

    openrac_guest_base = memory;

    /* The step from C, then from the disc's code. */
    for (int i = 0; i < 2; ++i) {
        memset(memory, 0xA5, sizeof memory);
        step_frame = frames[i];
        CHECK(func_L18_00352350(SHIP) == i + 1);

        /* The caller's frame above it and the stack below it are left as they were. */
        CHECK(GREF(uint32_t, STACK_POINTER) == 0xA5A5A5A5u);
        CHECK(GREF(uint32_t, STACK_POINTER - DISC_FRAME - 4u) == 0xA5A5A5A5u);
    }

    puts("rac3_hovership_test: ok");
    return 0;
}
