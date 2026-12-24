/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's lookup of a text or sound by number (func_003A1370), in C: the decompilation's
 * C reaches its tables of 1000s and 4000s through arrays that start before the program (D_1DBC0
 * plus 4000 rows), which are not addresses to hostgen. The same lookups from the tables' numbers
 * here. */
#include "common.h"

#define TABLES 0x00160C40        /* the loaded language's tables */
#define LANGUAGE (*(u8 *)0x00143A07)
#define ROW 0x14C                /* a row of the per-language tables: a pair of words a language */

/* Entries by language, the first two sharing one. */
static s32 language_step(void) {
    s32 language = LANGUAGE;

    return language != 0 ? language - 1 : 0;
}

/* Writes the address of entry id at *out1 and of its second part at *out2; 0 for none. The
 * thousands of id pick the table, whose words are offsets from the table's base. */
void func_003A1370(s32 id, s32 *out1, s32 *out2) {
    u32 tables = TABLES;
    s32 offset;
    s32 base;

    *out1 = 0;
    *out2 = 0;

    if (id >= 7000) {
        offset = *(s32 *)(tables - 0x4718 + id * 4 + language_step() * 0x640);
        base = tables + 0x224C;
    } else if (id >= 6000) {
        offset = *(s32 *)(tables + 0x7A08 + (id - 6000 + language_step()) * 8);
        base = tables + 0x7A04;
    } else if (id >= 5000) {
        offset = *(s32 *)(tables + 0x1E78 + (id - 5000) * 8);
        base = tables + 0x1284;
    } else if (id >= 4000 || id < 1000) {
        u32 rows = id >= 4000 ? 0x0001DBC0 : 0x00169E60;
        u32 row = rows + id * ROW;

        base = tables + (id >= 4000 ? 0x1284 : 0x921C);
        offset = *(s32 *)(row + LANGUAGE * 8);

        if (offset != 0) {
            *out1 = *(s32 *)base + offset;
            offset = *(s32 *)(row + 4 + LANGUAGE * 8);

            if (offset != 0) {
                *out2 = *(s32 *)base + offset;
            }
        }

        return;
    } else if (id >= 3000) {
        offset = *(s32 *)(tables + 0x7A08 + (id - 3000) * 8);
        base = tables + 0x7A04;
    } else if (id >= 2000) {
        offset = *(s32 *)(tables + 0x7A08 + (id - 2000 + language_step()) * 8);
        base = tables + 0x7A04;
    } else {
        offset = *(s32 *)(tables + 0x2250 + (id - 1000 + language_step()) * 4);
        base = tables + 0x224C;
    }

    if (offset != 0) {
        *out1 = *(s32 *)base + offset;
    }
}
