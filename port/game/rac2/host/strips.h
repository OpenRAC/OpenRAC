/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What rac2's strips (strips.c) share with the files next to them.
 */
#ifndef OPENRAC_RAC2_STRIPS_H
#define OPENRAC_RAC2_STRIPS_H

#include <stdint.h>

#include "openrac/ui_item.h"

/* The image texture word `texture` names, an openrac_strip_image: a copy of the frame, or an effect
 * texture. */
int rac2_strip_image(uint64_t texture, openrac_game_ui_image* image);

#endif
