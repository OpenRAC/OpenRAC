/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The multiplayer program's strchr and strncat (hand-written assembly), in C. Retail reads eight or
 * sixteen bytes at a time where the addresses allow it; only the reads differ. */
#include "common.h"

/* The first character c of s, its end when c is 0; null when s has none. */
char* func_00120420(const char* s, s32 c) {
    while (*s != (char)c) {
        if (*s == 0) {
            return 0;
        }
        s++;
    }
    return (char*)s;
}

/* Puts at most n characters of src after dst, and an end. */
char* func_001209C0(char* dst, const char* src, u32 n) {
    char* end = dst;

    while (*end != 0) {
        end++;
    }
    for (; n != 0 && *src != 0; n--) {
        *end++ = *src++;
    }
    *end = 0;
    return dst;
}
