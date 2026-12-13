/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The bolt pickup limit as a level's copy of moby_spawn_bolt_pickups forms it (bolt_limit.h). */
#include <stdio.h>
#include <stdlib.h>

#include "../game/rac2/host/bolt_limit.h"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* Checks the limit formed by the two instructions of each copy, and what forms none. The words are
 * MIPS lui and addiu encodings worked out by hand (documented: the MIPS instruction set). */
int main(void) {
    /* Aranos' and Barlow's copies (lui v1,0 then addiu s3,v1,300 or 600). */
    CHECK(rac2_bolt_limit_formed(0x3C030000u, 0x2473012Cu) == 300);
    CHECK(rac2_bolt_limit_formed(0x3C030000u, 0x24730258u) == 600);
    /* The executable's placeholder: a negative low half takes one from the high half. */
    CHECK(rac2_bolt_limit_formed(0x3C0377FDu, 0x2473B227u) == 0x77FCB227);
    /* Another register or another instruction forms no limit. */
    CHECK(rac2_bolt_limit_formed(0x3C040000u, 0x2473012Cu) == 0);
    CHECK(rac2_bolt_limit_formed(0x3C030000u, 0x2463012Cu) == 0);
    CHECK(rac2_bolt_limit_formed(0, 0) == 0);
    puts("rac2_bolt_limit: ok");

    return 0;
}
