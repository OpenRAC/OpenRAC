/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Portable BLAKE2b reference implementation for the two integrity transcripts.
 * RFC 7693 sections 2 and 3, fixed to a 32-byte key and a 16-byte digest. */
#ifndef OPENRAC_RAC3_MP_BLAKE2B_H
#define OPENRAC_RAC3_MP_BLAKE2B_H

#include <stdint.h>
#include <string.h>

static const uint64_t blake_iv[8] =
    {0x6a09e667f3bcc908ULL,
     0xbb67ae8584caa73bULL,
     0x3c6ef372fe94f82bULL,
     0xa54ff53a5f1d36f1ULL,
     0x510e527fade682d1ULL,
     0x9b05688c2b3e6c1fULL,
     0x1f83d9abfb41bd6bULL,
     0x5be0cd19137e2179ULL};

/* The four rotation distances in G are all strictly between 0 and 64. */
static uint64_t blake_rotate(uint64_t x, unsigned bits) {
    return (x >> bits) | (x << (64 - bits));
}

/* RFC 7693 section 3.1, one column or diagonal of the working state. */
static void blake_mix(uint64_t* a, uint64_t* b, uint64_t* c, uint64_t* d, uint64_t x, uint64_t y) {
    *a += *b + x;
    *d = blake_rotate(*d ^ *a, 32);
    *c += *d;
    *b = blake_rotate(*b ^ *c, 24);
    *a += *b + y;
    *d = blake_rotate(*d ^ *a, 16);
    *c += *d;
    *b = blake_rotate(*b ^ *c, 63);
}

/* RFC 7693 section 3.2. These bounded transcripts fit the low counter word. */
static void blake_compress(uint64_t h[8], const uint8_t block[128], size_t count, int last) {
    static const uint8_t sigma[10][16] =
        {{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
         {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
         {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4},
         {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
         {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13},
         {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
         {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11},
         {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
         {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5},
         {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0}};
    uint64_t v[16], m[16] = {0};
    memcpy(v, h, sizeof blake_iv);
    memcpy(v + 8, blake_iv, sizeof blake_iv);
    v[12] ^= count;
    if (last) {
        v[14] = ~v[14];
    }
    for (unsigned i = 0; i < 128; i++) {
        m[i / 8] |= (uint64_t)block[i] << (8 * (i % 8));
    }
    for (unsigned r = 0; r < 12; r++) {
        const uint8_t* s = sigma[r % 10];
        for (unsigned i = 0; i < 4; ++i) {
            blake_mix(v + i, v + i + 4, v + i + 8, v + i + 12, m[s[i * 2]], m[s[i * 2 + 1]]);
        }
        for (unsigned i = 0; i < 4; ++i) {
            blake_mix(
                v + i,
                v + 4 + (i + 1) % 4,
                v + 8 + (i + 2) % 4,
                v + 12 + (i + 3) % 4,
                m[s[8 + i * 2]],
                m[s[9 + i * 2]]
            );
        }
    }
    for (unsigned i = 0; i < 8; i++) {
        h[i] ^= v[i] ^ v[i + 8];
    }
}

/* Key block followed by the message. Digest size is part of the parameter block. */
static void mp_blake2b(uint8_t out[16], const uint8_t key[32], const uint8_t* data, size_t size) {
    uint64_t h[8];
    uint8_t block[128] = {0};
    memcpy(h, blake_iv, sizeof h);
    h[0] ^= 0x01012010u;
    memcpy(block, key, 32);
    blake_compress(h, block, 128, size == 0);
    size_t count = 128;
    while (size > 128) {
        count += 128;
        blake_compress(h, data, count, 0);
        data += 128;
        size -= 128;
    }
    if (size) {
        memset(block, 0, sizeof block);
        memcpy(block, data, size);
        blake_compress(h, block, count + size, 1);
    }
    for (unsigned i = 0; i < 16; i++) {
        out[i] = (uint8_t)(h[i / 8] >> (8 * (i % 8)));
    }
}
#endif
