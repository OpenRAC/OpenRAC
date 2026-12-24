/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The boot program's strcat (hand-written assembly), in C. Retail looks for the end of dst a
 * quadword or doubleword at a time, by dst's alignment, then a byte at a time; only the reads
 * differ. */
#include "common.h"

extern char *func_0011B754(char *dst, const char *src); /* strcpy */

char *func_0011B4E4(char *dst, const char *src) {
    char *end = dst;

    while (*end != 0) {
        end++;
    }

    func_0011B754(end, src);
    return dst;
}
