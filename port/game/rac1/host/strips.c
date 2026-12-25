/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/*
 * Ratchet & Clank's world strips (seas, liquids, ice, glints, beams), recorded where the game draws
 * them (common/lib/strip_state.h, docs/port/FRAME_RECORDER.md 3.2). Four routines of the game send
 * strips to its strip program; each is wrapped here. Without a window the game's own runs.
 */
#include "strips.h"

#include "../../common/lib/strip_state.h"
#include "../../common/lib/ui_state.h"
#include "openrac/frame.h"
#include "rac1.h"

/* The list cursor the routines send through (g_render_packet_cursor). */
#define LIST_CURSOR OPENRAC_DATA(RAC1_ADDR(0x00161000u))

int rac1_strip_image(uint64_t texture, openrac_game_ui_image* image) {
    uint32_t pixels = 0, palette = 0;

    /* The game mixes a few in its memory each time it draws with them. */
    if (openrac_strip_sent_image(texture, image) == OPENRAC_STRIP_IMAGE) {
        return OPENRAC_STRIP_IMAGE;
    }

    /* The effect table has none of that name. */
    if (rac1_effect_texture(texture, &pixels, &palette) == 0) {
        return OPENRAC_STRIP_NO_IMAGE;
    }

    return openrac_strip_paletted_image(texture, pixels, palette, image);
}

/* The strips drawn next go at the list's cursor, with what the game sent up to there. */
static void at_cursor(void) {
    openrac_ui_state_catch_up(GREF(gaddr, LIST_CURSOR));
    openrac_frame_anchor_at(LIST_CURSOR);
}

/* draw_env_overlay_mesh: one strip. */
void func_L00_001FDE48(int count, gaddr vertices, gaddr colours, gaddr uv, int mode) {
    /* A second pass over an enhanced pool. */
    if (rac1_water_strip_left_out()) {
        return;
    }

    const openrac_strip strip =
        {.count = count,
         .positions = vertices,
         .colours = colours,
         .coordinates = uv,
         .cut = mode & 1,
         .image = rac1_strip_image};

    at_cursor();

    /* The window took it, or the game draws it. */
    if (!openrac_strip_draw(&strip)) {
        func_L00_001FDE48__game(count, vertices, colours, uv, mode);
    }
}

/* emit_textured_strip_packet: two layers over the same vertices. */
void func_L01_0021F9C8(int count, gaddr vertices, gaddr colours, gaddr uv, gaddr uv2, int mode) {
    openrac_strip strip =
        {.count = count,
         .positions = vertices,
         .colours = colours,
         .coordinates = uv,
         .cut = mode & 1,
         .image = rac1_strip_image};

    at_cursor();
    const int first = openrac_strip_draw(&strip);

    strip.layer = 1;
    strip.coordinates = uv2;

    /* The window took both, or the game draws them. */
    if (!first || !openrac_strip_draw(&strip)) {
        func_L01_0021F9C8__game(count, vertices, colours, uv, uv2, mode);
    }
}

/* The strip program's entry that cuts what it draws; the other one is 0xC. */
#define CUTTING_ENTRY 0xEu

/* ripple_emit_sub_block: a tile of a rippling liquid, two strips over the same vertices, which the
 * routine picks from its grid. It runs, and the strips are recorded from the packets it made. */
void func_L01_00263338(unsigned int entry, int first) {
    at_cursor();
    const gaddr packet = GREF(gaddr, LIST_CURSOR);

    func_L01_00263338__game(entry, first);
    (void)openrac_strip_draw_sent(packet, packet, entry == CUTTING_ENTRY, rac1_strip_image);
    (void)openrac_strip_draw_sent(
        openrac_strip_next_packet(packet), packet, entry == CUTTING_ENTRY, rac1_strip_image
    );
}

/* blarg_draw_strand_strip: four strips, made in the routine as the ripples' are. */
void func_L06_00216B38(gaddr settings, gaddr matrix) {
    enum {
        STRIPS = 4
    };

    at_cursor();
    gaddr packet = GREF(gaddr, LIST_CURSOR);

    func_L06_00216B38__game(settings, matrix);

    /* The routine's four packets, in order. */
    for (int i = 0; i < STRIPS; ++i) {
        (void)openrac_strip_draw_sent(packet, packet, 1, rac1_strip_image);
        packet = openrac_strip_next_packet(packet);
    }
}

/* Runs `call`, which sends the strips' settings itself: they are taken as its strips are drawn, and
 * after it until another such routine runs. */
#define FOLLOWED(call)                                                                             \
    do {                                                                                           \
        openrac_ui_state_follow(GREF(gaddr, LIST_CURSOR));                                         \
        call;                                                                                      \
        openrac_ui_state_followed(GREF(gaddr, LIST_CURSOR));                                       \
    } while (0)

/* queue_strip_vu_state: the strip program and its view, before a group of strips. The group's settings
 * may come after it. */
void func_001F7868(void) {
    FOLLOWED(func_001F7868__game());
}

/* build_interpolated_dma_packet: a liquid grid's view, settings and picture. */
void func_L02_002A52D0(gaddr grid) {
    FOLLOWED(func_L02_002A52D0__game(grid));
}

/* restore_view_after_textured_grid: the fog's colour as it was. */
void func_L02_002A58C0(void) {
    FOLLOWED(func_L02_002A58C0__game());
}

/* render_water_grids: the rippling pools. */
void func_L01_002BA380(gaddr water, int count) {
    FOLLOWED(func_L01_002BA380__game(water, count));
}

/* draw_level09_scrolling_textured_strips. */
void func_L09_0021E770(RAC1_TYPE_gaspar_strips_params) {
    FOLLOWED(func_L09_0021E770__game(RAC1_TYPE_gaspar_strips_args));
}

/* build_packet_and_draw_scaled_entries: surfaces with the liquid grid's picture. */
void func_L09_002C2B08(gaddr settings, gaddr list, int count) {
    FOLLOWED(func_L09_002C2B08__game(settings, list, count));
}
