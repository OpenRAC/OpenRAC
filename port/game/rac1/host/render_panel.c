/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank: the off-screen panels the vendor's monitors and the pause menu render
 * into, as panels of the frame recorder (docs/port/FRAME_RECORDER.md, section 3.3, and
 * docs/port/SCREEN_EFFECTS.md, section 5.1).
 *
 * setup_render_target (func_001FB608) points the draw environment at a (1 << a) x (1 << b) area of
 * the console's frame memory and clears it (the monitors' background func_001FB908 follows it);
 * everything the game then draws goes there until PutDrawBufferLarge (func_001FB498) puts the draw
 * buffer back. Here the game's own C runs unchanged, and the recorder is told where the panel opens
 * and where it closes, at the list cursor of each: the commands in between are drawn into a native
 * render target (its id says which block it stood for), and the quad that later shows the panel (a
 * texture at that block) samples it.
 *
 * The two clears the game's packets make in a panel are recorded too. setup_render_target's packet
 * ends in a black sprite over the whole area (colour and depth, test always); the monitors'
 * background (draw_centered_capture_background, func_001FB908) is a sprite of 512 x 512 (test
 * always) that leaves the colour as it is (ALPHA Cd) and writes depth 0, over the panel's whole
 * area. Here the first is recorded as a fill of colour 0 and depth 0 at the panel's opening, and
 * the second as a depth-only fill at the cursor its sprite's packet began at. The monitors' passes
 * run the background once more after the panel is closed, over the screen's depth, which is recorded
 * the same way.
 */
#include <stdio.h>

#include "../../common/lib/ui_state.h"
#include "openrac/frame.h"
#include "openrac/host_env.h"
#include "rac1.h"

#if !RAC1_OMIT(func_001FB608) && !RAC1_OMIT(func_001FB498) && !RAC1_OMIT(func_001FB908)
/* The list cursor the packets are appended through (g_render_packet_cursor). */
#define LIST_CURSOR RAC1_ADDR(0x00161000u)
/* The game's vertical-sync counter (game_frame_counter): one step a displayed frame. */
#define FRAME_COUNTER RAC1_ADDR(0x0015F538u)
/* A panel's port id: this base and the page its memory starts at (c >> 13). */
#define PANEL_BASE 0x52320000u

/* The frame a panel was opened in, or -1: the close only follows an open of the same frame. */
static int s_open_frame = -1;
/* The open panel's size in pixels. */
static int s_panel_w, s_panel_h;

enum {
    PAGE_BLOCKS = 32,        /* the 256-byte blocks of a page of frame memory */
    BACKGROUND_SIZE = 0x200, /* every caller of the monitors' background passes 512 x 512 */
    BACKGROUND_STRIPS = 16   /* 512 / 32 sprites a pair of corners each */
};

/* setup_render_target: opens a panel of (1 << a) x (1 << b) at frame memory `c` in the recorder,
 * runs the game's C, then records the clear its packet ends with as a fill. */
void func_001FB608(int a, int b, int c) {
    /* Only a native window records panels, and only sizes the console's frame memory can hold. */
    if (openrac_frame_native() && a > 0 && a <= 10 && b > 0 && b <= 10) {
        openrac_frame_anchor_at(OPENRAC_DATA(LIST_CURSOR));
        const unsigned page = ((unsigned)c >> 13) & 0xFFFFu;

        openrac_frame_target_begin(PANEL_BASE | page, 1 << a, 1 << b, page * PAGE_BLOCKS);
        s_open_frame = GREF(int, OPENRAC_DATA(FRAME_COUNTER));
        s_panel_w = 1 << a;
        s_panel_h = 1 << b;
    }

    const gaddr cursor = OPENRAC_DATA(LIST_CURSOR);
    const gaddr sent = GREF(gaddr, cursor);
    const gaddr before = openrac_frame_ram_cursor(sent);

    func_001FB608__game(a, b, c);
    openrac_ui_state_sent(sent, GREF(gaddr, cursor));

    /* The clear is recorded only for a panel opened this frame. */
    if (s_open_frame < 0 || s_open_frame != GREF(int, OPENRAC_DATA(FRAME_COUNTER))
        || before == UINT32_MAX || !openrac_frame_native()) {
        return;
    }

    /* At the packet's start, where the panel opened: the clear follows its TargetBegin there. */
    openrac_frame_anchor(before);
    openrac_frame_fill_depth(
        NULL,
        0,
        OPENRAC_BLEND_OPAQUE | OPENRAC_PICTURE_WHOLE,
        0,
        24,
        OPENRAC_DEPTH_ALWAYS,
        OPENRAC_WRITE_COLOUR | OPENRAC_WRITE_DEPTH
    );
}

/* draw_centered_capture_background (func_001FB908): the depth clear, as above, in a panel of this
 * frame and, after the panel is closed, over the screen (the monitors' passes clear the large
 * buffer's depth again before their quad). The game sets the ALPHA register first (a register
 * packet of three quadwords the C appends before the sprite's). */
void func_001FB908(int w, int h) {
    const gaddr cursor = OPENRAC_DATA(LIST_CURSOR);
    const gaddr sent = GREF(gaddr, cursor);
    const gaddr before = openrac_frame_ram_cursor(sent);

    func_001FB908__game(w, h);
    openrac_ui_state_sent(sent, GREF(gaddr, cursor));

    /* Only the 512 x 512 background every caller passes is known to be this clear. */
    if (before == UINT32_MAX || !openrac_frame_native() || w != BACKGROUND_SIZE
        || h != BACKGROUND_SIZE) {
        return;
    }

    const int in_panel =
        s_open_frame >= 0 && s_open_frame == GREF(int, OPENRAC_DATA(FRAME_COUNTER));

    /* A panel larger than the background would not be cleared whole by a full fill. */
    if (in_panel && (s_panel_w > w || s_panel_h > h)) {
        return;
    }
    /* One DMA tag, then five quadwords of header and a quadword a strip: the sprite's packet is
     * the last of what the call appended. */
    const uint32_t quadwords = BACKGROUND_STRIPS + 5u;
    const gaddr after = openrac_frame_ram_cursor(GREF(gaddr, cursor));

    /* The call must have appended at least the sprite's packet and its DMA tag. */
    if (after == UINT32_MAX || after < before + 16u * (quadwords + 1u)) {
        return;
    }

    const gaddr sprite = after - 16u * (quadwords + 1u);

    /* The packet's DMA tag must be the sprite's (a cnt tag of that many quadwords). */
    if (GREF(uint32_t, sprite) != (quadwords | 0x10000000u)) {
        return;
    }

    openrac_frame_anchor(sprite);
    openrac_frame_fill_depth(
        NULL,
        0,
        OPENRAC_BLEND_OPAQUE | OPENRAC_PICTURE_WHOLE,
        0,
        24,
        OPENRAC_DEPTH_ALWAYS,
        OPENRAC_WRITE_DEPTH
    );

    /* OPENRAC_UI_LOG asks for a line on the first clears. */
    if (openrac_env_string("OPENRAC_UI_LOG") != NULL) {
        static int logged;

        /* Four lines are enough to show the clears; more would fill the log every frame. */
        if (logged++ < 4) {
            fprintf(
                stderr,
                "render_panel: depth clear %s\n",
                in_panel ? "in a panel" : "over the screen"
            );
        }
    }
}

/* PutDrawBufferLarge: closes the open panel in the recorder, then puts the draw buffer back. */
void func_001FB498(void) {
    /* A panel is open in the recorder. */
    if (s_open_frame >= 0) {
        /* A panel opened in an earlier frame was never drawn into this one, so it is not closed. */
        if (s_open_frame == GREF(int, OPENRAC_DATA(FRAME_COUNTER))) {
            openrac_frame_anchor_at(OPENRAC_DATA(LIST_CURSOR));
            openrac_frame_target_end();
        }

        s_open_frame = -1;
    }

    const gaddr before = GREF(gaddr, OPENRAC_DATA(LIST_CURSOR));

    func_001FB498__game();
    openrac_ui_state_sent(before, GREF(gaddr, OPENRAC_DATA(LIST_CURSOR)));
}
#endif
