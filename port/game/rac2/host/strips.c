/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando's world strips (the levels' water, sea sheets, glints and beams), recorded where the
 * game draws them (common/lib/strip_state.h, docs/port/FRAME_RECORDER.md 3.2). Two routines of the
 * game send strips to its strip program; each is wrapped here. Without a window the game's own runs.
 */
#include "strips.h"

#include <stdint.h>

#include "draw_owner.h"
#include "game/common/lib/effect_texture.h"
#include "game/common/lib/strip_state.h"
#include "game/common/lib/ui_state.h"
#include "game_protos.h"
#include "openrac/frame.h"
#include "rac2.h"

/* The effect textures' uploads this frame: their count and the records GetEffectTex writes
 * (render.c's). */
#define TEXTURE_UPLOADS RAC2_ADDR(0x001B15FCu)
#define TEXTURE_RECORDS RAC2_ADDR(0x001B9340u)

/* The lists of wide_view.c's runners that run before the world's mobys: 3 and 4 (func_0027CEE0 and
 * func_0027CF58, which render.c's MobyProc follows). */
#define LIST_BEFORE_MOBYS(list) ((list) == 3u || (list) == 4u)

int rac2_strip_image(uint64_t texture, openrac_game_ui_image* image) {
    uint32_t pixels = 0, palette = 0;

    /* The game's copy of the frame: the window's own picture. */
    if (openrac_effect_frame_copy(texture)) {
        return OPENRAC_STRIP_PICTURE;
    }

    /* The effect table has none of that name. */
    if (openrac_effect_texture(
            texture,
            GREF(int, OPENRAC_DATA(TEXTURE_UPLOADS)),
            OPENRAC_DATA(TEXTURE_RECORDS),
            &pixels,
            &palette
        )
        == 0) {
        return OPENRAC_STRIP_NO_IMAGE;
    }

    return openrac_strip_paletted_image(texture, pixels, palette, image);
}

/* VU1_addGSregister: a setting for what is drawn next. */
void func_002FC560(unsigned int name, unsigned long long word) {
    func_002FC560__game(name, word);
    openrac_ui_state_set(name, word);
}

/* font_queue_vu_state: the view the strip program fogs and cuts with. */
OPENRAC_SETTINGS_ROUTINE(RAC2_LIST_CURSOR, func_00280328, func_00280328__game, (void), ())

/* part_draw_glint_effect: one strip. */
void func_00281810(int count, int positions, int colours, gaddr coordinates, int flag) {
    const openrac_strip strip =
        {.count = count,
         .positions = (gaddr)positions,
         .colours = (gaddr)colours,
         .coordinates = coordinates,
         .cut = flag & 1,
         /* A level's water, whatever its blend. */
         .flags = LIST_BEFORE_MOBYS(rac2_draw_list) ? OPENRAC_STRIP_LIQUID : 0u,
         .image = rac2_strip_image};

    rac2_anchor();

    /* The window took it, or the game draws it. */
    if (!openrac_strip_draw(&strip)) {
        func_00281810__game(count, positions, colours, coordinates, flag);
    }
}

/* The strip program's entry that cuts what it draws; the other one is 0xC. */
#define CUTTING_ENTRY 0xE

/* ripple_emit_sub_block: a tile of a rippling liquid, two strips over the same vertices, which the
 * routine picks from its grid. It runs, and the strips are recorded from the packets it made. The
 * console shows the second one, which adds, under the first (measured in PCSX2). */
void func_L04_0032F994(int entry, int first) {
    rac2_anchor();
    const gaddr packet = GREF(gaddr, RAC2_LIST_CURSOR);

    func_L04_0032F994__game(entry, first);
    (void)openrac_strip_draw_sent(
        openrac_strip_next_packet(packet), packet, entry == CUTTING_ENTRY, rac2_strip_image
    );
    (void)openrac_strip_draw_sent(packet, packet, entry == CUTTING_ENTRY, rac2_strip_image);
}
