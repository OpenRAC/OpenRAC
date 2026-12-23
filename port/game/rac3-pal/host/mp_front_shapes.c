/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The menus' own shapes for the online front end: the title's plate, the commands' plate, the side
 * brackets with their lit traces and the panels of popups, read from the archive the lobby loaded.
 *
 * An archive lists its shapes by number (seen in game code: func_003ABDD8). A shape (func_003AA3C8
 * draws one) has corners that each follow a bone, quads of four corners and at most one texture for
 * these. Its bones move over a few poses (func_003A9DB0): that is how the game fits the title's
 * plate to the title and a panel to its height. The bones here only ever move, never turn.
 *
 * LOADING stands in the same frame while the map is read over the archive. The frame's shapes are
 * kept for it when the lobby first draws them. */
#include <string.h>

#include "mp_front.h"
#include "openrac/guest.h"
#include "openrac/mp_front.h"

/* The archive. */
#define ARCHIVE_COUNT 0x18u
#define ARCHIVE_ENTRIES 0x1Cu
#define ARCHIVE_MOST 1024u

/* A shape. */
#define SHAPE_CORNERS 0x0u
#define SHAPE_QUADS 0x2u
#define SHAPE_BONES 0x4u
#define SHAPE_TEXTURES 0x6u
#define SHAPE_POSES 0x8u
#define SHAPE_POSE_BYTES 0xAu
#define SHAPE_SCALE 0xCu
#define SHAPE_CORNER_LIST 0x10u
#define SHAPE_QUAD_LIST 0x14u
#define SHAPE_TEXTURE_LIST 0x18u
#define SHAPE_TEXTURE_DATA 0x1Cu
#define SHAPE_POSE_LIST 0x20u
#define SHAPE_PACKED 0x24u /* its corners are a word each */

/* A bone in a pose. */
#define BONE_BYTES 0x18u
#define BONE_X 0x10u
#define BONE_Y 0x14u
#define BONE_PARENT 0x16u
#define BONES_MOST 16

/* What a shape's unit is of the 4:3 picture, across and down, as the menus draw them. */
#define UNIT_ACROSS 0.0594f
#define UNIT_DOWN 0.0733f

/* The frame of a screen: four shapes by their numbers, which lie one after another. */
#define FRAME_FIRST 0x33
#define FRAME_SHAPES 4
#define FRAME_BYTES 0x8000u

/* The frame as it lay in the archive, from `start`. */
static struct {
    gaddr start;
    gaddr shapes[FRAME_SHAPES];
    openrac_game_ui_image image;
    int kept;
    int used; /* the shapes are read from here */
    uint8_t bytes[FRAME_BYTES];
} g_frame;

/* What lies at `at`: in the game's memory, or in the frame kept from it. */
static const void* shape_bytes(gaddr at) {
    return g_frame.used && at - g_frame.start < FRAME_BYTES ? g_frame.bytes + (at - g_frame.start)
                                                            : G(at);
}

#define SHAPE_REF(type, at) (*(const type*)shape_bytes(at))

/* The address of shape `id`, 0 for none. */
static gaddr find_shape(gaddr archive, int id) {
    const uint32_t count = GREF(uint32_t, archive + ARCHIVE_COUNT);

    if (count > ARCHIVE_MOST) {
        return 0;
    }

    for (uint32_t n = 0; n < count; n++) {
        const gaddr entry = archive + ARCHIVE_ENTRIES + 8u * n;

        if (GREF(int32_t, entry) == id) {
            const gaddr shape = GREF(gaddr, entry + 4u);
            return shape < GUEST_RAM_SIZE - 0x40u ? shape : 0;
        }
    }

    return 0;
}

/* Works out where the bones of `shape` are in the pose `pose`. Returns how many it has. */
static int place_bones(gaddr shape, float pose, float x[BONES_MOST], float y[BONES_MOST]) {
    const int bones = SHAPE_REF(int16_t, shape + SHAPE_BONES);
    const int poses = SHAPE_REF(int16_t, shape + SHAPE_POSES);
    const gaddr size = SHAPE_REF(uint16_t, shape + SHAPE_POSE_BYTES);
    const gaddr list = SHAPE_REF(gaddr, shape + SHAPE_POSE_LIST);

    if (bones <= 0 || bones > BONES_MOST || poses <= 0 || pose < 0.0f || pose >= (float)poses
        || list >= GUEST_RAM_SIZE - size * (gaddr)poses) {
        return 0;
    }

    const int first = (int)pose;
    const float share = pose - (float)first;
    const gaddr from = list + size * (gaddr)first;
    const gaddr to = list + size * (gaddr)((first + 1) % poses);

    for (int n = 0; n < bones; n++) {
        const gaddr a = from + BONE_BYTES * (gaddr)n;
        const gaddr b = to + BONE_BYTES * (gaddr)n;
        const int parent = SHAPE_REF(int16_t, a + BONE_PARENT);

        x[n] = (float)SHAPE_REF(int16_t, a + BONE_X) * (1.0f - share)
               + (float)SHAPE_REF(int16_t, b + BONE_X) * share;
        y[n] = (float)SHAPE_REF(int16_t, a + BONE_Y) * (1.0f - share)
               + (float)SHAPE_REF(int16_t, b + BONE_Y) * share;

        /* A bone moves with the one it hangs on, which comes before it. */
        if (parent >= 0 && parent < n) {
            x[n] += x[parent];
            y[n] += y[parent];
        }
    }

    return bones;
}

/* A value of `bits` bits whose highest is its sign. */
static int signed_bits(uint32_t value, int bits) {
    const uint32_t sign = 1u << (bits - 1);

    return (int)((value & (2u * sign - 1u)) ^ sign) - (int)sign;
}

/* Reads the shape's texture into `out`. Returns 0 when it is not one the menus have. */
static int read_texture(gaddr shape, openrac_front_shape* out) {
    const gaddr texture = SHAPE_REF(gaddr, shape + SHAPE_TEXTURE_LIST);
    const gaddr data = SHAPE_REF(gaddr, shape + SHAPE_TEXTURE_DATA);

    if (texture >= GUEST_RAM_SIZE - 16u || data >= GUEST_RAM_SIZE) {
        return 0;
    }

    const int width = SHAPE_REF(int16_t, texture + 0xCu);
    const int height = SHAPE_REF(int16_t, texture + 0xEu);

    if (width < 0 || width > 10 || height < 0 || height > 10) {
        return 0;
    }

    out->image.pixels = data + 16u * (gaddr)SHAPE_REF(uint16_t, texture + 8u);
    out->image.palette = data + 16u * (gaddr)SHAPE_REF(uint16_t, texture + 0xAu);
    out->image.width = (uint16_t)(1u << width);
    out->image.height = (uint16_t)(1u << height);
    out->image.bits = 8;
    out->image.swizzled = 1;
    out->textured = 1;

    return 1;
}

/* Keeps the frame's shapes of `archive`. */
static void keep_frame(gaddr archive) {
    openrac_front_shape traces;
    gaddr start = GUEST_RAM_SIZE;

    for (int n = 0; n < FRAME_SHAPES; n++) {
        g_frame.shapes[n] = find_shape(archive, FRAME_FIRST + n);

        if (g_frame.shapes[n] == 0) {
            return;
        }

        start = g_frame.shapes[n] < start ? g_frame.shapes[n] : start;
    }

    memset(&traces, 0, sizeof traces);

    if (start > GUEST_RAM_SIZE - FRAME_BYTES
        || !read_texture(g_frame.shapes[FRAME_SHAPES - 1], &traces)
        || !rac3_front_keep_image(&traces.image, &g_frame.image)) {
        return;
    }

    g_frame.start = start;
    memcpy(g_frame.bytes, G(start), FRAME_BYTES);
    g_frame.kept = 1;
}

void rac3_front_shapes_reset(void) {
    g_frame.kept = g_frame.used = 0;
}

void rac3_front_shapes_kept(int used) {
    g_frame.used = used && g_frame.kept;
}

int rac3_front_shape(int id, float pose, openrac_front_shape* out) {
    float x[BONES_MOST];
    float y[BONES_MOST];
    gaddr shape = 0;

    memset(out, 0, sizeof *out);

    if (g_frame.used) {
        shape = id >= FRAME_FIRST && id < FRAME_FIRST + FRAME_SHAPES
                    ? g_frame.shapes[id - FRAME_FIRST]
                    : 0;
    } else {
        const gaddr archive = rac3_mp_ui_shapes();

        if (archive != 0 && archive < GUEST_RAM_SIZE - 0x40u) {
            shape = find_shape(archive, id);

            if (shape != 0 && !g_frame.kept) {
                keep_frame(archive);
            }
        }
    }

    if (shape == 0) {
        return 0;
    }

    const int corners = SHAPE_REF(int16_t, shape + SHAPE_CORNERS);
    const int quads = SHAPE_REF(int16_t, shape + SHAPE_QUADS);
    const int textures = SHAPE_REF(int16_t, shape + SHAPE_TEXTURES);
    const int packed = SHAPE_REF(int32_t, shape + SHAPE_PACKED) != 0;
    const float scale = SHAPE_REF(float, shape + SHAPE_SCALE);
    const gaddr corner_list = SHAPE_REF(gaddr, shape + SHAPE_CORNER_LIST);
    const gaddr quad_list = SHAPE_REF(gaddr, shape + SHAPE_QUAD_LIST);
    const int bones = place_bones(shape, pose, x, y);

    if (bones == 0 || corners <= 0 || corners > OPENRAC_FRONT_CORNERS || quads <= 0
        || quads > OPENRAC_FRONT_QUADS || corner_list >= GUEST_RAM_SIZE - 16u * (gaddr)corners
        || quad_list >= GUEST_RAM_SIZE - 8u * (gaddr)(quads + 1)
        || (textures != 0 && !read_texture(shape, out))) {
        return 0;
    }

    for (int n = 0; n < corners; n++) {
        int across;
        int up;
        int bone;

        if (packed) {
            /* 14 bits across, 14 up and the bone's 4. */
            const uint32_t word = SHAPE_REF(uint32_t, corner_list + 4u * (gaddr)n);
            across = signed_bits(word, 14) * 4;
            up = signed_bits(word >> 14, 14) * 4;
            bone = (int)(word >> 28);
        } else {
            const gaddr at = corner_list + 16u * (gaddr)n;
            across = SHAPE_REF(int16_t, at);
            up = SHAPE_REF(int16_t, at + 4u);
            bone = SHAPE_REF(int16_t, at + 6u);
            out->u[n] = (float)SHAPE_REF(int16_t, at + 8u) / 4096.0f * (float)out->image.width;
            out->v[n] = (float)SHAPE_REF(int16_t, at + 0xAu) / 4096.0f * (float)out->image.height;
        }
        if (bone < 0 || bone >= bones) {
            return 0;
        }

        out->x[n] = ((float)across + x[bone]) * scale * UNIT_ACROSS;
        out->y[n] = -((float)up + y[bone]) * scale * UNIT_DOWN;
    }

    /* A shape of no texture starts its list one word later; one with a texture names it first. */
    for (gaddr at = quad_list + (textures == 0 ? 4u : 0u); out->quads < quads; at += 4u) {
        const uint32_t word = SHAPE_REF(uint32_t, at);

        if (at >= quad_list + 8u * (gaddr)(quads + 1)) {
            return 0;
        }
        if (textures != 0 && (word >> 8) == 0xFFFFFFu) {
            continue;
        }

        /* The list goes round the quad. */
        uint8_t* quad = out->quad[out->quads++];
        quad[0] = (uint8_t)word;
        quad[1] = (uint8_t)(word >> 8);
        quad[2] = (uint8_t)(word >> 24);
        quad[3] = (uint8_t)(word >> 16);

        for (int c = 0; c < 4; c++) {
            if (quad[c] >= corners) {
                return 0;
            }
        }
    }

    if (g_frame.used && textures != 0) {
        out->image = g_frame.image;
    }

    out->corners = corners;

    return 1;
}
