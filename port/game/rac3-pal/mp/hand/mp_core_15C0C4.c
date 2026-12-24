/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The multiplayer program's 1024-bit integers (hand-written assembly), in C: the arithmetic of its RSA
 * keys. A number is 32 words, the lowest first. */
#include "common.h"

#define WORDS 32

/* How many bits a number has; 0 has none. */
static s32 bit_length(const u32* words) {
    s32 top = WORDS - 1;
    s32 bits = 32;

    while (top >= 0 && words[top] == 0) {
        top--;
    }
    if (top < 0) {
        return 0;
    }
    while (words[top] >> (bits - 1) == 0) {
        bits--;
    }
    return top * 32 + bits;
}

/* Whether a >= b, of the lowest count words of both. */
static s32 not_less(const u32* a, const u32* b, s32 count) {
    s32 i;

    for (i = count - 1; i >= 0; i--) {
        if (a[i] != b[i]) {
            return a[i] > b[i];
        }
    }
    return 1;
}

/* a += b over count words; what leaves the last one is lost. */
static void add(u32* a, const u32* b, s32 count) {
    u64 carry = 0;
    s32 i;

    for (i = 0; i < count; i++) {
        carry += (u64)a[i] + b[i];
        a[i] = (u32)carry;
        carry >>= 32;
    }
}

/* a -= b over count words. */
static void subtract(u32* a, const u32* b, s32 count) {
    s64 borrow = 0;
    s32 i;

    for (i = 0; i < count; i++) {
        borrow += (s64)a[i] - b[i];
        a[i] = (u32)borrow;
        borrow >>= 32;
    }
}

/* The words func_0015C4CC and func_0015C5EC work on, for numbers of so many bits: one more than they
 * may need, for the carry. */
static s32 words_of(u32 bits) {
    s32 count = (bits >> 5) + 1;

    return count < WORDS ? count : WORDS;
}

/* Shifts a number right in place. */
static void shift_right(u32* words, u32 bits) {
    s32 skip = bits >> 5;
    s32 i;

    for (i = 0; i < WORDS; i++) {
        u64 low = i + skip < WORDS ? words[i + skip] : 0;
        u64 high = i + skip + 1 < WORDS ? words[i + skip + 1] : 0;

        words[i] = (u32)((high << 32 | low) >> (bits & 31));
    }
}

/* Shifts a number left in place. It has to fit: of one that does not, the words above the highest
 * written keep what they had. */
static void shift_left(u32* words, u32 bits) {
    s32 skip = bits >> 5;
    s32 top = WORDS - 1 - skip;
    s32 i;

    while (top >= 0 && words[top] == 0) {
        top--;
    }
    if (top + skip < WORDS - 1) {
        top++; /* for the bits that leave the highest word */
    }
    for (i = top; i >= 0; i--) {
        u64 pair = (u64)words[i] << 32 | (i > 0 ? words[i - 1] : 0);

        words[i + skip] = (u32)(pair << (bits & 31) >> 32);
    }
    for (i = 0; i < skip; i++) {
        words[i] = 0;
    }
}

/* words %= modulus: takes off the modulus times each power of two that fits, the highest first.
 * Retail shifts by all the bits a subtraction took off at once. When those are more than 32 it can
 * lose the top of the shifted modulus, and then gives a wrong rest or never ends; this rest is right. */
static void reduce(u32* words, const u32* modulus) {
    u32 shifted[WORDS];
    s32 bits = bit_length(words);
    s32 over = bits - bit_length(modulus);
    s32 count = (bits + 31) >> 5;
    s32 i;

    if (over < 0) {
        return;
    }
    for (i = 0; i < WORDS; i++) {
        shifted[i] = modulus[i];
    }
    shift_left(shifted, over);

    for (; over >= 0; over--) {
        if (not_less(words, shifted, count)) {
            subtract(words, shifted, count);
        }
        shift_right(shifted, 1);
    }
}

/* out = a * b, of which 32 words are kept; out is neither. Retail adds the halves of the words'
 * products up in three arrays, one after the other on its stack: with more than 32 words in a and b
 * together they write over each other. The keys' numbers have 16 at most. */
static void multiply(u32* out, const u32* a, const u32* b) {
    s32 i, j;

    for (i = 0; i < WORDS; i++) {
        out[i] = 0;
    }
    for (i = 0; i < WORDS; i++) {
        u64 carry = 0;

        for (j = 0; a[i] != 0 && i + j < WORDS; j++) {
            carry += (u64)a[i] * b[j] + out[i + j];
            out[i + j] = (u32)carry;
            carry >>= 32;
        }
    }
}

/* How many bits a number has. */
u32 func_0015C0C4(const u32* words) {
    return bit_length(words);
}

/* Whether a >= b. */
s32 func_0015C144(const u32* a, const u32* b) {
    return not_less(a, b, WORDS);
}

/* words >>= bits, which are less than 1024. */
void func_0015C1C4(u32* words, u32 bits) {
    shift_right(words, bits);
}

/* words <<= bits, which are less than 1024. */
void func_0015C2FC(u32* words, u32 bits) {
    shift_left(words, bits);
}

/* a += b. */
void func_0015C448(u32* a, const u32* b) {
    add(a, b, WORDS);
}

/* a += b, of numbers of at most so many bits. */
void func_0015C4CC(u32* a, const u32* b, u32 bits) {
    add(a, b, words_of(bits));
}

/* a -= b. */
void func_0015C568(u32* a, const u32* b) {
    subtract(a, b, WORDS);
}

/* a -= b, of numbers of at most so many bits. */
void func_0015C5EC(u32* a, const u32* b, u32 bits) {
    subtract(a, b, words_of(bits));
}

/* words %= modulus. */
void func_0015C688(u32* words, const u32* modulus) {
    reduce(words, modulus);
}

/* out = a * b. */
void func_0015CAB4(u32* out, const u32* a, const u32* b) {
    u32 product[WORDS];
    s32 i;

    multiply(product, a, b);
    for (i = 0; i < WORDS; i++) {
        out[i] = product[i];
    }
}

/* out = a * b % modulus. */
void func_0015CC7C(u32* out, const u32* a, const u32* b, const u32* modulus) {
    u32 product[WORDS];
    s32 i;

    multiply(product, a, b);
    reduce(product, modulus);
    for (i = 0; i < WORDS; i++) {
        out[i] = product[i];
    }
}
