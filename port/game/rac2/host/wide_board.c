/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: the Electrolyzer's puzzle board in a picture wider than 4:3.
 *
 * The board is a set of mobys seen by a camera framed for 4:3. Past its sides a wider picture is
 * black. While the board is shown, the sides are filled as the main menu's are (picture.c): the
 * 4:3 middle, enlarged to the window, blurred and darkened. The middle is drawn back over it.
 * Only the picture changes.
 */
#include "wide_board.h"

#include <stddef.h>
#include <stdint.h>

#include "game_protos.h"
#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "rac2.h"
/* hostgen renames a release's functions in the .c files only (moby_checks.h). */
#define RAC2_MOBY_TARGET_RECORD func_002AB1F0
#include "moby_checks.h"

/* The hero's camera in use (g_hero_state +0x1248) and the board's: the challenge controller
 * (class 2198) asks for camera 0x26 when Ratchet steps up and puts the old one back after. */
#define HERO_CAMERA (RAC2_g_heroPos - 0x80u + 0x1248u)
#define CAMERA_BOARD 0x26
#define CONTROLLER_CLASS 2198

/* The frame as drawn so far (a port picture id). */
#define BOARD_FRAME 0x52320010u

enum {
    /* The game's screen in pixels, the picture the board is framed in (assumed). */
    SCREEN_WIDTH = 512,
    SCREEN_HEIGHT = 448,
    /* The blur passes, and the blurred copy's brightness after them, of 0x80. */
    SIDE_PASSES = 4,
    SIDE_LIGHT = 0x48,
};

/* Whether a challenge controller shows its board: play (state 6), a miss (7), a win (8) and a reset
 * (10). The walk up (1 to 4) shows the level and the flight in (9) a full-width effect. */
static int board_shown(void) {
    /* Any camera but the board's means no board is up. */
    if (GREF(int, HERO_CAMERA) != CAMERA_BOARD) {
        return 0;
    }

    const gaddr base = GREF(gaddr, OPENRAC_DATA(RAC2_g_mobyTableBase));
    const gaddr end = GREF(gaddr, OPENRAC_DATA(RAC2_g_mobyTableEnd));

    /* A moby table that is not set up holds no controller. */
    if (!rac2_moby_slot(base) || end <= base) {
        return 0;
    }

    /* Each 0x100-byte moby record in the table. */
    for (gaddr m = base; m < end; m += 0x100u) {
        const uint8_t state = GREF(uint8_t, m + 0x20u);

        /* A challenge controller in one of the states above that show the board. */
        if (GREF(int16_t, m + 0xAAu) == CONTROLLER_CLASS && state >= 6 && state <= 10
            && state != 9) {
            return 1;
        }
    }

    return 0;
}

void rac2_wide_board_sides(void) {
    static const unsigned char* fix;

    /* The fix's switch is looked up once; the byte it points at follows the setting. */
    if (!fix) {
        fix = openrac_game_fix("fix_wide_electrolyzer");
    }

    const float wider = openrac_game_picture_wider();

    /* Only with the fix on, a window wider than 4:3, and the board up. */
    if (!*fix || wider <= 1.0f || !board_shown()) {
        return;
    }

    openrac_frame_snapshot(BOARD_FRAME);
    /* The 4:3 middle over the whole window: the frame enlarged `wider` times about its centre. */
    const float half_w = 0.5f * SCREEN_WIDTH * wider, half_h = 0.5f * SCREEN_HEIGHT * wider;

    const float enlarged[4] = {
        0.5f * SCREEN_WIDTH - half_w,
        0.5f * SCREEN_HEIGHT - half_h,
        0.5f * SCREEN_WIDTH + half_w,
        0.5f * SCREEN_HEIGHT + half_h,
    };
    openrac_frame_picture(
        BOARD_FRAME, enlarged, 0x80808080u, OPENRAC_BLEND_OPAQUE | OPENRAC_PICTURE_WHOLE
    );
    /* Blurred as the main menu's backdrop: three soft passes, then a last one that darkens it. */
    openrac_screen_effect blur = {0};

    blur.kind = OPENRAC_SCREEN_SOFTEN;
    blur.strength = 0x80u;
    blur.blur = 2;

    /* Four soft passes; only the last one darkens. */
    for (int pass = 0; pass < SIDE_PASSES; pass++) {
        const uint32_t light = pass == SIDE_PASSES - 1 ? SIDE_LIGHT : 0x80u;

        blur.tint = light | light << 8 | light << 16 | 0x80u << 24;
        openrac_frame_screen_effect(&blur);
    }
    /* The middle back as it was drawn: the frame again, pixel for pixel, cut to the picture. */
    const float side = 0.5f * SCREEN_WIDTH * (1.0f - 1.0f / wider);
    const float middle[4] = {side, 0.0f, SCREEN_WIDTH - side, SCREEN_HEIGHT};

    openrac_frame_scissor(middle);
    openrac_frame_picture(
        BOARD_FRAME, NULL, 0x80808080u, OPENRAC_BLEND_OPAQUE | OPENRAC_PICTURE_WHOLE
    );
    openrac_frame_scissor(NULL);
}
