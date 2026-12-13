/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The host interface the HUD panels test builds against: guest memory and level data come from
 * the test's own buffers, not a running game. */
#pragma once
#include "game_protos.h"
/* Returns the test's host pointer for guest `address`. */
void* test_memory(gaddr address);
/* Returns the address of `address` in level `level`'s data, as the test maps it. */
gaddr test_level_data(int level, gaddr address);
/* Returns the on or off byte of the fix named `key`, which the test sets. */
const unsigned char* openrac_game_fix(const char* key);
/* Reads or writes a `type` at a guest address through the test's memory. */
#define GREF(type, address) (*(type*)test_memory(address))
/* The address of a level's data, through the test's map. */
#define OPENRAC_LDATA(level, address) test_level_data(level, address)
