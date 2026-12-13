/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What port/game/rac1/host/shared.c needs of rac1.h, for rac1_shared_test.c: game memory is the
 * test's array, and an address is an offset in it.
 */
#ifndef RAC1_SHARED_STUB_H
#define RAC1_SHARED_STUB_H
/* The real rac1.h, which shared.c names beside itself, stays out. */
#define OPENRAC_RAC1_H

#include <stdint.h>

/* A game address: an offset in test_memory. */
typedef uint32_t gaddr;

/* The tags of the shared sections, the values the real contract gives them. */
#define OPENRAC_GAME_SHARED_GOLD_WEAPONS 1
#define OPENRAC_GAME_SHARED_SKILL_POINTS 2
#define OPENRAC_GAME_SHARED_LEVEL_FLAGS 3
#define OPENRAC_GAME_SHARED_SPECIAL_ITEMS 4

/* The test's game memory, 2 MiB, and whether a level runs (the test sets both). */
extern uint8_t test_memory[0x200000];
extern int test_level_running;

/* Addresses are offsets in test_memory, so they need no mapping. */
#define RAC1_ADDR(a) (a)
#define OPENRAC_DATA(a) (a)
#define G(a) ((void*)(test_memory + (a)))

/* Returns whether a level runs, as the test set it. */
static inline int rac1_level_running(void) {
    return test_level_running;
}

/* Copies the section `tag` names into `out`; its size in bytes, or -1 when it does not fit. */
int rac1_shared_read(int tag, void* out, uint32_t size);
/* Merges `data` into the section `tag` names; 1 when taken, 0 when not. */
int rac1_shared_give(int tag, const void* data, uint32_t size);
/* Copies the mission flags of `level` into `out`; 1 when read, 0 when not. */
int rac1_mission_state_read(int level, uint8_t* out);
/* Merges the mission flags of `level` from `in`; 1 when taken, 0 when not. */
int rac1_mission_state_write(int level, const uint8_t* in);
/* Clears the mission flags of `level` that `flags` marks; 1 when done, 0 when not. */
int rac1_mission_state_clear(int level, const uint8_t* flags);

#endif
