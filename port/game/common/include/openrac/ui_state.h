/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* The state a quad of the 2D layer is drawn with (openrac_game_ui_rect), in native values. */
#ifndef OPENRAC_UI_STATE_H
#define OPENRAC_UI_STATE_H

#include <stdint.h>

#include "openrac/material.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `material`: the blend, tests, filters and wrap; the quad's texture word has the rest. `origin_x`,
 * `origin_y`: the corners' coordinate of the target's top left pixel, in 16ths of a pixel.
 * `scissor`: the first and last column, then the first and last line drawn, in the target's pixels.
 * `depth_bits`: the size of a depth value (16, 24 or 32). `wrap`: the game's word for the wrap, with
 * the part of the texture it keeps to: a texture pack names a texture by both. */
typedef struct openrac_ui_state {
    openrac_material material;
    int32_t origin_x;
    int32_t origin_y;
    uint16_t scissor[4];
    uint32_t depth_bits;
    uint64_t wrap;
} openrac_ui_state;

#ifdef __cplusplus
}
#endif

#endif
