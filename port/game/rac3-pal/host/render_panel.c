/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal: the off-screen panel a cutscene's monitor shows, as a panel of the frame recorder
 * (../../common/lib/render_panel.h). The preview (the boot program's func_00388A90) points the draw
 * environment at an area of frame memory (func_00392820), clears its depth (func_00392C48), draws up
 * to four mobys there, puts the screen back (func_00392698) and shows the area as world quads. The
 * same instructions as Going Commando's (rac2/host/render_panel.c). The game's own C runs, and the
 * recorder is told of each step at the list's cursor.
 *
 * The boot program, frontbin and the levels each have a copy. The multiplayer maps' copies are left
 * alone: no cutscene plays there.
 */
#include "../../common/lib/render_panel.h"

#include "game_protos.h"
#include "ui2d.h"

/* Points the draw environment at a panel of frame memory and clears it: the boot program's.
 * `tw` and `th` are the size's log2, `tbp` its place. */
void func_00392820(int tw, int th, int tbp, int mode) {
    openrac_panel_open(rac3_ui2d_boot().cursor, tw, th, tbp);
    func_00392820__game(tw, th, tbp, mode);
}

/* Frontbin's copy of func_00392820. */
void func_00392440__frontbin(int tw, int th, int tbp, int mode) {
    openrac_panel_open(rac3_ui2d_boot().cursor, tw, th, tbp);
    func_00392440__frontbin__game(tw, th, tbp, mode);
}

/* The levels' copy of func_00392820. */
void func_L01_00415480(int tw, int th, int tbp, int mode) {
    openrac_panel_open(rac3_ui2d_level().cursor, tw, th, tbp);
    func_L01_00415480__game(tw, th, tbp, mode);
}

/* Strips `w` x `h` about the middle that keep the colour, make it opaque and clear the depth: the
 * boot program's. */
void func_00392C48(int w, int h) {
    func_00392C48__game(w, h);
    openrac_panel_clear_depth(rac3_ui2d_boot().cursor);
}

/* Frontbin's copy of func_00392C48. */
void func_00392868__frontbin(int w, int h) {
    func_00392868__frontbin__game(w, h);
    openrac_panel_clear_depth(rac3_ui2d_boot().cursor);
}

/* The levels' copy of func_00392C48. */
void func_L01_004158A8(int w, int h) {
    func_L01_004158A8__game(w, h);
    openrac_panel_clear_depth(rac3_ui2d_level().cursor);
}

/* Puts the screen's draw environment back: the boot program's. */
void func_00392698(void) {
    openrac_panel_close(rac3_ui2d_boot().cursor);
    func_00392698__game();
}

/* Frontbin's copy of func_00392698. */
void func_003922B8__frontbin(void) {
    openrac_panel_close(rac3_ui2d_boot().cursor);
    func_003922B8__frontbin__game();
}

/* The levels' copy of func_00392698. */
void func_L01_004152F8(void) {
    openrac_panel_close(rac3_ui2d_level().cursor);
    func_L01_004152F8__game();
}
