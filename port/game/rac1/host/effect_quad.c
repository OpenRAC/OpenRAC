/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Ratchet & Clank: the draw callbacks' textured quads, handed to the window to draw in the world
 * (openrac_game_effect_quad) instead of the game's projected GS strips.
 */
#include "../../common/lib/effect_texture.h"
#include "openrac/game_host.h"
/* Not rac1.h: the test (port/tests/effect_quad_test.c) builds this file without a translation. */
#include <string.h>

#include "rac1_version.h"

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

/* Finds the pixels and palette of the effect texture `tex0` names, from the game's effect table. */
static uint32_t effect_texture_source(uint64_t tex0, uint32_t* pixels, uint32_t* clut) {
    return openrac_effect_texture(
        tex0,
        GREF(int, OPENRAC_DATA(RAC1_ADDR(0x0015F558u))),
        OPENRAC_DATA(RAC1_ADDR(0x0018D140u)),
        pixels,
        clut
    );
}

/*
 * The draw callbacks' quad routine (ReRAC's FastDrawQuadReal): a0 a quad record, four corners
 * (+0x00, x y z w each), four RGBA words (+0x40), four ST pairs (+0x50), then CLAMP_1, TEX0_1,
 * TEX1_1 and ALPHA_1 (+0x70, +0x78, +0x80, +0x88; the GIF packet's register list); a1, when set,
 * a matrix the corners go through first (rows at +0x00..+0x30: x * row0 + y * row1 + z * row2 +
 * w * row3). The game projects the quad with its camera and sends it to the GS as a strip; the
 * window draws it in the world (openrac_game_effect_quad).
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
    const uint8_t* r = G(a0);
    openrac_game_quad q;

    memcpy(q.corner, r, sizeof(q.corner));

    /* A matrix given moves the corners first. */
    if (a1 != 0) {
        float m[16];

        memcpy(m, G((gaddr)a1), sizeof(m));

        /* Each corner through the matrix. */
        for (int k = 0; k < 4; ++k) {
            const float x = q.corner[k][0], y = q.corner[k][1], z = q.corner[k][2],
                        w = q.corner[k][3];

            /* x, y, z and w of the corner: a row vector times the matrix. */
            for (int i = 0; i < 4; ++i) {
                q.corner[k][i] = x * m[i] + y * m[4 + i] + z * m[8 + i] + w * m[12 + i];
            }
        }
    }

    memcpy(q.rgba, r + 0x40, sizeof(q.rgba));
    memcpy(q.st, r + 0x50, sizeof(q.st));
    memcpy(&q.clamp, r + 0x70, 8);
    memcpy(&q.tex0, r + 0x78, 8);
    memcpy(&q.tex1, r + 0x80, 8);
    memcpy(&q.alpha, r + 0x88, 8);
    q.pixels = 0;
    q.clut = 0;
    q.owner = rac1_effect_quad_owner;
    q.id = rac1_effect_quad_id != 0 ? rac1_effect_quad_id++ : 0;
    q.parent = 0;
    q.attachment = 0;
    q.source = effect_texture_source(q.tex0, &q.pixels, &q.clut);
    openrac_game_effect_quad(&q);
}

/* PAL 001FD1D8 and executable 001F7EF8 read the same 0x90-byte
 * record and optional matrix. Camera projection and clipping are performed
 * by the native effect renderer for both entry points. 001FD1D8 is a hook point
 * (rac1.fx.world_quad.draw, libraries.tsv): hostgen's hooks.c writes func_L00_001FD1D8,
 * which calls a mod's replacement or this, the original. */
void func_L00_001FD1D8__game(gaddr a0, gaddr a1, int a2) {
    func_001F7EF8(a0, (int)a1, a2);
}
