/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The draw callbacks' quads (world_quad.h). A record (seen in game code: draw_geometry_quad): four
 * corners of four floats, four colour words, four pairs of texture coordinates, then the wrap, the
 * texture, the filter and the blend. The routine puts the corners through the matrix, a row vector
 * times it, and sends the quad as the strip 0 1 2, 1 2 3.
 */
#include "world_quad.h"

#include <string.h>

/* Where a record's fields are. */
enum {
    COLOURS = 0x40,
    COORDINATES = 0x50,
    WRAP = 0x70,
    TEXTURE = 0x78,
    FILTER = 0x80,
    BLEND = 0x88
};

/* The four corners of `quad` through the matrix at `matrix`. */
static void transform(openrac_game_quad* quad, gaddr matrix) {
    float m[16];

    memcpy(m, G(matrix), sizeof m);

    /* Each corner. */
    for (int k = 0; k < 4; ++k) {
        const float x = quad->corner[k][0], y = quad->corner[k][1], z = quad->corner[k][2],
                    w = quad->corner[k][3];

        /* Each of its components. */
        for (int i = 0; i < 4; ++i) {
            quad->corner[k][i] = x * m[i] + y * m[4 + i] + z * m[8 + i] + w * m[12 + i];
        }
    }
}

void openrac_world_quad_read(openrac_world_quad* quad, gaddr record, gaddr matrix) {
    const uint8_t* r = G(record);

    memset(quad, 0, sizeof *quad);
    memcpy(quad->quad.corner, r, sizeof quad->quad.corner);
    memcpy(quad->quad.rgba, r + COLOURS, sizeof quad->quad.rgba);
    memcpy(quad->quad.st, r + COORDINATES, sizeof quad->quad.st);

    /* A matrix moves the corners first. */
    if (matrix != 0) {
        transform(&quad->quad, matrix);
    }

    quad->settings = openrac_strip_state_now();
    memcpy(&quad->settings.clamp, r + WRAP, 8);
    memcpy(&quad->settings.texture, r + TEXTURE, 8);
    memcpy(&quad->settings.filter, r + FILTER, 8);
    memcpy(&quad->settings.blend, r + BLEND, 8);
}

/* Whether `material` leaves the colours of the picture as they are: a mask, which only gives the
 * picture its alpha for what is drawn next. */
static int mask(const openrac_material* material) {
    return material->source_k == 0 && material->source_m == 0 && material->dest_k == 0
           && material->dest_m == 1;
}

void openrac_world_quad_draw(openrac_world_quad* quad, int found) {
    openrac_game_quad* out = &quad->quad;

    /* A setting the window has no form for: no quad of the games has one. */
    if (!openrac_strip_material(&quad->settings, &out->material)) {
        return;
    }

    /* The window draws the quads after the world they stand in, so the world hides them whatever
     * their depth test. */
    if (!mask(&out->material)) {
        out->material.depth_test = OPENRAC_MATERIAL_DEPTH_NEARER_OR_EQUAL;
    }

    /* The game set no tests: every pixel, no depth. */
    if (quad->settings.tests == 0) {
        out->material.flags &= ~OPENRAC_MATERIAL_DEPTH_WRITE;
    }

    out->flags = found == OPENRAC_STRIP_IMAGE     ? OPENRAC_QUAD_IMAGE
                 : found == OPENRAC_STRIP_PICTURE ? OPENRAC_QUAD_FRAME_COPY
                                                  : 0u;
    out->texture = quad->settings.texture;
    openrac_game_effect_quad(out);
}
