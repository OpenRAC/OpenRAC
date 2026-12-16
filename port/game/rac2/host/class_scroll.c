/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Going Commando: a moby class's texture scroll, for the picture (common/lib/class_scroll.h).
 *
 * Some classes scroll their texture through offset_moby_class_point_pairs (func_L00_00310838,
 * the same code as Ratchet & Clank's): Tabora's waterfall (UpdateWaterfall) and a few others. The
 * game's code runs as it is.
 */
#include "game/common/lib/class_scroll.h"

#include "game_protos.h"
#include "openrac/game_host.h"
#include "rac2.h"

/* offset_moby_class_point_pairs: the game's scroll, noted. */
void func_L00_00310838(gaddr moby_class, int dx, int dy) {
    openrac_class_scroll(moby_class, dx, dy, func_L00_00310838__game);
}

/* Lets the picture ask how far a moby's class has scrolled. */
void rac2_install_class_scroll(void) {
    openrac_game_moby_uv_scroll = openrac_class_scroll_of_moby;
}
