/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank: the menus' boxes and lines, the scaled text, the turned sprites, the ship HUDs'
 * shapes, the bolts' glints and the map's pictures, recorded as quads of the 2D layer
 * (docs/port/FRAME_RECORDER.md). Each routine's own C runs and appends its packet, and the packet's
 * corners and texel coordinates are read. Nothing is drawn from the packets themselves.
 */
#include "ui_rects.h"

#include <string.h>

#include "../../common/lib/ui_glints.h"
#include "../../common/lib/ui_quad.h"
#include "openrac/frame.h"
#include "rac1.h"

/* The list cursor the packets are appended through (g_render_packet_cursor). */
#define LIST_CURSOR OPENRAC_DATA(RAC1_ADDR(0x00161000u))

/* A box's or quad's depth and colour words sit at fixed places in its packet: bytes from the
 * packet's start. */
enum {
    BOX_BYTES = 0x40, /* a sprite, or a line: colour, then two corners */
    BOX_COLOUR = 0x28,
    BOX_CORNERS = 0x30,
    STRIP_COLOUR = 0x28, /* a flat strip: colour, then its corners */
    STRIP_CORNERS = 0x40,
    STRIP_BOX_BYTES = 0x60, /* one of four corners */
    QUAD_BYTES = 0x80, /* a textured strip: TEX0, PRIM, colour, then texel and corner four times */
    QUAD_TEXTURE = 0x20,
    QUAD_COLOUR = 0x30,
    QUAD_CORNERS = 0x38,
    CUT_QUAD_BYTES = 0x90, /* the same with a CLAMP before the colour, and one after the corners */
    CUT_QUAD_COLOUR = 0x38,
    CUT_QUAD_CORNERS = 0x40,
    PICTURE_BYTES = 0x60, /* a textured sprite: TEX0, PRIM, colour, then texel and corner twice */
    PICTURE_TEXTURE = 0x20,
    PICTURE_COLOUR = 0x30,
    PICTURE_CORNERS = 0x38
};

/* openrac_game_ui_rect::flags. */
enum {
    SPRITE = 2,
    CORNER_COLOURS = 4,
    FLAT = 8,
    CLAMPED = 16,
    OPAQUE = 128
};

/* CLAMP_1 with both directions clamped to the texture, and with both repeated. */
#define CLAMP_BOTH 5u
#define REPEAT_BOTH 0u
/* The middle of the chip's coordinates, in 16ths of a pixel. */
#define CENTRE 0x8000

/* Above 0 while other host C records what the routines here draw. */
static int g_boxes_off = 0;

void rac1_ui_rects_off(int off) {
    g_boxes_off += off ? 1 : -1;
}

/* Whether the routine that ran from cursor `before` appended a packet of `bytes` to record. */
static int appended(gaddr before, uint32_t bytes) {
    return g_boxes_off == 0 && GREF(gaddr, LIST_CURSOR) == before + bytes;
}

/* Gives corner `i` of `q` the position and depth of the XYZF2 word at `at`. */
static void corner(openrac_game_ui_rect* q, int i, gaddr at) {
    const uint64_t word = GREF(uint64_t, at);

    q->x[i] = (uint32_t)word & 0xFFFFu;
    q->y[i] = (uint32_t)(word >> 16) & 0xFFFFu;
    q->z = (uint32_t)(word >> 32) & 0xFFFFFFu;
}

/* Records the sprite box at `packet`. */
static void record_box(gaddr packet) {
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));
    corner(&q, 0, packet + BOX_CORNERS);
    corner(&q, 3, packet + BOX_CORNERS + 8u);
    q.x[1] = q.x[3], q.y[1] = q.y[0];
    q.x[2] = q.x[0], q.y[2] = q.y[3];
    q.rgba = GREF(uint32_t, packet + BOX_COLOUR);
    q.flags = SPRITE | FLAT;
    openrac_ui_record(&q, LIST_CURSOR);
}

/* Records the flat strip of `count` corners at `packet`, two triangles at a time. */
static void record_strip(gaddr packet, int count) {
    /* Each quad starts at the last edge of the one before it. */
    for (int first = 0; first + 2 < count; first += 2) {
        openrac_game_ui_rect q;

        memset(&q, 0, sizeof(q));

        /* A strip of an odd length ends on one triangle: its last corner stands twice. */
        for (int i = 0; i < 4; ++i) {
            const int at = first + i < count ? first + i : count - 1;

            corner(&q, i, packet + STRIP_CORNERS + 8u * (uint32_t)at);
        }

        q.rgba = GREF(uint32_t, packet + STRIP_COLOUR);
        q.flags = FLAT;
        openrac_ui_record(&q, LIST_CURSOR);
    }
}

/* Records the textured strip at `packet`, whose colour and first texel are at `colour` and
 * `corners`. */
static void record_quad(gaddr packet, uint32_t colour, uint32_t corners, uint32_t flags) {
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    /* Each corner's texel (UV), then its position. */
    for (int i = 0; i < 4; ++i) {
        const gaddr at = packet + corners + 16u * (uint32_t)i;
        const uint32_t texel = GREF(uint32_t, at);

        q.u[i] = texel & 0x3FFFu;
        q.v[i] = (texel >> 16) & 0x3FFFu;
        corner(&q, i, at + 8u);
    }

    q.rgba = GREF(uint32_t, packet + colour);
    q.tex0 = GREF(uint64_t, packet + QUAD_TEXTURE);
    q.flags = flags;
    q.clamp = CLAMP_BOTH;
    openrac_ui_record(&q, LIST_CURSOR);
}

/* append_screen_rect_packet: a box in colour `rgba`, in pixels, or in 16ths with `sixteenths`. */
void func_00201640(
    int x0, int y0, int x1, int y1, RAC1_TYPE_func_00201640_rgba rgba, int sixteenths
) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);

    func_00201640__game(x0, y0, x1, y1, rgba, sixteenths);

    /* The box went out. */
    if (appended(before, BOX_BYTES)) {
        record_box(before);
    }
}

/* draw_hud_rect_depth: the same box at depth `z`. */
void func_002017C8(
    int x0,
    int y0,
    int x1,
    int y1,
    RAC1_TYPE_func_002017C8_rgba rgba,
    RAC1_TYPE_func_002017C8_z z,
    int sixteenths
) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);

    func_002017C8__game(x0, y0, x1, y1, rgba, z, sixteenths);

    /* The box went out. */
    if (appended(before, BOX_BYTES)) {
        record_box(before);
    }
}

/* DrawRectOverlay: a box in colour `rgba`, in pixels, as a strip. */
void func_001F5650(int y0, int y1, int x0, int x1, unsigned long long rgba) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);

    func_001F5650__game(y0, y1, x0, x1, rgba);

    /* Unless other host C records it. */
    if (appended(before, STRIP_BOX_BYTES)) {
        record_strip(before, 4);
    }
}

/* append_subpixel_textured_screen_quad: DrawTexturedQuad with a place and size in fractions of a
 * pixel. */
void func_001F5988(
    float x,
    float y,
    float w,
    float h,
    int u,
    int v,
    int uw,
    int vh,
    RAC1_TYPE_func_001F5988_u64 rgba,
    RAC1_TYPE_func_001F5988_u64 tex
) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);

    func_001F5988__game(x, y, w, h, u, v, uw, vh, rgba, tex);

    /* The quad went out. */
    if (appended(before, QUAD_BYTES)) {
        record_quad(before, QUAD_COLOUR, QUAD_CORNERS, 0);
    }
}

/* emit_textured_rectangle: the same, clamped to its own texels (the scaled text). The window
 * clamps to the texture, as the packet's last word leaves it. */
void func_001F5BB8(
    float x,
    float y,
    float w,
    float h,
    int u,
    int v,
    int uw,
    int vh,
    unsigned long long rgba,
    unsigned long long tex
) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);

    func_001F5BB8__game(x, y, w, h, u, v, uw, vh, rgba, tex);

    /* A quad off the screen has no packet. */
    if (appended(before, CUT_QUAD_BYTES)) {
        record_quad(before, CUT_QUAD_COLOUR, CUT_QUAD_CORNERS, CLAMPED);
    }
}

/* append_rotated_sprite_quad: a sprite turned by `angle` about its pivot (the ships' sights, the
 * lens flare). */
void func_001F5E60(
    float x,
    float y,
    float w,
    float h,
    float angle,
    int tw,
    int th,
    long long tex,
    long long z,
    int rgba,
    unsigned char flip_u,
    unsigned char flip_v,
    float pivot_u,
    float pivot_v
) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);

    func_001F5E60__game(x, y, w, h, angle, tw, th, tex, z, rgba, flip_u, flip_v, pivot_u, pivot_v);

    /* The quad went out. */
    if (appended(before, QUAD_BYTES)) {
        record_quad(before, QUAD_COLOUR, QUAD_CORNERS, 0);
    }
}

/* append_billboard_batch: the bolts' glints, small sprites turned about a point of the world. */
void func_001F9478(void) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);

    func_001F9478__game();
    openrac_ui_glints_record(before, LIST_CURSOR);
}

/* draw_hud_rect: a line in colour `rgba`, in pixels, or in 16ths with `sixteenths` (the help's
 * pointers). */
void func_002014B8(
    int x0, int y0, int x1, int y1, RAC1_TYPE_func_002014B8_rgba rgba, int sixteenths
) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);
    openrac_game_ui_rect q;

    func_002014B8__game(x0, y0, x1, y1, rgba, sixteenths);
    memset(&q, 0, sizeof(q));
    corner(&q, 0, before + BOX_CORNERS);
    corner(&q, 1, before + BOX_CORNERS + 8u);
    openrac_ui_line(&q, (int)q.x[0], (int)q.y[0], (int)q.x[1], (int)q.y[1]);
    q.rgba = GREF(uint32_t, before + BOX_COLOUR);
    q.flags = FLAT;
    openrac_ui_record(&q, LIST_CURSOR);
}

/* draw_framebuffer_rect: a box of plain colour in a buffer of w x h pixels, whatever its depth (the
 * vendor's monitors). The game's C runs for the settings it leaves. */
void func_001FBAB8(int x0, int y0, int x1, int y1, int w, int h, unsigned int rgba) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);
    const int left = CENTRE - w * 8, top = CENTRE - h * 8;
    openrac_game_ui_rect q;

    func_001FBAB8__game(x0, y0, x1, y1, w, h, rgba);
    openrac_ui_state_sent(before, GREF(gaddr, LIST_CURSOR));

    memset(&q, 0, sizeof(q));
    openrac_ui_rect(&q, left + x0 * 16, top + y0 * 16, left + x1 * 16, top + y1 * 16, 0, 0, 0, 0);
    q.rgba = rgba;
    q.flags = SPRITE | FLAT | OPAQUE;
    openrac_ui_record(&q, LIST_CURSOR);
}

/* append_scaled_screen_triangle_strip: a flat shape of `count` corners, scaled (the ship HUDs'
 * pips). */
void func_L11_00311F98(
    gaddr corners, int count, float x, float y, unsigned int z, unsigned long long rgba, float scale
) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);

    func_L11_00311F98__game(corners, count, x, y, z, rgba, scale);
    record_strip(before, count);
}

/* emit_transformed_2d_vertex_packet: the same, turned by `angle` too (the ship HUDs' arrows). */
void func_L13_002B8FC0(
    gaddr corners,
    int count,
    float x,
    float y,
    unsigned int z,
    unsigned long long rgba,
    float scale,
    float angle
) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);

    func_L13_002B8FC0__game(corners, count, x, y, z, rgba, scale, angle);
    record_strip(before, count);
}

/* append_rotated_textured_screen_quad: a sprite turned by `angle` about (x, y) (the ship HUDs'
 * sights). */
void func_L11_003121C0(
    float x,
    float y,
    float w,
    float h,
    float angle,
    int tw,
    int th,
    long long tex,
    int z,
    int red,
    int green,
    int blue,
    int alpha
) {
    const gaddr before = GREF(gaddr, LIST_CURSOR);

    func_L11_003121C0__game(x, y, w, h, angle, tw, th, tex, z, red, green, blue, alpha);

    /* The quad went out. */
    if (appended(before, QUAD_BYTES)) {
        record_quad(before, QUAD_COLOUR, QUAD_CORNERS, 0);
    }
}

/* AppendDisplayListEntry: a textured quad with a colour for each corner, unshaded, its texture
 * clamped when `clamped`, else repeated (the Trespasser's rings). */
void func_L02_0020BF88(gaddr corners, gaddr texels, gaddr colours, long long tex, int clamped) {
    openrac_game_ui_rect q;

    func_L02_0020BF88__game(corners, texels, colours, tex, clamped);
    memset(&q, 0, sizeof(q));

    /* Each corner's place, texel and colour. */
    for (int i = 0; i < 4; ++i) {
        const uint32_t texel = GREF(uint32_t, texels + 4u * (uint32_t)i);

        corner(&q, i, corners + 8u * (uint32_t)i);
        q.u[i] = texel & 0x3FFFu;
        q.v[i] = (texel >> 16) & 0x3FFFu;
        q.corners[i] = GREF(uint32_t, colours + 4u * (uint32_t)i);
    }

    q.tex0 = (uint64_t)tex;
    q.flags = CORNER_COLOURS | CLAMPED;
    q.clamp = clamped ? CLAMP_BOTH : REPEAT_BOTH;
    openrac_ui_record(&q, LIST_CURSOR);
    openrac_ui_state_set(8, REPEAT_BOTH); /* the wrap the packet leaves behind it */
}

/* Whether the PICTURE_BYTES before cursor `end` are a sprite as draw_map_overlay writes it: a DMA
 * tag and its VIF code of five quadwords, the GIF tag and the registers it names, and PRIM. */
static int is_picture(gaddr end) {
    const gaddr packet = end - PICTURE_BYTES;

    return GREF(uint32_t, packet) == 0x10000005u && GREF(uint32_t, packet + 12u) == 0x50000005u
           && GREF(uint64_t, packet + 16u) == 0x7400000000008001ull
           && GREF(uint64_t, packet + 24u) == 0x5353106ull
           && GREF(uint64_t, packet + 40u) == 0x156ull;
}

/* Records the textured sprite at `packet`. */
static void record_picture(gaddr packet) {
    openrac_game_ui_rect q;

    int u[2], v[2];

    memset(&q, 0, sizeof(q));

    /* The first and the last corner: a texel (UV), then a position. */
    for (int i = 0; i < 2; ++i) {
        const gaddr at = packet + PICTURE_CORNERS + 16u * (uint32_t)i;
        const uint32_t texel = GREF(uint32_t, at);

        u[i] = (int)(texel & 0x3FFFu);
        v[i] = (int)((texel >> 16) & 0x3FFFu);
        corner(&q, i * 3, at + 8u);
    }

    openrac_ui_rect(&q, q.x[0], q.y[0], q.x[3], q.y[3], u[0], v[0], u[1], v[1]);
    q.rgba = GREF(uint32_t, packet + PICTURE_COLOUR);
    q.tex0 = GREF(uint64_t, packet + PICTURE_TEXTURE);
    q.flags = SPRITE;
    openrac_ui_record(&q, LIST_CURSOR);
}

/* VU1_addGSregister: a GS register set through the list. draw_map_overlay has no routine for its
 * two pictures: it writes each sprite into the list itself and sets a register right after. */
void func_00234C98(int name, long long value) {
    const gaddr end = GREF(gaddr, LIST_CURSOR);

    /* The sprite is recorded before the register is set. */
    if (openrac_frame_ram_cursor(end) != UINT32_MAX && is_picture(end)) {
        record_picture(end - PICTURE_BYTES);
    }

    func_00234C98__game(name, value);
    openrac_ui_state_set((uint32_t)name, (uint64_t)value);
}
