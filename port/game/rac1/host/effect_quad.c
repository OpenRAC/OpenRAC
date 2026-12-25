/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Ratchet & Clank: the draw callbacks' textured quads, handed to the window to draw in the world
 * (common/lib/world_quad.h).
 */
#include "../../common/lib/effect_texture.h"
#include "../../common/lib/world_quad.h"
#include "openrac/game_host.h"
#include "rac1.h"
#include "strips.h"

/* The id of the next quad, counting up, for a draw whose quads must follow their moby between
 * ticks (openrac_game_quad::id); 0 for none. */
uint32_t rac1_effect_quad_id;

/* The moby whose draw callback runs, which owns the quads it draws; 0 for none. */
uint32_t rac1_effect_quad_owner;

/* Set while the enhanced ocean replaces Pokitaru's, so its quads are not drawn twice; the game's
 * thread only. */
static int skip_ocean_quad;

/* Leaves the ocean's quads out (`skip` 1) or draws them again (0); water_surfaces.c calls it. */
void openrac_skip_ocean_quad(int skip) {
    skip_ocean_quad = skip;
}

uint32_t rac1_effect_texture(uint64_t tex0, uint32_t* pixels, uint32_t* clut) {
    return openrac_effect_texture(
        tex0,
        GREF(int, OPENRAC_DATA(RAC1_ADDR(0x0015F558u))),
        OPENRAC_DATA(RAC1_ADDR(0x0018D140u)),
        pixels,
        clut
    );
}

/*
 * The draw callbacks' quad routine (ReRAC's FastDrawQuadReal): a0 a quad record (world_quad.c), a1,
 * when set, a matrix its corners go through first. The game projects the quad with its camera; the
 * window draws it in the world.
 */
void func_001F7EF8(gaddr a0, int a1, int a2) {
#ifdef RAC1_QUAD_ENTRY
    /* Renderer tests: the call as the game made it, for the PS2 model to run (list_stream). */
    if (openrac_game_list_armed()) {
        /* Its matrix is at a1, or at a0 when a1 is 0 (seen in game code: FUN_001f7d30). */
        const unsigned matrix = (unsigned)(a1 != 0 ? a1 : a0);
        const unsigned globals[] = {RAC1_QUAD_GLOBALS};

        unsigned ranges[6 + sizeof(globals) / sizeof(globals[0]) / 2 * 3];
        int n = 0;

        /* The quad's record (0x90 bytes) and its matrix (4 x 4 floats) (seen in game code). */
        ranges[n++] = (unsigned)a0, ranges[n++] = (unsigned)a0, ranges[n++] = 0x90u;
        ranges[n++] = matrix, ranges[n++] = matrix, ranges[n++] = 0x40u;

        /* A level's copy of the routine reads its own copy of the globals. */
        for (unsigned i = 0; i + 1 < sizeof(globals) / sizeof(globals[0]); i += 2) {
            ranges[n++] = globals[i];
            ranges[n++] = OPENRAC_DATA(globals[i]);
            ranges[n++] = globals[i + 1];
        }

        const openrac_game_list_routine call = {
            RAC1_QUAD_ENTRY,
            (unsigned)a0,
            (unsigned)a1,
            (unsigned)a2,
            RAC1_QUAD_GP,
            RAC1_QUAD_LIST_POINTER,
            OPENRAC_DATA(RAC1_QUAD_LIST_POINTER),
        };
        openrac_game_list_call(&call, ranges, n / 3);
    }
#endif
    /* The enhanced ocean draws this quad itself. */
    if (skip_ocean_quad) {
        return;
    }

    (void)a2;
    openrac_world_quad quad;

    openrac_world_quad_read(&quad, a0, (gaddr)a1);
    /* The window draws every pixel of these quads and writes no depth, whatever the game's tests. */
    quad.settings.tests = 0;
    quad.quad.owner = rac1_effect_quad_owner;
    quad.quad.id = rac1_effect_quad_id != 0 ? rac1_effect_quad_id++ : 0;
    openrac_world_quad_draw(&quad, rac1_strip_image(quad.settings.texture, &quad.quad.image));
}

/* PAL 001FD1D8 and executable 001F7EF8 read the same 0x90-byte
 * record and optional matrix. Camera projection and clipping are performed
 * by the native effect renderer for both entry points. 001FD1D8 is a hook point
 * (rac1.fx.world_quad.draw, libraries.tsv): hostgen's hooks.c writes func_L00_001FD1D8,
 * which calls a mod's replacement or this, the original. */
void func_L00_001FD1D8__game(gaddr a0, gaddr a1, int a2) {
    func_001F7EF8(a0, (int)a1, a2);
}
