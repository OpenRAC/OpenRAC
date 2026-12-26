/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal: the free-look camera (first person and lock-strafe) turned by the mouse, and the
 * places the keyboard and mouse reads (mouse_cameras.h).
 *
 * fps_cam_update (Veldin's func_L01_00413138, every single-player level's copy) turns the free-look
 * camera by the right stick: it eases its yaw (+0x40) and pitch (+0x60) by speeds, clamps the
 * pitch to +0xB4 / +0xB8 and builds the view from them (seen in game code). The wrap hands the
 * state to the keyboard and mouse's hook first, which turns those angles by the mouse, so the game
 * builds the view from them that same tick. The multiplayer maps' camera steer (mp_fixes.c) has
 * the same state and goes to the same hook.
 */
#include <stddef.h>
#include <stdint.h>

#include "exec.h"
#include "game_protos.h"
#include "mouse_cameras.h"
#include "mp_bot.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac3_version.h"
#include "ui_adapter.h"

/* The first and last single-player levels; the multiplayer maps come after (seen in game code). */
#define FIRST_LEVEL 1
#define LAST_LEVEL 38

static openrac_rac3_fps_mouse_fn s_fps_mouse; /* the mouse's turn (mouse_cameras.h) */

void openrac_rac3_set_fps_mouse(openrac_rac3_fps_mouse_fn fn) {
    s_fps_mouse = fn;
}

/* Wraps fps_cam_update: the mouse's hook turns the camera's angles, then the game's update. */
void func_L01_00413138(gaddr fps, gaddr pad, gaddr pos, gaddr target, gaddr up, int idx, float dt) {
    /* A hook set: the mouse's turn goes in before the game builds the view. */
    if (s_fps_mouse != NULL) {
        s_fps_mouse(fps, 0);
    }

    func_L01_00413138__game(fps, pad, pos, target, up, idx, dt);
}

int openrac_rac3_mp_steer(uint32_t body, int mode) {
    /* A bot looks where it wants, and has no mouse. */
    if (mp_bot_steer(body)) {
        return 1;
    }

    /* Third person orbits the player, the other modes look as first person does. */
    return s_fps_mouse != NULL ? s_fps_mouse(body, mode == 0) : 0;
}

int openrac_rac3_kbm_multiplayer(void) {
    return rac3_exec_program() == RAC3_EXEC_MULTIPLAYER;
}

void openrac_rac3_kbm_places_of(openrac_rac3_kbm_places* out) {
    /* The hero's block (D_001A4BE0), the first Quick Select ring (quick_select_rings, D_001D4C60)
     * and the cheats' byte the picture's mirror reads (D_001D5477; seen in game code:
     * func_003861F0 flips the view's side row while it is set). */
    out->hero = RAC3_ADDR(0x001A4BE0u);
    out->quick_select = RAC3_ADDR(0x001D4C60u);
    out->mirror = RAC3_ADDR(0x001D5477u);
}

uint32_t openrac_rac3_kbm_fonts(void) {
    return rac3_ui_font_table();
}

int openrac_rac3_equip(int item) {
    const int level = openrac_game_loaded_overlay();

    /* Only a single-player level carries hero_item_request. */
    if (level < FIRST_LEVEL || level > LAST_LEVEL) {
        return 0;
    }

    /* hero_item_request (func_L01_0044CD60): what the vendor and a pickup call (seen in game code). */
    return func_L01_0044CD60(item);
}
