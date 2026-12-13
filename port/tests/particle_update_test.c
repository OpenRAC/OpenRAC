/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/*
 * Tests the PAL particle update loop func_00218A80 (rac1-pal hand C): which particles it calls
 * back, and that it reloads the cursor and end the callbacks may change (seen in game code).
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game/rac1-pal/hand/game_particle_update.c"
/* Prints the line of a failed check and ends the test with 1. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
/* A particle's record is the EE's: 64 bytes, its active flag at byte 1. */
_Static_assert(sizeof(NativeParticleUpdate) == 64, "EE particle stride");
_Static_assert(offsetof(NativeParticleUpdate, active) == 1, "EE active flag");
/* The game's globals the loop reads: the pool, its last index, the cursor, the end and the
 * callback of each particle type. */
NativeParticleUpdate* pu_pool;
NativeParticleUpdate* pu_cursor;
NativeParticleUpdate* pu_end;
int pu_high;
void (*pu_callbacks[81])(NativeParticleUpdate*);
/* The particles under test. */
static NativeParticleUpdate particles[9];
/* The calls made: how many, each particle's index and callback kind, and what `change` does. */
static int count, seen[16], kinds[16], mode;

/* Notes a call for `p` of callback `kind`, after checking the cursor is the next particle. */
static void record(NativeParticleUpdate* p, int kind) {
    CHECK(count < 16 && p >= particles && p < particles + 9);
    CHECK(pu_cursor == p + 1);
    seen[count] = (int)(p - particles);
    kinds[count++] = kind;
    ++p->payload[0];
}

/* The callback of most types. */
static void ordinary(NativeParticleUpdate* p) {
    record(p, 0);
}

/* The callback of type 1, so its calls tell apart. */
static void other(NativeParticleUpdate* p) {
    record(p, 1);
}

/* The callback of type 80, which changes the loop's globals as `mode` says. */
static void change(NativeParticleUpdate* p) {
    record(p, 2);

    /* Mode 1 moves the cursor and end, so the loop goes on from particle 3 to 4. */
    if (mode == 1) {
        pu_cursor = particles + 3;
        pu_end = particles + 4;
    }

    /* Mode 2 moves the pool and high, which the loop has already read. */
    if (mode == 2) {
        pu_high = 7;
        pu_pool = particles + 6;
    }

    /* Mode 3 brings in particle 3 and moves the end past it. */
    if (mode == 3) {
        pu_end = particles + 4;
        particles[3].active = 0;
    }

    /* Mode 4 drops particle 1 and brings in particle 2. */
    if (mode == 4) {
        particles[1].active = -1;
        particles[2].active = 127;
    }

    /* Mode 5 ends the loop. */
    if (mode == 5) {
        pu_cursor = pu_end = particles + 8;
    }
}

/* Clears the particles and points the loop at the first four, every type at `ordinary`. */
static void reset(void) {
    memset(particles, 0, sizeof(particles));

    /* Each of the 81 types. */
    for (int i = 0; i < 81; ++i) {
        pu_callbacks[i] = ordinary;
    }

    pu_callbacks[1] = other;
    pu_callbacks[80] = change;
    pu_pool = particles;
    pu_high = 3;
    pu_cursor = particles + 8;
    pu_end = particles + 7;
    count = mode = 0;
}

/* Runs the loop over each case and checks the calls and the globals it leaves. */
int main(void) {
    /* A high of -1 is an empty pool. */
    reset();
    pu_high = -1;
    func_00218A80();
    CHECK(!count && pu_end == particles && pu_cursor == particles + 8);
    /* A high of 0 is one particle. */
    reset();
    pu_high = 0;
    func_00218A80();
    CHECK(count == 1 && seen[0] == 0 && pu_end == particles + 1);
    /* A negative active flag skips a particle; the type picks the callback. */
    reset();
    particles[0].active = -128;
    particles[0].type = -1;
    particles[2].active = -1;
    particles[1].type = 1;
    particles[1].active = 127;
    func_00218A80();
    CHECK(count == 2 && seen[0] == 1 && kinds[0] == 1 && seen[1] == 3);
    CHECK(
        particles[0].payload[0] == 0 && particles[1].payload[0] == 1 && particles[2].payload[0] == 0
    );
    /* The cursor is left after the last particle called. */
    reset();
    particles[3].active = -1;
    func_00218A80();
    CHECK(count == 3 && pu_cursor == particles + 3);
    /* All particles skipped: no call, the cursor left as it was. */
    reset();
    memset(particles, 255, sizeof(particles));
    func_00218A80();
    CHECK(!count && pu_cursor == particles + 8 && pu_end == particles + 4);
    /* Callback changes saved cursor and end; a local for-loop would be wrong. */
    reset();
    pu_high = 6;
    mode = 1;
    particles[0].type = 80;
    func_00218A80();
    CHECK(count == 2 && seen[0] == 0 && seen[1] == 3 && pu_cursor == particles + 4);
    /* Pool and high are snapshots, unlike the saved pointers. */
    reset();
    pu_high = 1;
    mode = 2;
    particles[0].type = 80;
    func_00218A80();
    CHECK(
        count == 2 && seen[1] == 1 && pu_end == particles + 2 && pu_pool == particles + 6
        && pu_high == 7
    );
    /* A callback may bring in a particle past the end. */
    reset();
    pu_high = 0;
    mode = 3;
    particles[0].type = 80;
    particles[3].active = -1;
    func_00218A80();
    CHECK(count == 4 && seen[3] == 3 && particles[3].payload[0] == 1);
    /* A callback may drop or bring in a later particle. */
    reset();
    mode = 4;
    particles[0].type = 80;
    particles[2].active = -1;
    func_00218A80();
    CHECK(count == 3 && seen[1] == 2 && seen[2] == 3);
    /* A callback may end the loop. */
    reset();
    mode = 5;
    particles[0].type = 80;
    func_00218A80();
    CHECK(count == 1 && pu_cursor == particles + 8);
    puts("particle update: OK");

    return 0;
}
