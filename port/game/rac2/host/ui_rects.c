/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Going Commando: the menus' lines and boxes, the ammo panels, the flights' sprites, the glows and
 * the small models (the menus' arrows, the races' markers), recorded as quads of the 2D layer
 * (docs/port/FRAME_RECORDER.md). The text and the HUD's sprites are in ui2d.c.
 */
#include <math.h>
#include <string.h>

#include "../../common/lib/ui_glints.h"
#include "../../common/lib/ui_quad.h"
#include "game_protos.h"
#include "rac2.h"
#include "ui_place.h"

/* openrac_game_ui_rect::flags. */
enum {
    SPRITE = 2,
    CORNER_COLOURS = 4,
    FLAT = 8,
    SHADED = 32,
    OPAQUE = 128
};

/* The depth of the 2D layer's quads. */
#define NEAREST 0xFFFFF0u
/* The middle of the chip's coordinates, in 16ths of a pixel. */
#define CENTRE 0x8000

/* The corners become 12.4 chip coordinates, rounded as the game does (func_00283CF0). */
void rac2_place_corners(
    openrac_game_ui_rect* q, const float px[4], const float py[4], const int us[4], const int vs[4]
) {
    /* Each corner's place and texel. */
    for (int i = 0; i < 4; ++i) {
        q->x[i] = (uint32_t)to_screen_x(func_00283CF0(px[i] * 16.0f)) & 0xFFFFu;
        q->y[i] = (uint32_t)to_screen_y(func_00283CF0(py[i] * 16.0f)) & 0xFFFFu;
        q->u[i] = (uint32_t)us[i];
        q->v[i] = (uint32_t)vs[i];
    }
}

/* The screen's coordinate of a line's or a box's `at`, in 16ths of a pixel when `sixteenths`, else
 * in pixels, which the game puts half a pixel further left and up. */
static int box_x(int at, int sixteenths) {
    return to_screen_x(sixteenths ? at : at * 16 - 8);
}

static int box_y(int at, int sixteenths) {
    return to_screen_y(sixteenths ? at : at * 16 - 8);
}

/* gfx_draw_screen_line: a line in colour `rgba`. */
void func_0028FAB8(int x0, int y0, int x1, int y1, int rgba, int sixteenths) {
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));
    openrac_ui_line(
        &q,
        box_x(x0, sixteenths),
        box_y(y0, sixteenths),
        box_x(x1, sixteenths),
        box_y(y1, sixteenths)
    );
    q.z = NEAREST;
    q.rgba = (uint32_t)rgba;
    q.flags = FLAT;

    /* Not taken: the game's own packet goes out. */
    if (!openrac_ui_record(&q, RAC2_LIST_CURSOR)) {
        func_0028FAB8__game(x0, y0, x1, y1, rgba, sixteenths);
    }
}

/* Records a box in colour `rgba` at depth `z`. 0 when it is not taken. */
static int record_box(int x0, int y0, int x1, int y1, uint32_t rgba, uint32_t z, int sixteenths) {
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));
    openrac_ui_rect(
        &q,
        box_x(x0, sixteenths),
        box_y(y0, sixteenths),
        box_x(x1, sixteenths),
        box_y(y1, sixteenths),
        0,
        0,
        0,
        0
    );
    q.z = z & 0xFFFFFFu;
    q.rgba = rgba;
    q.flags = SPRITE | FLAT;

    return openrac_ui_record(&q, RAC2_LIST_CURSOR);
}

/* AppendScreenRectPacket: a box in colour `rgba`. */
void func_0028FC48(int x0, int y0, int x1, int y1, unsigned long long rgba, int sixteenths) {
    /* Not taken: the game's own packet goes out. */
    if (!record_box(x0, y0, x1, y1, (uint32_t)rgba, NEAREST, sixteenths)) {
        func_0028FC48__game(x0, y0, x1, y1, rgba, sixteenths);
    }
}

/* gfx_draw_screen_rect_with_depth: the same at depth `z`. */
void func_0028FDD8(int x0, int y0, int x1, int y1, long long rgba, int z, int sixteenths) {
    /* Not taken: the game's own packet goes out. */
    if (!record_box(x0, y0, x1, y1, (uint32_t)rgba, (uint32_t)z, sixteenths)) {
        func_0028FDD8__game(x0, y0, x1, y1, rgba, z, sixteenths);
    }
}

/* DrawFramebufferRect: a box of plain colour in a buffer of w x h pixels, whatever its depth. The
 * game's C runs for the settings it leaves. */
void func_00285548(int x0, int y0, int x1, int y1, int w, int h, unsigned int rgba) {
    const gaddr before = GREF(gaddr, RAC2_LIST_CURSOR);
    const int left = CENTRE - w * 8, top = CENTRE - h * 8;
    openrac_game_ui_rect q;

    func_00285548__game(x0, y0, x1, y1, w, h, rgba);
    openrac_ui_state_sent(before, GREF(gaddr, RAC2_LIST_CURSOR));

    memset(&q, 0, sizeof(q));
    openrac_ui_rect(&q, left + x0 * 16, top + y0 * 16, left + x1 * 16, top + y1 * 16, 0, 0, 0, 0);
    q.rgba = rgba;
    q.flags = SPRITE | FLAT | OPAQUE;
    openrac_ui_record(&q, RAC2_LIST_CURSOR);
}

/* AppendSubpixelTexturedScreenQuad: DrawGlyphQuad (func_0027E018) with a place and size in
 * fractions of a pixel (the ship levels' HUD). */
void func_L05_003008C0(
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
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));
    openrac_ui_rect(
        &q,
        to_screen_x(func_00283CF0(x * 16.0f)),
        to_screen_y(func_00283CF0(y * 16.0f)),
        to_screen_x(func_00283CF0((x + w) * 16.0f)),
        to_screen_y(func_00283CF0((y + h) * 16.0f)),
        u * 16,
        v * 16,
        (u + uw) * 16,
        (v + vh) * 16
    );
    q.z = NEAREST;
    q.rgba = (uint32_t)rgba;
    q.tex0 = tex;

    /* Not taken: the game's own packet goes out. */
    if (!openrac_ui_record(&q, RAC2_LIST_CURSOR)) {
        func_L05_003008C0__game(x, y, w, h, u, v, uw, vh, rgba, tex);
    }
}

/* gfx_draw_rotated_screen_sprite: a sprite of a tw x th texture turned by `angle` about its first
 * corner's opposite, (x, y) (the ship levels' HUD). */
void func_L05_00444FD0(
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
    const float down_x = h * func_00283198(angle), down_y = h * func_00283180(angle);
    const float right_x = w * func_00283180(angle), right_y = -w * func_00283198(angle);
    const float px[4] = {x + down_x - right_x, x + down_x, x - right_x, x};
    const float py[4] = {y + down_y - right_y, y + down_y, y - right_y, y};
    const int us[4] = {0x10, tw * 16, 0, tw * 16}, vs[4] = {0x10, 0, th * 16, th * 16};
    openrac_game_ui_rect q;

    memset(&q, 0, sizeof(q));

    rac2_place_corners(&q, px, py, us, vs);

    q.z = (uint32_t)z & 0xFFFFFFu;
    q.rgba = ((uint32_t)red & 0xFFu) | ((uint32_t)green & 0xFFu) << 8
             | ((uint32_t)blue & 0xFFu) << 16 | ((uint32_t)alpha & 0xFFu) << 24;
    q.tex0 = (uint64_t)tex;

    /* Not taken: the game's own packet goes out. */
    if (!openrac_ui_record(&q, RAC2_LIST_CURSOR)) {
        func_L05_00444FD0__game(x, y, w, h, angle, tw, th, tex, z, red, green, blue, alpha);
    }
}

/* DrawGlowSprites: the glows of the world, up to 16 turned sprites. */
void func_002824B8(void) {
    const gaddr before = GREF(gaddr, RAC2_LIST_CURSOR);

    func_002824B8__game();
    openrac_ui_glints_record(before, RAC2_LIST_CURSOR);
}

/* A small model's quad in its packet (DrawNativeQuads), in bytes from the packet's start. */
enum {
    HEAD_BYTES = 0x10, /* the call of the settings, before the quads */
    QUAD_BYTES = 0x90,
    QUAD_TEXTURE = 0x20,
    QUAD_CORNERS = 0x30, /* a corner's colour, its two texture coordinates, its place */
    CORNER_BYTES = 24
};

/* The texel, in 16ths, `st` across a texture of `size` texels, moved `copies` whole textures. */
static uint32_t texel(float st, float copies, uint32_t size) {
    return (uint32_t)lroundf((st + copies) * (float)size * 16.0f);
}

/* Records the quad of a small model whose packet is at `packet`. */
static void record_model_quad(gaddr packet) {
    const uint64_t tex0 = GREF(uint64_t, packet + QUAD_TEXTURE);
    const uint32_t width = 1u << (uint32_t)(tex0 >> 26 & 15u);
    const uint32_t height = 1u << (uint32_t)(tex0 >> 30 & 15u);
    openrac_game_ui_rect q;
    float s_copies = 0.0f, t_copies = 0.0f;

    memset(&q, 0, sizeof(q));

    /* A quad left of or above its texture samples the copy there: moved on by whole textures. */
    for (gaddr i = 0; i < 4; ++i) {
        const gaddr at = packet + QUAD_CORNERS + CORNER_BYTES * i;

        s_copies = fmaxf(s_copies, -floorf(GREF(float, at + 8u)));
        t_copies = fmaxf(t_copies, -floorf(GREF(float, at + 12u)));
    }

    /* Each corner's colour, texel and place. */
    for (gaddr i = 0; i < 4; ++i) {
        const gaddr at = packet + QUAD_CORNERS + CORNER_BYTES * i;
        const uint32_t place = GREF(uint32_t, at + 16u);

        q.corners[i] = GREF(uint32_t, at);
        q.u[i] = texel(GREF(float, at + 8u), s_copies, width);
        q.v[i] = texel(GREF(float, at + 12u), t_copies, height);
        q.x[i] = place & 0xFFFFu;
        q.y[i] = place >> 16;
    }

    q.z = GREF(uint32_t, packet + QUAD_CORNERS + 20u) & 0xFFFFFFu;
    q.tex0 = tex0;
    q.flags = CORNER_COLOURS | SHADED;
    openrac_ui_record(&q, RAC2_LIST_CURSOR);
}

/* DrawNativeQuads: a small model of shaded quads at (x, y), moved by `transform` (the menus' scroll
 * arrows, the races' markers). Its corners are worked out by the game's C and read back. */
void func_00300AA8(gaddr object, float x, float y, int rgba, float frame, gaddr transform) {
    const gaddr before = GREF(gaddr, RAC2_LIST_CURSOR);

    func_00300AA8__game(object, x, y, rgba, frame, transform);
    const gaddr end = GREF(gaddr, RAC2_LIST_CURSOR);

    openrac_ui_state_sent(before, end);

    /* Every quad after the settings. */
    for (gaddr packet = before + HEAD_BYTES; packet + QUAD_BYTES <= end; packet += QUAD_BYTES) {
        record_model_quad(packet);
    }
}
