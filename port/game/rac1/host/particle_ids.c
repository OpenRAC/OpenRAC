/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The ids of Ratchet & Clank's particles (particle_ids.h): the numbers they get when made, and the
 * types that are made again each tick.
 */
#include "particle_ids.h"

#include <string.h>

/* The top bits of an id, which keep the two forms apart from each other and from the ids of other
 * effect quads, a moby's address plus a count (rac1_effect_quad_id). */
#define NUMBERED 0x80000000u
#define REMADE 0x40000000u

/* The bits of a remade particle's id below its top ones: 20 of the moby (its address without the
 * low byte, as mobys are 0x100 bytes apart), 2 of the type's place in s_remade, 8 of the order. */
#define MAKER_SHIFT 8u
#define MAKER_MASK 0xFFFFFu
#define ORDER_BITS 8u
#define TYPE_BITS 2u

/* How many types are made again each tick. */
#define REMADE_TYPES 4

/* A type whose particles are made again each tick. */
typedef struct {
    uint8_t type;  /* The record's byte 0. */
    uint8_t timer; /* The offset of the ticks left in the record, 16 bits. */
} remade_type;

/* A particle made since the last tick's were drawn. */
typedef struct {
    uint32_t slot;  /* Its record. */
    uint32_t id;    /* The id it got when made. */
    uint32_t maker; /* The moby updated when it was made. */
} new_particle;

/* The types some code makes for one tick, again each tick (seen in game code: the spawners in
 * effect_particle_updates.c and alpha_fade_particle_updates.c). Others of the same types live
 * longer. */
static const remade_type s_remade[REMADE_TYPES] = {
    {23, 0x0A}, /* a ship's exhaust */
    {26, 0x24}, /* the glow of a Gadgebot taken in */
    {59, 0x0A}, /* the halos of pickups and shots */
    {69, 0x0A}, /* the Plasmabots' glow */
};

/* The id of the particle last made in each record; 0 before one is made or drawn there. */
static uint32_t s_ids[RAC1_PARTICLES];
/* The last number given. */
static uint32_t s_numbers;
/* The new particles of mobys, in the order they were made, and how many. Those past the pool's
 * size are not kept, so they keep their numbers. */
static new_particle s_new[RAC1_PARTICLES];
static uint32_t s_new_count;

/* Returns the id of the next particle made: its number, which the top bit marks. */
static uint32_t next_number(void) {
    return NUMBERED | ++s_numbers;
}

/* Returns the place in s_remade of the type of `record` when it is drawn this tick only, or -1. */
static int remade_index(const uint8_t* record) {
    /* Four rows: no index is worth its room. */
    for (int n = 0; n < REMADE_TYPES; ++n) {
        int16_t ticks_left;

        /* Only the type's own row says where its ticks left are. */
        if (s_remade[n].type != record[0]) {
            continue;
        }

        memcpy(&ticks_left, record + s_remade[n].timer, sizeof ticks_left);

        /* With one tick left when drawn, the next update frees it. */
        return ticks_left == 1 ? n : -1;
    }

    return -1;
}

void rac1_particle_made(uint32_t slot, uint32_t maker) {
    /* No record of the pool. */
    if (slot >= RAC1_PARTICLES) {
        return;
    }

    s_ids[slot] = next_number();

    /* Without a moby there is nothing to match it by next tick. */
    if (maker != 0 && s_new_count < RAC1_PARTICLES) {
        s_new[s_new_count++] = (new_particle){slot, s_ids[slot], maker};
    }
}

void rac1_match_remade_particles(const uint8_t* records) {
    uint32_t orders[REMADE_TYPES] = {0};
    uint32_t maker = 0;

    /* In the order they were made, which their slots need not follow. */
    for (uint32_t n = 0; n < s_new_count; ++n) {
        const new_particle* made = &s_new[n];
        const int remade = remade_index(records + made->slot * RAC1_PARTICLE_BYTES);

        /* One that lives on keeps its number; a record used again since holds a later one. */
        if (remade < 0 || s_ids[made->slot] != made->id) {
            continue;
        }

        /* A moby makes all its particles in its one update a tick, so another moby starts anew. */
        if (made->maker != maker) {
            maker = made->maker;
            memset(orders, 0, sizeof orders);
        }

        const uint32_t order = orders[remade]++;

        /* Past the order's bits it would take the id of another, so it keeps its number. */
        if (order >> ORDER_BITS != 0) {
            continue;
        }

        s_ids[made->slot] = REMADE
                            | ((maker >> MAKER_SHIFT) & MAKER_MASK) << (TYPE_BITS + ORDER_BITS)
                            | (uint32_t)remade << ORDER_BITS | order;
    }

    s_new_count = 0;
}

uint32_t rac1_particle_id(uint32_t slot) {
    /* A loaded state brought it to a record not used before: it was not seen made. */
    if (s_ids[slot] == 0) {
        s_ids[slot] = next_number();
    }

    return s_ids[slot];
}
