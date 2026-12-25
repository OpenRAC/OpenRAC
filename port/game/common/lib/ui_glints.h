/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The bolts' glints and glows: small sprites turned about a point of the world, which Ratchet &
 * Clank and Going Commando draw with the same routine. */
#ifndef OPENRAC_LIB_UI_GLINTS_H
#define OPENRAC_LIB_UI_GLINTS_H

#include "openrac/guest.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The game's routine has sent its glints to the list whose cursor is the word at `cursor`, from
 * `before` on: a setting (their blend), the glints, and the setting after them. Each glint is
 * recorded as a quad of the 2D layer with that blend. */
void openrac_ui_glints_record(gaddr before, gaddr cursor);

#ifdef __cplusplus
}
#endif

#endif
