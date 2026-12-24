/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The throwing of a broken moby's pieces (port/game/rac3-pal/host/crate_debris.c) on a stack earlier
 * calls left values on. The game's own function is the test's: it reads the array of pieces where the
 * C has it and where the disc's code has it, whose frame also holds the saved registers. No disc
 * data. */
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

#define MOBY 0x1000u
#define VELOCITY 0x1100u
#define STACK_POINTER 0x8000u
/* The function's frame as the C's translation has it (its locals), and as the console's code has it. */
#define C_FRAME 0x60u
#define DISC_FRAME 0x190u
/* The array of pieces: at the start of the C's frame, after the outgoing arguments of the console's. */
#define C_PIECES 0x0u
#define DISC_PIECES 0x20u
#define PIECE_COUNT 15
/* The flying carrier's call: no pieces 0 to 4, a 25 in 100 chance of fire for each. */
#define CARRIER_MASK 0x1FE0
#define CARRIER_BURN_CHANCE 0x19

void func_L01_00451FE0(
    gaddr moby,
    int pieces,
    gaddr velocity,
    float speed_min,
    float speed_max,
    float rise_min,
    float rise_max,
    int type,
    float gravity,
    float spin,
    int life,
    int flags,
    int burn,
    int burn_chance,
    float burn_radius,
    float arc_scale,
    int arc,
    int arc_kind
);

uint8_t* openrac_guest_base;
gaddr openrac_guest_sp = STACK_POINTER;

static unsigned frame_size, pieces_at;
static int calls;

/* The game's function: every argument arrives, and the places it would read unset are 0. */
void func_L01_00451FE0__game(
    gaddr a0,
    int a1,
    gaddr a2,
    float a3,
    float a4,
    float a5,
    float a6,
    int a7,
    float a8,
    float a9,
    int a10,
    int a11,
    int a12,
    int a13,
    float a14,
    float a15,
    int a16,
    int a17
) {
    const gaddr pieces = openrac_guest_sp - frame_size + pieces_at;

    CHECK(a0 == MOBY && a1 == CARRIER_MASK && a2 == VELOCITY);
    CHECK(a3 == 3.0f && a4 == 6.0f && a5 == 4.0f && a6 == 7.0f && a7 == 0xFF);
    CHECK(a8 == -1.0f && a9 == -2.0f && a10 == 0xB4 && a11 == 0);
    CHECK(a12 == 1 && a13 == CARRIER_BURN_CHANCE && a14 == 0.8f);
    CHECK(a15 == 1.0f && a16 == 0 && a17 == 3);

    for (unsigned i = 0; i < PIECE_COUNT; ++i) {
        CHECK(GREF(uint32_t, pieces + 4u * i) == 0);
    }

    ++calls;
}

int main(void) {
    static uint8_t memory[0x10000];

    const unsigned frames[][2] = {{C_FRAME, C_PIECES}, {DISC_FRAME, DISC_PIECES}};

    openrac_guest_base = memory;

    /* The function from C, then from the disc's code. */
    for (int i = 0; i < 2; ++i) {
        memset(memory, 0xA5, sizeof memory);
        frame_size = frames[i][0];
        pieces_at = frames[i][1];
        func_L01_00451FE0(
            MOBY,
            CARRIER_MASK,
            VELOCITY,
            3.0f,
            6.0f,
            4.0f,
            7.0f,
            0xFF,
            -1.0f,
            -2.0f,
            0xB4,
            0,
            1,
            CARRIER_BURN_CHANCE,
            0.8f,
            1.0f,
            0,
            3
        );
        CHECK(calls == i + 1);

        /* The caller's frame above it and the stack below it are left as they were. */
        CHECK(GREF(uint32_t, STACK_POINTER) == 0xA5A5A5A5u);
        CHECK(GREF(uint32_t, STACK_POINTER - DISC_FRAME - 4u) == 0xA5A5A5A5u);
    }

    puts("rac3_crate_debris_test: ok");

    return 0;
}
