/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The digests of SCE-RT, the network library of Up Your Arsenal's multiplayer: the block functions
 * of SHA-1 (FIPS 180-4) and MD5 (RFC 1321), and the byte orders around them. The library keeps
 * them between its data, past the program's text, so the decompilation's catalogue has none of
 * them. Written from the public algorithms: run on random blocks, the disc's code leaves the same
 * state and the same message words on both releases.
 *
 * Their callers are the library's C (rt/bignum.c, rt/hash.c). A row of mp/libraries.tsv names
 * each function by its address. */
#include <math.h>
#include <stdint.h>

#include "mp/game_protos.h"
#include "openrac/guest.h"

/* rt/bignum.c's context: a block of 16 words, then the state. */
#define BLOCK_WORDS 16u
#define SHA1_STATE (BLOCK_WORDS * 4u)
#define SHA1_WORDS 5u
#define SHA1_ROUNDS 80u
/* rt/hash.c's context: the state, two words of count, then the block. */
#define MD5_BLOCK 0x18u
#define MD5_WORDS 4u
#define MD5_STEPS 64u

static uint32_t rotate(uint32_t value, unsigned int bits) {
    return value << bits | value >> (32u - bits);
}

static uint32_t swapped(uint32_t value) {
    return value << 24 | (value & 0xFF00u) << 8 | (value >> 8 & 0xFF00u) | value >> 24;
}

static void read_state(uint32_t* v, gaddr state, uint32_t words) {
    for (uint32_t i = 0; i < words; i++) {
        v[i] = GREF(uint32_t, state + i * 4u);
    }
}

static void add_state(const uint32_t* v, gaddr state, uint32_t words) {
    for (uint32_t i = 0; i < words; i++) {
        GREF(uint32_t, state + i * 4u) += v[i];
    }
}

static uint32_t block_word(gaddr block, uint32_t index) {
    return GREF(uint32_t, block + index % BLOCK_WORDS * 4u);
}

/* The word of ROUND, from 16 on worked out in the block's own place. */
static uint32_t sha1_word(gaddr block, uint32_t round) {
    if (round >= BLOCK_WORDS) {
        const uint32_t word = block_word(block, round - 3u) ^ block_word(block, round - 8u)
                              ^ block_word(block, round - 14u) ^ block_word(block, round);

        GREF(uint32_t, block + round % BLOCK_WORDS * 4u) = rotate(word, 1u);
    }

    return block_word(block, round);
}

static uint32_t sha1_mix(const uint32_t* v, uint32_t round) {
    if (round < 20u) {
        return ((v[1] & v[2]) | (~v[1] & v[3])) + 0x5A827999u;
    }

    if (round >= 40u && round < 60u) {
        return ((v[1] & v[2]) | (v[1] & v[3]) | (v[2] & v[3])) + 0x8F1BBCDCu;
    }

    return (v[1] ^ v[2] ^ v[3]) + (round < 40u ? 0x6ED9EBA1u : 0xCA62C1D6u);
}

/* SHA-1's block function. */
void mp_func_001B8C20(unsigned int context) {
    uint32_t v[SHA1_WORDS];

    read_state(v, context + SHA1_STATE, SHA1_WORDS);

    for (uint32_t round = 0; round < SHA1_ROUNDS; round++) {
        const uint32_t next =
            rotate(v[0], 5u) + sha1_mix(v, round) + v[4] + sha1_word(context, round);

        v[4] = v[3];
        v[3] = v[2];
        v[2] = rotate(v[1], 30u);
        v[1] = v[0];
        v[0] = next;
    }

    add_state(v, context + SHA1_STATE, SHA1_WORDS);
}

/* A block's words from the message's byte order to SHA-1's: pairs of words, one pair at least. The
 * library's mode is not read. */
void mp_func_001BAB70(unsigned int block, int size, int mode) {
    (void)mode;

    do {
        GREF(uint32_t, block) = swapped(GREF(uint32_t, block));
        GREF(uint32_t, block + 4u) = swapped(GREF(uint32_t, block + 4u));
        block += 8u;
        size -= 8;
    } while (size > 0);
}

/* The digest's bytes in SHA-1's order, whole words, one at least. OUT may be any address. */
void mp_func_001BABA0(unsigned int out, unsigned int digest, int size) {
    do {
        const uint32_t word = GREF(uint32_t, digest);

        for (uint32_t i = 0; i < 4u; i++) {
            GREF(uint8_t, out + i) = (uint8_t)(word >> (24u - 8u * i));
        }

        out += 4u;
        digest += 4u;
        size -= 4;
    } while (size > 0);
}

/* What STEP adds: the whole part of 2^32 times the sine of its number from 1, without its sign. No
 * product is within 0.015 of a whole number, so the last bits of the host's sine do not matter. */
static uint32_t md5_add(uint32_t step) {
    return (uint32_t)(4294967296.0 * fabs(sin((double)step + 1.0)));
}

static const uint8_t MD5_TURN[4][4] =
    {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};

/* The mix of STEP's round, and in WORD the word of the block it takes. */
static uint32_t md5_mix(const uint32_t* v, uint32_t step, uint32_t* word) {
    switch (step / BLOCK_WORDS) {
        case 0:
            *word = step;
            return (v[1] & v[2]) | (~v[1] & v[3]);
        case 1:
            *word = 5u * step + 1u;
            return (v[1] & v[3]) | (v[2] & ~v[3]);
        case 2:
            *word = 3u * step + 5u;
            return v[1] ^ v[2] ^ v[3];
        default:
            *word = 7u * step;
            return v[2] ^ (v[1] | ~v[3]);
    }
}

/* MD5's block function. */
void mp_func_001BAC40(unsigned int context) {
    uint32_t v[MD5_WORDS];

    read_state(v, context, MD5_WORDS);

    for (uint32_t step = 0; step < MD5_STEPS; step++) {
        uint32_t word;
        const uint32_t mix = md5_mix(v, step, &word);
        const uint32_t sum = v[0] + mix + md5_add(step) + block_word(context + MD5_BLOCK, word);

        v[0] = v[3];
        v[3] = v[2];
        v[2] = v[1];
        v[1] += rotate(sum, MD5_TURN[step / BLOCK_WORDS][step % 4u]);
    }

    add_state(v, context, MD5_WORDS);
}

/* MD5's words to any address, in the byte order they are in: eight bytes at a time, eight at least.
 * Its C returns OUT; the disc's code sets no result and no caller reads one. */
unsigned int mp_func_001BB9F0(unsigned int out, unsigned int from, int size) {
    int done = 0;

    do {
        GREF(uint8_t, out + (uint32_t)done) = GREF(uint8_t, from + (uint32_t)done);
        done++;
    } while (done < size || done % 8 != 0);

    return out;
}
