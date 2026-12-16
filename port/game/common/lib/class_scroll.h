/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A moby class's texture scroll, for the games whose host C wraps the scroll (rac1/host and
 * rac2/host class_scroll.c). Ratchet & Clank and Going Commando share the routine
 * (offset_moby_class_point_pairs): it adds to the ST pairs of every high and low LOD packet in
 * the class's data. The port draws a class from the model it extracted at load, so it notes how
 * far the routine moved them, and the picture moves the model's UVs as far. */
#ifndef OPENRAC_CLASS_SCROLL_H
#define OPENRAC_CLASS_SCROLL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The game's routine: the class at `moby_class`, its ST moved by `dx` and `dy`. */
typedef void (*openrac_class_scroll_fn)(uint32_t moby_class, int dx, int dy);

/* Runs the game's routine `game` and notes the class's first ST pair before and after it. */
void openrac_class_scroll(uint32_t moby_class, int dx, int dy, openrac_class_scroll_fn game);

/* How far the class of the moby at `moby` (its class at +0x24) has scrolled since its data was
 * loaded, in ST units (4096 = one texture width), into `st`. 0, `st` untouched, when it never
 * scrolled or its data was loaded again since. Fits openrac_game_moby_uv_scroll. */
int openrac_class_scroll_of_moby(uint32_t moby, int16_t st[2]);

#ifdef __cplusplus
}
#endif

#endif
