/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The ids of Ratchet & Clank's particles (rac1/host/particle_ids.c): one id for a particle's life,
 * a new one when its slot is used again, and one id for what a moby makes again each tick. The
 * records are made up here; their fields are those particle_ids.c names.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "particle_ids.h"

/* A type that lives until it dies (0x15, a spark), one made again each tick (59, a halo), and the
 * offset of the halo's ticks left. */
#define SPARK 0x15
#define HALO 59
#define HALO_TIMER 0x0A

/* How many checks failed. */
static int failures = 0;

/* Prints the line and the condition when the condition is false, counts it, and goes on. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #c);                         \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

/* The pool's records, which each check fills as the game's update leaves them. */
static uint8_t records[RAC1_PARTICLES * RAC1_PARTICLE_BYTES];

/* Makes a particle of `type` in `slot` for the moby at `maker`, with `ticks_left` when drawn. */
static void make(uint32_t slot, uint8_t type, int16_t ticks_left, uint32_t maker) {
    uint8_t* record = records + slot * RAC1_PARTICLE_BYTES;

    rac1_particle_made(slot, maker);
    memset(record, 0, RAC1_PARTICLE_BYTES);
    record[0] = type;
    memcpy(record + HALO_TIMER, &ticks_left, sizeof ticks_left);
}

/* Draws a tick's particles: what was made since the last call is matched to the last tick's. */
static void draw(void) {
    rac1_match_remade_particles(records);
}

/* A particle keeps its id while it lives, and has another than the one beside it. */
static void test_a_particle_keeps_its_id(void) {
    make(5, SPARK, 30, 0x1000);
    make(6, SPARK, 30, 0x1000);
    draw();

    const uint32_t id = rac1_particle_id(5);

    CHECK(id != 0);
    CHECK(id != rac1_particle_id(6));
    draw();
    CHECK(rac1_particle_id(5) == id);
}

/* A slot freed and used again in one tick, for the same type, holds another particle. */
static void test_a_reused_slot_gets_a_new_id(void) {
    make(5, SPARK, 1, 0x1000);
    draw();

    const uint32_t first = rac1_particle_id(5);

    make(5, SPARK, 1, 0x1000);
    draw();
    CHECK(rac1_particle_id(5) != first);
}

/* The halos a moby makes again each tick keep their ids, whatever slots they land in. */
static void test_remade_halos_keep_their_ids(void) {
    make(10, HALO, 1, 0x1000);
    make(11, HALO, 1, 0x1000);
    make(12, HALO, 1, 0x1100);
    draw();

    const uint32_t first = rac1_particle_id(10);
    const uint32_t second = rac1_particle_id(11);
    const uint32_t other = rac1_particle_id(12);

    CHECK(first != second && first != other && second != other);

    /* The other moby updated first, and slots out of order: the order of making counts. */
    make(20, HALO, 1, 0x1100);
    make(23, HALO, 1, 0x1000);
    make(22, HALO, 1, 0x1000);
    draw();
    CHECK(rac1_particle_id(20) == other);
    CHECK(rac1_particle_id(23) == first);
    CHECK(rac1_particle_id(22) == second);
}

/* A halo that lives longer keeps its own id, its last tick included, and takes no order. */
static void test_a_lasting_halo_keeps_its_own_id(void) {
    make(40, HALO, 1, 0x1000);
    draw();

    const uint32_t remade = rac1_particle_id(40);

    make(41, HALO, 2, 0x1000);
    make(42, HALO, 1, 0x1000);
    draw();

    const uint32_t lasting = rac1_particle_id(41);

    CHECK(lasting != remade);
    CHECK(rac1_particle_id(42) == remade);

    /* The next tick is its last. */
    records[41 * RAC1_PARTICLE_BYTES + HALO_TIMER] = 1;
    draw();
    CHECK(rac1_particle_id(41) == lasting);
}

/* A halo made while no moby is updated has nothing to be matched by, so it gets a number. */
static void test_a_halo_with_no_maker_gets_a_new_id(void) {
    make(50, HALO, 1, 0);
    draw();

    const uint32_t id = rac1_particle_id(50);

    make(50, HALO, 1, 0);
    draw();
    CHECK(id != 0 && rac1_particle_id(50) != id);
}

/* A record used twice between two draws holds the second particle, and the first takes no order. */
static void test_a_record_made_twice_holds_the_last(void) {
    make(60, HALO, 1, 0x1000);
    draw();

    const uint32_t remade = rac1_particle_id(60);

    make(60, HALO, 1, 0x1000);
    make(60, HALO, 1, 0x1000);
    draw();
    CHECK(rac1_particle_id(60) == remade);
}

/* No two halos of one moby have one id, past what an id's 8 bits of order tell apart too. */
static void test_many_halos_have_ids_of_their_own(void) {
    /* 256 orders fit in 8 bits; one more does not. */
    for (uint32_t n = 0; n <= 256; ++n) {
        make(100 + n, HALO, 1, 0x1000);
    }

    draw();

    /* The one past them against each. */
    for (uint32_t n = 0; n < 256; ++n) {
        CHECK(rac1_particle_id(100 + n) != rac1_particle_id(100 + 256));
    }
}

/* A particle a loaded state brought gets an id when first drawn, and keeps it. */
static void test_an_unseen_particle_gets_an_id(void) {
    const uint32_t id = rac1_particle_id(2000);

    CHECK(id != 0);
    draw();
    CHECK(rac1_particle_id(2000) == id);
}

/* A slot past the pool, from a record that is not the pool's, is left out. */
static void test_a_slot_past_the_pool_is_left_out(void) {
    rac1_particle_made(RAC1_PARTICLES, 0x1000);
    rac1_particle_made(UINT32_MAX, 0x1000);
    draw();
}

/* Runs the checks; 1 when one fails. */
int main(void) {
    test_a_particle_keeps_its_id();
    test_a_reused_slot_gets_a_new_id();
    test_remade_halos_keep_their_ids();
    test_a_lasting_halo_keeps_its_own_id();
    test_a_halo_with_no_maker_gets_a_new_id();
    test_a_record_made_twice_holds_the_last();
    test_many_halos_have_ids_of_their_own();
    test_an_unseen_particle_gets_an_id();
    test_a_slot_past_the_pool_is_left_out();

    return failures != 0;
}
