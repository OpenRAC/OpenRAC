/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The bolt pickup limit of the loaded level, for moby_spawn_bolt_pickups.
 *
 * moby_spawn_bolt_pickups (func_002ADB78, and each level's copy func_L00_00321878) scales a small
 * drop by how fast the level is played against a limit in bolts a minute. Each level's copy forms
 * the limit in its own code (lui v1 then addiu s3,v1): 300 on Aranos, 600 on Barlow. The
 * executable's copy holds 0x77FCB227 there, a placeholder. The C had one value for every level,
 * so the port paid five times every small drop with no cap. rac2-decomp's C asks here instead
 * (games/rac2/decomp-patches, hostgen.json "host_functions").
 */
#include "bolt_limit.h"

#include <stdint.h>
#include <stdlib.h>

#include "game_protos.h"
#include "openrac/guest.h"
#include "rac2.h"

/* The executable's placeholder, the limit where no level copy is loaded (as on the PS2). */
#define PLACEHOLDER_LIMIT 0x77FCB227
/* The level copy's size in bytes (rac2-decomp's config/levels/functions.tsv). */
#define COPY_SIZE 2988u
/* An instruction's size, and the pair's. */
#define WORD 4u
#define PAIR 8u

/* Level 0's place of the copy: the address in its name (func_L00_<address>), which each disc's
 * build writes as its own (rac2_names.tsv). */
static gaddr level0_copy(void) {
    const char* name = RAC2_NAME(func_L00_00321878);

    return (gaddr)strtoul(name + sizeof("func_L00_") - 1, NULL, 16);
}

/* The limit the pair at `at` forms, or 0 where the words there are not the pair. */
static int formed_at(gaddr at) {
    return rac2_bolt_limit_formed(GREF(uint32_t, at), GREF(uint32_t, at + WORD));
}

/* The limit the loaded level's copy forms, read from its code in memory as the PS2 runs it; the
 * executable's placeholder where no level has the copy. */
int game_openrac_rac2_bolt_pickup_limit(void) {
    /* The copy the pair was found in last time, and the pair's offset in it. */
    static gaddr place;
    static uint32_t offset;
    const gaddr copy = OPENRAC_LCODE(0, level0_copy());

    /* No copy of the function in the program loaded (the executable). */
    if (openrac_guest_function(copy) != (openrac_host_fn)func_L00_00321878) {
        return PLACEHOLDER_LIMIT;
    }

    /* The copy read last time: its pair is where it was. */
    if (copy == place) {
        const int limit = formed_at(copy + offset);

        /* The level code there may have been replaced since; then the copy is searched again. */
        if (limit != 0) {
            return limit;
        }
    }

    /* Each word of the copy is tried as the pair's first, until the pair fits no more. */
    for (uint32_t at = 0; at + PAIR <= COPY_SIZE; at += WORD) {
        const int limit = formed_at(copy + at);

        /* The copy's one lui and addiu pair on those registers. */
        if (limit != 0) {
            place = copy;
            offset = at;
            return limit;
        }
    }

    return PLACEHOLDER_LIMIT;
}
