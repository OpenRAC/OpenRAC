/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The off-screen panel Going Commando and Up Your Arsenal draw a cutscene's monitor into, as a panel
 * of the frame recorder (docs/port/FRAME_RECORDER.md, section 3.3). A game points its draws at an area of frame
 * memory, draws the objects, puts the screen back and shows the area as a quad's texture. Each game's
 * host C wraps the three routines that do it and calls these beside the game's own. `cursor` is the
 * address of the word holding the display list's cursor. Nothing is recorded without a window. */
#ifndef OPENRAC_LIB_RENDER_PANEL_H
#define OPENRAC_LIB_RENDER_PANEL_H

#include "openrac/guest.h"

/* Opens a panel, cleared to see-through black and to the farthest depth. `tw` and `th` are its size's log2, `tbp`
 * its place in frame memory. Call it before the game's own routine. */
void openrac_panel_open(gaddr cursor, int tw, int th, int tbp);

/* Clears the depth of what is drawn into now, the panel or the screen, and makes it opaque. Its colour
 * stays. */
void openrac_panel_clear_depth(gaddr cursor);

/* The screen is drawn into again. Does nothing when no panel is open. */
void openrac_panel_close(gaddr cursor);

#endif
