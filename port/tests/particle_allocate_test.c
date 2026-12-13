/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The particle allocator (rac1-pal/hand/game_particle_allocate.c, PAL 00218928 and 00218930): all
 * 2048 records handed out in order, then none; holes below the high-water mark reused; and the
 * byte-wise scan that finds an earlier hole. Only the first 32 bytes of a record are cleared, as
 * the hand file says (seen in game code). The expected positions are worked out by hand.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game/rac1-pal/hand/game_particle_allocate.c"
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* The pool of 2048 records of 64 bytes. */
static unsigned char storage[2048 * 64];
/* The allocator's state, at the names the hand file gives their addresses: the pool, the bitmap
 * of 256 bytes with 256 more after it that must stay untouched, the next record, the highest used
 * and the count. */
unsigned char* particle_pool = storage;
unsigned char particle_bits[512];
int particle_next, particle_high, particle_count;

/* Fills the pool with 0xA5, frees every record, and fills the bytes after the bitmap with 0xCC. */
static void reset(void) {
    memset(storage, 0xA5, sizeof(storage));
    memset(particle_bits, 0, 256);
    memset(particle_bits + 256, 0xCC, 256);
    particle_next = particle_high = particle_count = 0;
}

/* Checks a new record: its type byte, the rest of the first 32 bytes cleared, the last 32 kept. */
static void check_record(unsigned char* p, int type) {
    int j;

    CHECK(p[0] == (unsigned char)type);

    /* The cleared half. */
    for (j = 1; j < 32; ++j) {
        CHECK(p[j] == 0);
    }

    /* The half left as it was. */
    for (j = 32; j < 64; ++j) {
        CHECK(p[j] == 0xA5);
    }
}

/* Runs the whole pool, the reuse of holes, and the scan order. */
int main(void) {
    int i;
    unsigned char* p;

    reset();

    /* Every record in order; the type is the low byte of i + 256. */
    for (i = 0; i < 2048; ++i) {
        p = func_00218928(i + 256);
        CHECK(p == storage + i * 64);
        check_record(p, i + 256);
        CHECK(particle_next == i + 1 && particle_high == i && particle_count == i + 1);
    }

    CHECK(func_00218928(1) == NULL && func_00218930(2, 1) == NULL);
    CHECK(particle_count == 2048 && particle_next == 2048 && particle_high == 2047);

    /* The bitmap is full and the bytes after it untouched. */
    for (i = 0; i < 256; ++i) {
        CHECK(particle_bits[i] == 255 && particle_bits[i + 256] == 0xCC);
    }

    /* Sparse reuse below the high-water mark skips occupied bytes, then
     * allocates each hole without lowering that mark or touching protection. */
    reset();
    memset(particle_bits, 255, 256);
    particle_bits[0] &= (unsigned char)~(1u << 3);
    particle_bits[4] &= (unsigned char)~(1u << 2);
    particle_bits[255] &= (unsigned char)~(1u << 7);
    particle_next = 3;
    particle_high = 2047;
    particle_count = 2045;
    p = func_00218930(7, 123);
    CHECK(p == storage + 3 * 64 && particle_next == 34 && particle_high == 2047);
    check_record(p, 7);
    CHECK(func_00218930(8, -1) == storage + 34 * 64 && particle_next == 2047);
    CHECK(func_00218928(9) == storage + 2047 * 64 && particle_next == 2048);
    CHECK(func_00218928(10) == NULL && particle_count == 2048);

    /* The bytes after the bitmap are untouched. */
    for (i = 256; i < 512; ++i) {
        CHECK(particle_bits[i] == 0xCC);
    }

    /* The byte-aligned scan may find an earlier hole. Preserve that ordering. */
    reset();
    particle_next = 5;
    particle_high = 10;
    particle_bits[0] = 0x1B; /* 0,1,3,4 occupied; bit 2 is free */
    CHECK(func_00218928(4) == storage + 5 * 64 && particle_next == 2);
    CHECK(particle_bits[0] == 0x3B && particle_high == 10 && particle_count == 1);
    puts("particle allocation tests passed");

    return 0;
}
