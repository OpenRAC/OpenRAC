/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The map's picture in the pause menu: the game makes it of two maps of the level, the yellow one
 * where the player has been and the gray one elsewhere, by a mask of one bit a texel
 * (libraries.tsv, port = wrap). The made picture changes as the player explores, so a texture pack
 * could only name each explored state. The two maps go to the window first
 * (openrac_game_masked_picture): a pack dumps and replaces those two instead. rac1 does the same
 * (port/game/rac1/host/map_picture.c). */
#include "game_protos.h"
#include "openrac/game_host.h"
#include "rac2.h"

/* The map's picture: 512 x 512 texels of one byte (the map screen uploads it with TW = TH = 9). */
#define MAP_BYTES 0x40000u
/* A game address as an offset into its memory. */
#define RAM_MASK 0x01FFFFFFu

/* compose_bitmap_from_mask (func_00295BE8): each byte of `made` is the byte of `set` where its bit
 * of `mask` is on, else the byte of `clear`. The map screen passes the gray map as both `made` and
 * `clear`, and the yellow map as `set`. */
void func_00295BE8(gaddr made, gaddr set, gaddr clear, gaddr mask) {
    openrac_game_masked_picture(
        (gaddr)(set & RAM_MASK), (gaddr)(clear & RAM_MASK), (gaddr)(mask & RAM_MASK), MAP_BYTES
    );
    func_00295BE8__game(made, set, clear, mask);
}
