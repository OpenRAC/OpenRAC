/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank: the routines that set how the next things are drawn (blending, tests, filters,
 * what a draw is cut to). Each runs as the game's C, and what it sent is kept as the state the 2D
 * layer's quads are recorded with (common/lib/ui_state.h). The other routines that set some of it
 * with their own work tell of it where they are wrapped (render_panel.c, screen_fade.c,
 * ui_rects.c).
 */
#include "../../common/lib/ui_state.h"
#include "rac1.h"

/* The list cursor the routines send through (g_render_packet_cursor). */
#define LIST_CURSOR OPENRAC_DATA(RAC1_ADDR(0x00161000u))

/* PutDrawBufferSmall: the draw environment of the small buffer. */
OPENRAC_SETTINGS_ROUTINE(LIST_CURSOR, func_001FB598, func_001FB598__game, (void), ())
/* ResetGsRegisters: every setting as the frame starts. */
OPENRAC_SETTINGS_ROUTINE(LIST_CURSOR, func_001F3C10, func_001F3C10__game, (void), ())
/* VU1_addDataRef: a table of the game's own, sent by its address. */
OPENRAC_SETTINGS_ROUTINE(
    LIST_CURSOR,
    func_00234B48,
    func_00234B48__game,
    (RAC1_TYPE_func_00234B48_data data, int quadwords),
    (data, quadwords)
)
/* VU1_setScissor: the columns and lines drawn. */
OPENRAC_SETTINGS_ROUTINE(
    LIST_CURSOR,
    func_00234D58,
    func_00234D58__game,
    (int x0, int x1, int y0, int y1),
    (x0, x1, y0, y1)
)
/* VU1_gsRegsNormal, vu1_gs_regs_alt and VU1_gsRegsDrawEnvironment: three tables of settings. */
OPENRAC_SETTINGS_ROUTINE(LIST_CURSOR, func_00234EE0, func_00234EE0__game, (void), ())
OPENRAC_SETTINGS_ROUTINE(LIST_CURSOR, func_00234F40, func_00234F40__game, (void), ())
OPENRAC_SETTINGS_ROUTINE(LIST_CURSOR, func_00234FA8, func_00234FA8__game, (void), ())
