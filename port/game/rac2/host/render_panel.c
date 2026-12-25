/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: the off-screen panels a pause-menu page's panels and a cutscene's object
 * preview render into, as panels of the frame recorder (docs/port/FRAME_RECORDER.md, section
 * 3.3, docs/port/SCREEN_EFFECTS.md, section 5.1).
 *
 * gfx_build_screen_sprite_packet (func_00285030) is what both gfx_setup_screen_copy_draw_state
 * (func_00280510, the panels) and gfx_setup_offscreen_target (func_0027B9C0, the cutscene object preview's target)
 * run to point the draw environment at an area of the console's frame memory and clear it; what the
 * game draws after goes there until a draw-list header puts the screen back: gfx_run_screen_effect_setup.
 * Here the game's own C runs unchanged and the recorder is told where the panel opens and closes, at the
 * list cursor of each: the packets, the 2D quads and the moby markers in between are drawn into a
 * native render target (its id says which block it stood for), and the quad that shows the panel
 * (g_quad_texture, a texture at that block) samples it.
 *
 * Measured in hidden runs on box1 (NTSC-U): the Ship Shack vendor (level 24), the seven
 * pause pages (level 4) and space flight (level 5) never reach func_00285030, so these wrappers did
 * not run there: the pause pages' panels carry flag bit 1 (drawn directly, not through func_00280510;
 * the Weapons page's panel has flags 9) and the vendor does not use the pause panels at all
 * (menu_draw_pause_panels, func_002CBC58, 0 calls). func_0027B9C0 runs only when a cutscene holds an
 * object to preview (g_scene_playback_state.capture; flight leaves it empty). OPENRAC_UI_LOG logs
 * the panels that open.
 *
 * No window: the game's own, nothing recorded.
 */
#include "../../common/lib/render_panel.h"

#include "../../common/lib/ui_state.h"
#include "game_protos.h"
#include "rac2.h"

/* Points the draw environment at a panel of frame memory and clears it (the game's). */
void func_00285030__game(int tw, int th, int tbp, int mode);

/* Opens a native panel at the list's cursor, then runs the game's gfx_build_screen_sprite_packet.
 * `tw` and `th` are the size's log2, `tbp` the panel's block. */
void func_00285030(int tw, int th, int tbp, int mode) {
    const gaddr before = GREF(gaddr, RAC2_LIST_CURSOR);

    openrac_panel_open(RAC2_LIST_CURSOR, tw, th, tbp);
    func_00285030__game(tw, th, tbp, mode);
    openrac_ui_state_sent(before, GREF(gaddr, RAC2_LIST_CURSOR));
}

/* DrawCenteredCaptureBackground: strips over the whole panel that keep its colour, make it opaque
 * and clear its depth. */
void func_00285398(int w, int h) {
    const gaddr before = GREF(gaddr, RAC2_LIST_CURSOR);

    func_00285398__game(w, h);
    openrac_ui_state_sent(before, GREF(gaddr, RAC2_LIST_CURSOR));
    openrac_panel_clear_depth(RAC2_LIST_CURSOR);
}

/* Puts the screen's draw environment back (the game's). */
void func_00284EA8__game(void);

/* gfx_append_draw_list_header: the packet that puts the screen's draw environment back (after a
 * panel, gfx_run_screen_effect_setup and gfx_call_sync_helper run it). */
void func_00284EA8(void) {
    const gaddr before = GREF(gaddr, RAC2_LIST_CURSOR);

    openrac_panel_close(RAC2_LIST_CURSOR);
    func_00284EA8__game();
    openrac_ui_state_sent(before, GREF(gaddr, RAC2_LIST_CURSOR));
}
