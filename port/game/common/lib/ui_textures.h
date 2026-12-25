/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The textures of a game's 2D layer, recorded as the game names them. For each part of a frame the
 * game starts its texture memory again, lists every texture the part draws with as it names it
 * (GetEffectTex and the HUD's), and sends the list's pictures once the part is drawn. The list is
 * read before each quad is recorded, so that the window has the textures the quad may sample. */
#ifndef OPENRAC_LIB_UI_TEXTURES_H
#define OPENRAC_LIB_UI_TEXTURES_H

#include "openrac/guest.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The game has started its texture memory again: its list, the word at `count` and the entries at
 * `entries`, is followed from its start. */
void openrac_ui_textures_start(gaddr count, gaddr entries);

/* Records the textures the game has listed since the last call, at the place its display list has
 * got to (the word at `cursor`). */
void openrac_ui_textures_record(gaddr cursor);

#ifdef __cplusplus
}
#endif

#endif
