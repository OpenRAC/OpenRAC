// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The 1024-bit integers of mp_core_15C0C4.c: numbers of any length, and how many bits. The two of a
 * product have 16 words at most, as the keys' have. */
static void number_(uint32_t at, uint32_t bits) {
    for (uint32_t i = 0; i < 32; ++i) {
        const uint32_t left = bits > 32 * i ? bits - 32 * i : 0;
        const uint32_t word = rnd(5) ? static_cast<uint32_t>(next64() >> 16) : rnd(2) ? 0 : ~0u;
        W32(at + 4 * i,
            left >= 32 ? word
            : left     ? (word & ((1u << left) - 1)) | 1u << (left - 1)
                       : 0);
    }
}

static uint32_t length_(uint32_t most) {
    return rnd(8) ? rnd(most + 1) : rnd(2) ? most : 0;
}

static void seed_(uint32_t* a) {
    const bool product = ENTRY == 0x0015CAB4 || ENTRY == 0x0015CC7C,
               two = ENTRY == 0x0015C1C4 || ENTRY == 0x0015C2FC;
    uint32_t bits[2] = {length_(product ? 512 : 1024), length_(product ? 512 : 1024)};

    for (int i = 0; i < 4; ++i) {
        a[i] = 0x01810000u + 0x100 * static_cast<uint32_t>(i);
    }
    if (ENTRY == 0x0015C688 && bits[1] == 0) {
        bits[1] = 1;  // retail never comes back from a modulus of 0
    }
    number_(a[product ? 1 : 0], bits[0]);
    number_(a[product ? 2 : 1], bits[1]);
    if (ENTRY == 0x0015C144 && rnd(2)) {  // two that are the same down to some word
        for (uint32_t i = rnd(33); i < 32; ++i) {
            W32(a[1] + 4 * i, R32(a[0] + 4 * i));
        }
    }
    number_(a[3], 1 + rnd(512));
    if (ENTRY == 0x0015C688
        && rnd(4) == 0) {  // a power of two, whose subtraction takes 32 bits off
        const uint32_t modulus = rnd(512), top = modulus + 32 * (1 + rnd(16));
        number_(a[1], 0);
        W32(a[1] + modulus / 32 * 4, 1u << modulus % 32);
        number_(a[0], top - 31);
        W32(a[0] + top / 32 * 4, R32(a[0] + top / 32 * 4) | 1u << top % 32);
    }
    if (two) {
        a[1] = rnd(1024);
    } else if (ENTRY == 0x0015C4CC || ENTRY == 0x0015C5EC) {
        a[2] = rnd(1025);
    }
}

#define SEED(a) seed_(a)
