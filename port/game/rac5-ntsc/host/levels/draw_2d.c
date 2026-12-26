/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Size Matters' 2D for the window: text, pictures, rectangles, lines and the particles that are in 2D pixels, as
 * quads of the window's 2D layer (openrac/ui_item.h). The game places each corner through a matrix, onto the chip's
 * coordinates; here they are taken back to pixels from the top left of the picture. */
#include <math.h>
#include <string.h>

#include "draw.h"
#include "game_protos.h"
#include "library.h"
#include "openrac/frame.h"

/* The originals (libraries.tsv). */
void game_UTIL_DrawTexturedRect__FssssffffUiUi__game(
    short x,
    short y,
    short width,
    short height,
    float s0,
    float t0,
    float s1,
    float t1,
    unsigned int colour,
    unsigned int depth
);
void game_UTIL_DrawFlatShadedRect__FssssUiUi__game(
    short x, short y, short width, short height, unsigned int colour, unsigned int depth
);
void game_UTIL_Draw2DLine__FP4VEC3UiUi__game(gaddr points, unsigned int colour, unsigned int depth);
void game_Draw2DLineStrip__FP4VEC3UiUi__game(gaddr points, unsigned int count, unsigned int colour);
void game_UTIL_Draw3DTexturedQuad__FP4VEC3P4VEC2T0T1T0T1T0T1Ui__game(
    gaddr place0,
    gaddr texel0,
    gaddr place1,
    gaddr texel1,
    gaddr place3,
    gaddr texel3,
    gaddr place2,
    gaddr texel2,
    unsigned int colour
);
void func_L01_00DED9B0__game(
    gaddr place0,
    gaddr texel0,
    gaddr place1,
    gaddr texel1,
    gaddr place3,
    gaddr texel3,
    gaddr place2,
    gaddr texel2,
    unsigned int colour
);

/* g_SYSTEM_BlendEnabled: whether what is drawn in 2D is blended. */
#define BLEND_ENABLED 0x01EF5701u
/* g_bTryAntialias: whether what is opaque there has smooth edges. */
#define SMOOTH_EDGES 0x01EF5CA0u

/* The chip's coordinates of the picture's top left: its middle is at 2048, 2048. */
#define ORIGIN_X (2048.0f - RAC5_SCREEN_WIDTH / 2.0f)
#define ORIGIN_Y (2048.0f - RAC5_SCREEN_HEIGHT / 2.0f)

/* A corner of a quad: its place on the screen and its depth there, its texel and its colour. */
typedef struct corner {
    float x, y, z;
    float u, v;
    uint32_t colour;
} corner;

/* How a quad covers what is there. */
enum {
    COVER_NOT, /* in a way that the window's 2D layer does not have */
    COVER_ALL,
    COVER_MIX, /* by its alpha */
    COVER_ADD  /* its light, times its alpha, goes on top */
};

/* ---- One quad ---- */

/* How the state covers. The blends that remain are those of the glow's passes. */
static int cover_of(int textured, int blended) {
    const openrac_material material = rac5_draw_material(&rac5_draw, textured, blended);
    const int by_alpha = material.weight == OPENRAC_MATERIAL_WEIGHT_SOURCE_ALPHA
                         && material.source_k == 1 && material.source_m == 0
                         && material.dest_m == 1;

    if (!blended
        || (material.source_k == 0 && material.dest_k == 0 && material.source_m == 1
            && material.dest_m == 0)) {
        return COVER_ALL;
    }

    if (by_alpha && material.dest_k == -1) {
        return COVER_MIX;
    }

    return by_alpha && material.dest_k == 0 ? COVER_ADD : COVER_NOT;
}

/* Twice the area of the triangle a, b, c, with its sign. */
static float area_of(const corner* a, const corner* b, const corner* c) {
    return (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
}

/* The chip has a pixel's middle at whole numbers, and the window half a pixel further: the texels go back by what
 * they change over half a pixel. */
static void centre_texels(openrac_game_ui_item* item, const corner c[4]) {
    const float area = area_of(&c[0], &c[1], &c[2]);

    if (area == 0.0f) {
        return;
    }

    const float x1 = c[1].x - c[0].x, y1 = c[1].y - c[0].y;
    const float x2 = c[2].x - c[0].x, y2 = c[2].y - c[0].y;
    const float u1 = c[1].u - c[0].u, u2 = c[2].u - c[0].u;
    const float v1 = c[1].v - c[0].v, v2 = c[2].v - c[0].v;
    const float u = 0.5f * (u1 * y2 - u2 * y1 + x1 * u2 - x2 * u1) / area;
    const float v = 0.5f * (v1 * y2 - v2 * y1 + x1 * v2 - x2 * v1) / area;

    for (int i = 0; i < 4; ++i) {
        item->u[i] -= u;
        item->v[i] -= v;
    }
}

/* The game stays inside its picture at the middle of every pixel. A larger window has pixels closer to the quad's
 * edge, whose texels are less than half a one outside: they stay in too, or a repeated picture would show its other
 * side there. */
static void keep_inside(float texel[4], float size) {
    float least = texel[0];
    float most = texel[0];

    for (int i = 1; i < 4; ++i) {
        least = fminf(least, texel[i]);
        most = fmaxf(most, texel[i]);
    }

    if (least <= -0.5f || most >= size + 0.5f) {
        return;
    }

    for (int i = 0; i < 4; ++i) {
        texel[i] = fminf(fmaxf(texel[i], 0.0f), size);
    }
}

/* Draws the quad of four corners in strip order with the state as it is. */
static void draw_quad(const corner c[4], int textured, int blended) {
    const int cover = cover_of(textured, blended);
    openrac_game_ui_item item;

    /* TODO: a picture without pixels is one that the game drew itself, for its glow and its shadows. */
    if (rac5_draw.target_width != RAC5_SCREEN_WIDTH || cover == COVER_NOT
        || (textured && rac5_draw.image.pixels == 0)
        || (area_of(&c[0], &c[1], &c[2]) == 0.0f && area_of(&c[1], &c[2], &c[3]) == 0.0f)) {
        return;
    }

    memset(&item, 0, sizeof(item));
    item.screen_width = RAC5_SCREEN_WIDTH;
    item.screen_height = RAC5_SCREEN_HEIGHT;
    item.flags = OPENRAC_UI_SHADED | (textured ? 0u : OPENRAC_UI_FLAT)
                 | (rac5_draw.clamp_u || rac5_draw.clamp_v ? 0u : OPENRAC_UI_REPEAT);

    if (cover == COVER_ADD) {
#ifdef OPENRAC_UI_ADD
        item.flags |= OPENRAC_UI_ADD;
#else
        /* A window without it leaves these out (../../DRAWING.md). */
        return;
#endif
    }

    for (int i = 0; i < 4; ++i) {
        item.x[i] = c[i].x;
        item.y[i] = c[i].y;
        item.u[i] = c[i].u;
        item.v[i] = c[i].v;
        item.rgba[i] = cover == COVER_ALL ? (c[i].colour & 0xFFFFFFu) | 0x80000000u : c[i].colour;
    }

    if (textured) {
        item.image = rac5_draw.image;
        centre_texels(&item, c);
        keep_inside(item.u, (float)item.image.width);
        keep_inside(item.v, (float)item.image.height);
    }

    /* The least depth passes the test only where nothing was drawn. */
    const int behind = rac5_draw.depth_test && rac5_draw.depth_compare == 2 && c[0].z <= 0.0f;

    rac5_draw_item(&item, behind);
}

/* A corner at 2D pixel `x`, `y`, as the game's matrix places it. */
static corner corner_at(float x, float y, float z) {
    float (*m)[4] = rac5_draw.screen;
    corner out = {0};

    out.x = m[0][0] * x + m[1][0] * y + m[2][0] * z + m[3][0] - ORIGIN_X;
    out.y = m[0][1] * x + m[1][1] * y + m[2][1] * z + m[3][1] - ORIGIN_Y;
    out.z = m[0][2] * x + m[1][2] * y + m[2][2] * z + m[3][2];

    return out;
}

/* The game's colours have 0xFF for the whole, a texture's and every alpha 0x80. */
static uint32_t textured_colour(uint32_t colour) {
    return colour >> 1 & 0x7F7F7F7Fu;
}

static uint32_t flat_colour(uint32_t colour) {
    return (colour >> 1 & 0x7F000000u) | (colour & 0xFFFFFFu);
}

/* ---- Rectangles ---- */

/* The corners of a rectangle in strip order, each with its texel. */
static void take_rect(
    corner c[4], int x, int y, int width, int height, const float texels[4], uint32_t depth
) {
    for (int i = 0; i < 4; ++i) {
        const int right = i & 1;
        const int lower = i >> 1;

        c[i] = corner_at(
            (float)(x + (right ? width : 0)), (float)(y + (lower ? height : 0)), (float)depth
        );
        c[i].u = texels[right ? 2 : 0];
        c[i].v = texels[lower ? 3 : 1];
    }
}

void rac5_draw_textured_rect(
    int x,
    int y,
    int width,
    int height,
    const float texels[4],
    uint32_t colour,
    uint32_t depth,
    int blended
) {
    corner c[4];

    take_rect(c, x, y, width, height, texels, depth);

    for (int i = 0; i < 4; ++i) {
        c[i].colour = textured_colour(colour);
    }

    draw_quad(c, 1, blended);
}

void rac5_draw_turned_rect(
    int x,
    int y,
    int width,
    int height,
    const float texels[4],
    float angle,
    const uint32_t colours[4],
    uint32_t depth,
    int blended
) {
    /* Half of each side, in whole pixels. */
    const float across = (float)(width >> 1);
    const float down = (float)(height >> 1);
    const float cosine = cosf(angle);
    const float sine = sinf(angle);
    corner c[4];

    for (int i = 0; i < 4; ++i) {
        const int right = i & 1;
        const int lower = i >> 1;
        const float from_x = right ? across : -across;
        const float from_y = lower ? down : -down;

        c[i] = corner_at(
            (float)x + across + (from_x * cosine - from_y * sine),
            (float)y + down + (from_y * cosine + from_x * sine),
            (float)depth
        );
        c[i].u = texels[right ? 2 : 0];
        c[i].v = texels[lower ? 3 : 1];
        c[i].colour = textured_colour(colours[i]);
    }

    draw_quad(c, 1, blended);
}

void rac5_draw_flat_rect(
    int x, int y, int width, int height, uint32_t colour, uint32_t depth, int blended
) {
    static const float no_texels[4];
    corner c[4];

    take_rect(c, x, y, width, height, no_texels, depth);

    for (int i = 0; i < 4; ++i) {
        c[i].colour = flat_colour(colour);
    }

    draw_quad(c, 0, blended);
}

/* ---- Strips and lines ---- */

/* Whether what begins with `colour` is blended. The chip smooths edges in place of blending, and the game asks for it
 * where the colour covers everything; the window has a way of its own for edges. */
static int is_blended(uint32_t colour, int smooth_edges) {
    return !smooth_edges || colour >> 24 != 0xFF;
}

void rac5_draw_run(
    gaddr points,
    gaddr colours,
    uint32_t bytes,
    uint32_t count,
    uint32_t colour,
    uint32_t depth,
    int smooth_edges
) {
    const int blended = is_blended(colours != 0 ? GREF(uint32_t, colours) : colour, smooth_edges);
    corner c[4];

    /* Each quad has two corners of the one before. */
    for (uint32_t i = 0; i + 2 < count; i += 2) {
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t at = i + k < count ? i + k : count - 1;
            const gaddr point = points + at * bytes;

            c[k] = corner_at(GREF(float, point), GREF(float, point + 4), (float)depth);
            c[k].colour = flat_colour(colours != 0 ? GREF(uint32_t, colours + at * bytes) : colour);
        }

        draw_quad(c, 0, blended);
    }
}

/* A line one pixel wide from the point at `from` to the one at `to`. */
static void draw_line(gaddr from, gaddr to, uint32_t colour, float depth, int blended) {
    const corner a = corner_at(GREF(float, from), GREF(float, from + 4), depth);
    const corner b = corner_at(GREF(float, to), GREF(float, to + 4), depth);
    const float length = hypotf(b.x - a.x, b.y - a.y);

    if (length == 0.0f) {
        return;
    }

    const float x = 0.5f * (b.y - a.y) / length;
    const float y = 0.5f * (a.x - b.x) / length;
    corner c[4] = {a, a, b, b};

    /* To both sides of it, around the pixels' middles. */
    for (int i = 0; i < 4; ++i) {
        c[i].x += 0.5f + (i & 1 ? x : -x);
        c[i].y += 0.5f + (i & 1 ? y : -y);
        c[i].colour = colour;
    }

    draw_quad(c, 0, blended);
}

/* ---- Particles in 2D ---- */

/* The corner of vertex `from`, whose numbers go to the chip as they are. */
static corner particle_corner(const rac5_particle_vertex* from) {
    corner out = corner_at(from->position[0], from->position[1], from->position[2]);

    out.u = from->uv[0];
    out.v = from->uv[1];

    for (int c = 0; c < 4; ++c) {
        out.colour |= ((uint32_t)(int32_t)from->colour[c] & 0xFFu) << (8 * c);
    }

    return out;
}

void rac5_draw_flat_particles(
    const rac5_particle_vertex* vertices,
    int count,
    int shape,
    int smooth,
    int textured,
    int blended
) {
    const int triangles = shape == RAC5_TRIANGLES ? count / 3 : count - 2;

    /* A triangle is a quad with its last corner twice. */
    for (int i = 0; i < triangles; ++i) {
        const int first = shape == RAC5_TRIANGLES ? i * 3 : shape == RAC5_FAN ? 0 : i;
        const int second = shape == RAC5_TRIANGLES ? first + 1 : i + 1;
        corner c[4] =
            {particle_corner(&vertices[first]),
             particle_corner(&vertices[second]),
             particle_corner(&vertices[second + 1])};

        /* A flat one has the colour of its last vertex. */
        if (!smooth) {
            c[0].colour = c[1].colour = c[2].colour;
        }

        c[3] = c[2];
        draw_quad(c, textured, blended);
    }
}

/* ---- A textured quad in the world ---- */

/* The corner of the point at `place`, seen through the game's three matrices. 0 when it is not before the camera. */
static int seen_corner(corner* out, gaddr place, gaddr texel) {
    float (*const matrices[4])[4] =
        {rac5_draw.world, rac5_draw.view, rac5_draw.projection, rac5_draw.screen};
    float at[4] = {GREF(float, place), GREF(float, place + 4), GREF(float, place + 8), 1.0f};

    for (int i = 0; i < 4; ++i) {
        float (*m)[4] = matrices[i];
        float next[4];

        for (int r = 0; r < 4; ++r) {
            next[r] = m[0][r] * at[0] + m[1][r] * at[1] + m[2][r] * at[2] + m[3][r] * at[3];
        }

        memcpy(at, next, sizeof(at));
    }

    if (at[3] <= 0.0f) {
        return 0;
    }

    memset(out, 0, sizeof(*out));
    out->x = at[0] / at[3] - ORIGIN_X;
    out->y = at[1] / at[3] - ORIGIN_Y;
    out->z = at[2] / at[3];
    out->u = GREF(float, texel) * (float)rac5_draw.image.width;
    out->v = GREF(float, texel + 4) * (float)rac5_draw.image.height;

    return 1;
}

/* UTIL_Draw3DTexturedQuad. The game covers the screen with it in the flights; as an item it has no depth.
 * TODO: one that is not straight before the camera needs a strip of the world, and the fog. */
static void draw_seen_quad(const gaddr places[4], const gaddr texels[4], uint32_t colour) {
    corner c[4];

    for (int i = 0; i < 4; ++i) {
        if (!seen_corner(&c[i], places[i], texels[i])) {
            return;
        }

        c[i].colour = flat_colour(colour);
    }

    draw_quad(c, 1, 1);
}

/* ---- The executable's functions ---- */

/* The game's vertex program for a textured quad in the world. */
#define PROGRAM_QUAD 3

void game_UTIL_DrawTexturedRect__FssssffffUiUi(
    short x,
    short y,
    short width,
    short height,
    float s0,
    float t0,
    float s1,
    float t1,
    unsigned int colour,
    unsigned int depth
) {
    if (rac5_draw_native()) {
        const float texels[4] = {s0, t0, s1, t1};

        game_SYSTEM_ActivateMicrocode__F13PS2_MICROCODE(RAC5_PROGRAM_2D);
        rac5_draw_textured_rect(
            x, y, width, height, texels, colour, depth, GREF(uint8_t, BLEND_ENABLED)
        );

        return;
    }

    game_UTIL_DrawTexturedRect__FssssffffUiUi__game(
        x, y, width, height, s0, t0, s1, t1, colour, depth
    );
}

void game_UTIL_DrawFlatShadedRect__FssssUiUi(
    short x, short y, short width, short height, unsigned int colour, unsigned int depth
) {
    if (rac5_draw_native()) {
        game_SYSTEM_ActivateMicrocode__F13PS2_MICROCODE(RAC5_PROGRAM_2D);
        rac5_draw_flat_rect(
            (uint16_t)x, (uint16_t)y, width, height, colour, depth, GREF(uint8_t, BLEND_ENABLED)
        );

        return;
    }

    game_UTIL_DrawFlatShadedRect__FssssUiUi__game(x, y, width, height, colour, depth);
}

void game_UTIL_Draw2DLine__FP4VEC3UiUi(gaddr points, unsigned int colour, unsigned int depth) {
    if (rac5_draw_native()) {
        game_dlib_displist_set_texture_state__FP13DLIB_DISPLISTiUlUlUlUl(
            GREF(gaddr, RAC5_CURRENT_LIST), 1, 0, 1, 0x44, 0x7F00000000u
        );
        game_SYSTEM_ActivateMicrocode__F13PS2_MICROCODE(RAC5_PROGRAM_2D);
        draw_line(
            points,
            points + (gaddr)sizeof(float[3]),
            flat_colour(colour),
            (float)depth,
            is_blended(colour, GREF(uint8_t, SMOOTH_EDGES))
        );

        return;
    }

    game_UTIL_Draw2DLine__FP4VEC3UiUi__game(points, colour, depth);
}

void game_Draw2DLineStrip__FP4VEC3UiUi(gaddr points, unsigned int count, unsigned int colour) {
    if (rac5_draw_native()) {
        const float nearest = 16777215.0f;

        game_SYSTEM_ActivateMicrocode__F13PS2_MICROCODE(RAC5_PROGRAM_2D);

        /* The game leaves out the last point. */
        for (unsigned int i = 0; i + 2 < count; ++i) {
            const gaddr from = points + i * (gaddr)sizeof(float[3]);

            draw_line(from, from + (gaddr)sizeof(float[3]), flat_colour(colour), nearest, 1);
        }

        return;
    }

    game_Draw2DLineStrip__FP4VEC3UiUi__game(points, count, colour);
}

void game_UTIL_Draw3DTexturedQuad__FP4VEC3P4VEC2T0T1T0T1T0T1Ui(
    gaddr place0,
    gaddr texel0,
    gaddr place1,
    gaddr texel1,
    gaddr place3,
    gaddr texel3,
    gaddr place2,
    gaddr texel2,
    unsigned int colour
) {
    if (rac5_draw_native()) {
        const gaddr places[4] = {place0, place1, place2, place3};
        const gaddr texels[4] = {texel0, texel1, texel2, texel3};

        game_SYSTEM_ActivateMicrocode__F13PS2_MICROCODE(PROGRAM_QUAD);
        draw_seen_quad(places, texels, colour);

        return;
    }

    game_UTIL_Draw3DTexturedQuad__FP4VEC3P4VEC2T0T1T0T1T0T1Ui__game(
        place0, texel0, place1, texel1, place3, texel3, place2, texel2, colour
    );
}

/* The level's copy (LEVEL_01:0x0A2630). */
void func_L01_00DED9B0(
    gaddr place0,
    gaddr texel0,
    gaddr place1,
    gaddr texel1,
    gaddr place3,
    gaddr texel3,
    gaddr place2,
    gaddr texel2,
    unsigned int colour
) {
    if (rac5_draw_native()) {
        const gaddr places[4] = {place0, place1, place2, place3};
        const gaddr texels[4] = {texel0, texel1, texel2, texel3};

        func_L01_00DED088(PROGRAM_QUAD);
        draw_seen_quad(places, texels, colour);

        return;
    }

    func_L01_00DED9B0__game(place0, texel0, place1, texel1, place3, texel3, place2, texel2, colour);
}
