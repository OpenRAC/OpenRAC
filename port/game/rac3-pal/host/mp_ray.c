/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The rays of mp_ray.h, cast with each map's own copy of the game's line query.
 *
 * The query's writes: func_L39_005A12B8 installs the eight 2 KiB collision entries and their tags
 * at hit+4/+8. Even a miss advances hit+0x10 and stamps moby+0xA0. func_003D3CB0 and its animated
 * collision helper also use the scratchpad and the vector unit's registers. No damage record is
 * given, as in func_L39_00635270, so nothing is published about a contact and no moby's damage
 * index changes (seen in game code). */
#include "mp_ray.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "openrac/ee.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac3_version.h"

/* Level 39's line query record and moby table (seen in game code: func_L39_005A12B8,
 * func_L39_006779A8); each map has its own copy. */
#define LINE_HIT RAC3_LADDR(39, 0x0025F740u)
#define MOBY_TABLE RAC3_LADDR(39, 0x0024BF5Cu)

/* The record: its cache's entries and tags, the entry in use, and where the ray ended (seen in game
 * code: func_L39_005A12B8). */
#define HIT_CACHE 0x04u
#define HIT_TAGS 0x08u
#define HIT_ENTRY 0x0Cu
#define HIT_MATERIAL 0x1Cu /* its low five bits (seen in game code: collision_hit_material) */
#define MATERIAL_BITS 0x1Fu
#define HIT_PLACE 0x20u
#define HIT_BYTES 0x80u
#define CACHE_BYTES 0x4000u /* eight entries of 2 KiB */
#define TAGS_BYTES 0x40u
#define CACHE_ENTRIES 8u

/* A moby and its count of the last query that met it. */
#define MOBY_BYTES 0x100u
#define MOBY_LINE_COUNT 0xA0u

/* The start of the map's collision, which the record's first word leads to, tells the maps apart. */
#define MARK_BYTES 0x40000u
#define FNV_START 0xCBF29CE484222325u
#define FNV_PRIME 0x100000001B3u

/* What sight is asked with: the world and the solid mobys (seen in game code:
 * mp_player_nametags_draw). */
#define RAY_FLAGS 0x82

/* Only the game's thread casts rays. The large save stays off its stack. */
static struct {
    rac3_coll_line_fn line;
    gaddr hit, cache, tags, first;
    unsigned count; /* The mobys. */
    uint32_t* stamps;
    uint8_t scratch[GUEST_SCRATCHPAD_SIZE];
    uint8_t result[HIT_BYTES], entries[CACHE_BYTES], names[TAGS_BYTES];
    openrac_vu0_state vu;
} kept;

int mp_ray_begin(rac3_coll_line_fn line) {
    const gaddr hit = OPENRAC_LDATA(39, LINE_HIT);
    const gaddr pool = OPENRAC_LDATA(39, MOBY_TABLE);

    /* A map that is loading has no record or no table yet. */
    if (line == NULL || !hit || hit > GUEST_RAM_SIZE - HIT_BYTES || !pool
        || pool > GUEST_RAM_SIZE - 12) {
        return 0;
    }

    /* The table's last moby is its third word. */
    const gaddr first = GREF(gaddr, pool), last = GREF(gaddr, pool + 8);
    const gaddr cache = GREF(gaddr, hit + HIT_CACHE), tags = GREF(gaddr, hit + HIT_TAGS);

    /* Nor is a record in use while one of its parts is missing. */
    if (!first || first > last || last > GUEST_RAM_SIZE - MOBY_BYTES || (last - first) % MOBY_BYTES
        || !cache || cache > GUEST_RAM_SIZE - CACHE_BYTES || !tags
        || tags > GUEST_RAM_SIZE - TAGS_BYTES || GREF(unsigned, hit + HIT_ENTRY) >= CACHE_ENTRIES
        || !GREF(gaddr, hit)) {
        return 0;
    }

    const unsigned count = (last - first) / MOBY_BYTES + 1;
    uint32_t* stamps = malloc(count * sizeof *stamps);

    /* Without memory there are no rays this tick. */
    if (stamps == NULL) {
        return 0;
    }

    /* Every moby's count, as the query writes the ones it meets. */
    for (unsigned i = 0; i < count; i++) {
        stamps[i] = GREF(uint32_t, first + MOBY_BYTES * i + MOBY_LINE_COUNT);
    }

    kept.line = line;
    kept.hit = hit;
    kept.cache = cache;
    kept.tags = tags;
    kept.first = first;
    kept.count = count;
    kept.stamps = stamps;
    kept.vu = openrac_vu0;
    memcpy(kept.scratch, G(GUEST_SCRATCHPAD), sizeof kept.scratch);
    memcpy(kept.result, G(hit), sizeof kept.result);
    memcpy(kept.entries, G(cache), sizeof kept.entries);
    memcpy(kept.names, G(tags), sizeof kept.names);

    return 1;
}

int mp_ray_cast(const float from[3], const float to[3], int skip, float hit[3]) {
    GFRAME(ends, 32);
    uint8_t under[32];

    /* The two ends are the query's arguments in the game's memory, each four floats. */
    memcpy(under, G(ends), sizeof under);
    memcpy(G(ends), from, 3 * sizeof(float));
    GREF(float, ends + 12) = 1;
    memcpy(G(ends + 16), to, 3 * sizeof(float));
    GREF(float, ends + 28) = 1;

    const int found = kept.line((int)ends, (int)(ends + 16), RAY_FLAGS, skip, 0);

    memcpy(hit, G(kept.hit + HIT_PLACE), 3 * sizeof(float));
    memcpy(G(ends), under, sizeof under);

    return found != 0;
}

int mp_ray_material(void) {
    return (int)(GREF(uint32_t, kept.hit + HIT_MATERIAL) & MATERIAL_BITS);
}

uint64_t mp_ray_map_mark(void) {
    const gaddr from = GREF(gaddr, kept.hit);
    /* A server's own map keeps its ground in the port's memory, behind the console's. */
    const gaddr end =
        from >= GUEST_PORT_WORLDS ? GUEST_PORT_WORLDS + GUEST_PORT_WORLDS_SIZE : GUEST_RAM_SIZE;
    const gaddr to = from > end - MARK_BYTES ? end : from + MARK_BYTES;
    uint64_t mark = FNV_START;

    /* FNV-1a, a word at a time. */
    for (gaddr at = from; at < to; at += 4) {
        mark = (mark ^ GREF(uint32_t, at)) * FNV_PRIME;
    }

    return mark;
}

void mp_ray_end(void) {
    /* The mobys the rays met. */
    for (unsigned i = 0; i < kept.count; i++) {
        GREF(uint32_t, kept.first + MOBY_BYTES * i + MOBY_LINE_COUNT) = kept.stamps[i];
    }

    free(kept.stamps);
    kept.stamps = NULL;
    openrac_vu0 = kept.vu;
    memcpy(G(kept.tags), kept.names, sizeof kept.names);
    memcpy(G(kept.cache), kept.entries, sizeof kept.entries);
    memcpy(G(kept.hit), kept.result, sizeof kept.result);
    memcpy(G(GUEST_SCRATCHPAD), kept.scratch, sizeof kept.scratch);
}
