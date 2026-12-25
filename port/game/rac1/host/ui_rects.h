/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank: the 2D boxes of ui_rects.c, for the host C that records them itself.
 */
#ifndef OPENRAC_RAC1_UI_RECTS_H
#define OPENRAC_RAC1_UI_RECTS_H

/* With 1, the boxes are not recorded until the same call with 0 (calls nest). */
void rac1_ui_rects_off(int off);

#endif
