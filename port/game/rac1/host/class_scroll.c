/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Ratchet & Clank: a moby class's texture scroll, for the picture (common/lib/class_scroll.h).
 *
 * Some classes scroll their texture each tick through offset_moby_class_point_pairs
 * (func_L00_0024FFE8; US FUN_L00_0024efb0): Gemlik Base's force fields (classes 404, 405) and its
 * gates (674, 677, 680), Qwark's ship shield (352) and the flame trail. The game's C runs as it is.
 */
#include "game/common/lib/class_scroll.h"

#include "rac1.h"

/* offset_moby_class_point_pairs: the game's scroll, noted. */
void func_L00_0024FFE8(gaddr moby_class, int dx, int dy) {
    openrac_class_scroll(moby_class, dx, dy, func_L00_0024FFE8__game);
}

__attribute__((constructor)) static void install_class_scroll(void) {
    openrac_game_moby_uv_scroll = openrac_class_scroll_of_moby;
}
