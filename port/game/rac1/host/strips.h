/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What rac1's strips (strips.c) share with the files next to them.
 */
#ifndef OPENRAC_RAC1_STRIPS_H
#define OPENRAC_RAC1_STRIPS_H

#include <stdint.h>

#include "openrac/ui_item.h"

/* Finds the pixels and palette of the effect texture `tex0` names, from the game's effect table: 0
 * when it has none (effect_quad.c). */
uint32_t rac1_effect_texture(uint64_t tex0, uint32_t* pixels, uint32_t* clut);

/* The image texture word `texture` names, an openrac_strip_image: a picture the game sent, or an
 * effect texture. */
int rac1_strip_image(uint64_t texture, openrac_game_ui_image* image);

/* Whether the strip drawn now is left out, as a second pass over an enhanced pool
 * (water_surfaces.c). Asked once for each strip. */
int rac1_water_strip_left_out(void);

#endif
