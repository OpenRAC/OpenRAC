/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The bolt pickup limit of the loaded level, for Bolt_SpawnPickups (Going Commando's
 * rac2/host/bolt_limit.c, T-118).
 *
 * Bolt_SpawnPickups (Veldin's func_L01_0044D360, NTSC-U's func_L01_0044A0E8, one copy in each of
 * the 34 story levels) scales a small drop by how fast the level is played against a limit in
 * bolts a minute. Each level's copy forms the limit in its own code, `lui v1, 0` then
 * `addiu t0, v1, LIMIT` (the 101st and 102nd words): 600 on Veldin, 360 on Florana, 60 on the
 * Phoenix, 0 in Annihilation Nation, 6000 in the Aquatos Sewers (read from every level's program,
 * PAL and NTSC-U alike). The decompilation's C writes it as Veldin's datum D_L01_00000258, so every
 * level got 600: small drops paid five times, or a tenth, where the console pays neither.
 * The C asks here once rac3-decomp's src/levels/shared/L01_0044CCC0.c (and src/us/levels/
 * func_L01_0044A0E8.c) take the limit from openrac_rac3_bolt_pickup_limit() under OPENRAC_HOSTGEN,
 * as rac2-decomp's moby_spawn_bolt_pickups does (hostgen.json "host_functions").
 */
#include <stdint.h>

#include "game_protos.h"
#include "openrac/guest.h"
#include "rac3_version.h"

/* Veldin's limit, which the C has: the answer where no copy is loaded or its pair is not found. */
#define VELDIN_LIMIT 600
/* The copy's size in bytes (rac3-decomp config/levels/functions.tsv). */
#define COPY_SIZE 2976u
/* An instruction's size, and the pair's. */
#define WORD 4u
#define PAIR 8u
/* lui v1 and addiu t0,v1 without their immediates, and the immediate's mask. */
#define LUI_V1 0x3C030000u
#define ADDIU_T0_V1 0x24680000u
#define OPCODE_MASK 0xFFFF0000u
#define IMMEDIATE_MASK 0xFFFFu

/* Whether the words at `at` are the pair; its limit (the lui's upper half plus the signed addiu)
 * into `limit`. Annihilation Nation's limit is 0, so a found pair is told apart by the result. */
static int formed_at(gaddr at, int* limit) {
    const uint32_t hi = GREF(uint32_t, at);
    const uint32_t lo = GREF(uint32_t, at + WORD);
    /* Only the lui and addiu on the limit's registers form it. */
    if ((hi & OPCODE_MASK) != LUI_V1 || (lo & OPCODE_MASK) != ADDIU_T0_V1) {
        return 0;
    }
    const uint32_t low = (uint32_t)(int32_t)(int16_t)(lo & IMMEDIATE_MASK);
    *limit = (int)(((hi & IMMEDIATE_MASK) << 16) + low);
    return 1;
}

/* The limit the loaded level's copy forms, read from its code in memory as the PS2 runs it;
 * Veldin's where no level has the copy. game_protos.h declares it once the C calls it. */
int game_openrac_rac3_bolt_pickup_limit(void);

int game_openrac_rac3_bolt_pickup_limit(void) {
    static gaddr place;
    static uint32_t offset;
    const gaddr copy = OPENRAC_LCODE(1, RAC3_LADDR(1, 0x0044D360u));
    int limit = VELDIN_LIMIT;

    /* No copy of the function in the program loaded (the boot program, the multiplayer menus). */
    if (openrac_guest_function(copy) != (openrac_host_fn)func_L01_0044D360) {
        return VELDIN_LIMIT;
    }

    /* The copy read last time: its pair is where it was. */
    if (copy == place && formed_at(copy + offset, &limit)) {
        return limit;
    }

    for (uint32_t at = 0; at + PAIR <= COPY_SIZE; at += WORD) {
        /* The copy's one lui and addiu pair on those registers. */
        if (formed_at(copy + at, &limit)) {
            place = copy;
            offset = at;
            return limit;
        }
    }
    return VELDIN_LIMIT;
}
