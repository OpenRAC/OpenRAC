/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The world strips' draw state (strip_state.h). The names and the words' fields are the graphics
 * chip's registers and their layout (documented). Its settings come in two sets, so that a strip
 * can be drawn over the last with other ones without setting them again.
 */
#include "strip_state.h"

#include <string.h>

#include "openrac/frame.h"
#include "openrac/material.h"
#include "ui_state.h"

/* The settings the strips are drawn with, by the game's names: the first set's (the second set's
 * are the next name up), the fog's colour, and where a picture goes. */
enum {
    kTexture = 0x06,
    kClamp = 0x08,
    kFilter = 0x14,
    kFogColour = 0x3D,
    kBlend = 0x42,
    kTests = 0x47,
    kDepth = 0x4E,
    kTransfer = 0x50,
};

/* The most pictures of its own a game draws strips with in one frame (assumed). */
#define PICTURES 16

/* What the strips are drawn with now. Before the game sets any: mixed by alpha. */
static struct {
    /* The two sets of settings. */
    openrac_strip_settings layers[2];
    uint32_t fog_colour;
    /* The view the strip program has: the fog line (slope, offset, far and near F) and the matrix it
     * cuts with; `viewed` once the game sent one, `fogged` once it gave a fog line. */
    int viewed;
    int fogged;
    float fog[4];
    float cut[16];

    /* The pictures sent last, the oldest replaced first: their texels, and their place in texture
     * memory; `target`: the place the next one goes to. */
    struct {
        gaddr pixels;
        uint32_t place;
    } pictures[PICTURES];

    unsigned next_picture;
    uint32_t target;
} s = {.layers = {{.blend = 0x44}, {.blend = 0x44}}};

/* Bits `first` to `first + count - 1` of `word`. */
static uint32_t field(uint64_t word, unsigned first, unsigned count) {
    return (uint32_t)(word >> first) & ((1u << count) - 1u);
}

openrac_strip_settings openrac_strip_state_now(void) {
    return s.layers[0];
}

void openrac_strip_state_set(uint32_t name, uint64_t word) {
    /* Each setting of the two sets, and the one colour. */
    switch (name) {
        case kTexture:
        case kTexture + 1:
            s.layers[name - kTexture].texture = word;
            break;
        case kClamp:
        case kClamp + 1:
            s.layers[name - kClamp].clamp = word;
            break;
        case kFilter:
        case kFilter + 1:
            s.layers[name - kFilter].filter = word;
            break;
        case kFogColour:
            s.fog_colour = (uint32_t)word & 0xFFFFFFu;
            break;
        case kBlend:
        case kBlend + 1:
            s.layers[name - kBlend].blend = word;
            break;
        case kTests:
        case kTests + 1:
            s.layers[name - kTests].tests = word;
            break;
        case kDepth:
        case kDepth + 1:
            s.layers[name - kDepth].depth = word;
            break;
        case kTransfer:
            s.target = field(word, 32, 14);
            break;
        /* The other settings change nothing of a strip. */
        default:
            break;
    }
}

void openrac_strip_state_picture(gaddr pixels) {
    unsigned at = 0;

    /* A later picture for a place replaces the one there. */
    while (at < PICTURES && s.pictures[at].place != s.target) {
        ++at;
    }

    /* A place without one takes the oldest's entry. */
    if (at == PICTURES) {
        at = s.next_picture;
        s.next_picture = (at + 1u) % PICTURES;
    }

    s.pictures[at].place = s.target;
    s.pictures[at].pixels = pixels;
}

int openrac_strip_sent_image(uint64_t texture, openrac_game_ui_image* image) {
    /* Only 32-bit texels, with their alpha or without. */
    if (field(texture, 20, 6) > 1) {
        return OPENRAC_STRIP_NO_IMAGE;
    }

    /* The picture sent to the word's place. */
    for (unsigned i = 0; i < PICTURES; ++i) {
        if (s.pictures[i].pixels != 0 && s.pictures[i].place == field(texture, 0, 14)) {
            *image = (openrac_game_ui_image){
                .pixels = s.pictures[i].pixels,
                .width = (uint16_t)(1u << field(texture, 26, 4)),
                .height = (uint16_t)(1u << field(texture, 30, 4)),
                .bits = 32,
            };
            return OPENRAC_STRIP_IMAGE;
        }
    }

    return OPENRAC_STRIP_NO_IMAGE;
}

void openrac_strip_state_view(gaddr rows) {
    /* Rows 0-3: the projection. 4-7: the matrix the program cuts with. 8: the fog's slope in its
     * last word; 10: its offset in its last word; 11: the far and the near F (seen in game code:
     * font_queue_vu_state). */
    memcpy(s.cut, G(rows + 4u * 16u), sizeof(s.cut));
    s.fog[0] = GREF(float, rows + 8u * 16u + 12u);
    s.fog[1] = GREF(float, rows + 10u * 16u + 12u);
    s.fog[2] = GREF(float, rows + 11u * 16u);
    s.fog[3] = GREF(float, rows + 11u * 16u + 4u);
    s.viewed = s.fogged = 1;
}

void openrac_strip_state_fog(const float fog[4]) {
    memcpy(s.fog, fog, sizeof(s.fog));
    s.fogged = 1;
}

/* Whether the tests keep every pixel's depth out: no pixel passes, and those that fail leave only
 * their colour (a layer over the picture, not a surface). */
static int colour_only(const openrac_material* material) {
    return material->alpha_test == OPENRAC_MATERIAL_TEST_NEVER
           && (material->alpha_fail == OPENRAC_MATERIAL_FAIL_COLOUR
               || material->alpha_fail == OPENRAC_MATERIAL_FAIL_RGB);
}

/* The material of `from`; 0 when the window has no form for a setting. */
static int make_material(const openrac_strip_settings* from, openrac_material* material) {
    static const uint8_t combines[4] = {
        OPENRAC_MATERIAL_MODULATE,
        OPENRAC_MATERIAL_DECAL,
        OPENRAC_MATERIAL_HIGHLIGHT,
        OPENRAC_MATERIAL_HIGHLIGHT2,
    };
    const uint32_t wrap_s = field(from->clamp, 0, 2), wrap_t = field(from->clamp, 2, 2);
    const uint32_t reduced = field(from->filter, 6, 3);

    memset(material, 0, sizeof *material);

    /* An operand past the last, a test of the target's alpha, or a wrap that keeps to a region. */
    if (!openrac_game_blend(from->blend, material) || field(from->tests, 14, 1) != 0 || wrap_s > 1
        || wrap_t > 1) {
        return 0;
    }

    openrac_game_tests(from->tests, material);
    material->combine = combines[field(from->texture, 35, 2)];
    material->writes = OPENRAC_MATERIAL_WRITE_COLOUR;
    material->flags = OPENRAC_MATERIAL_BLEND;
    /* A picture of 24-bit texels has no alpha to give. */
    material->flags |= field(from->texture, 34, 1) != 0 && field(from->texture, 20, 6) != 1
                           ? OPENRAC_MATERIAL_TEXTURE_ALPHA
                           : 0u;
    material->flags |= field(from->filter, 5, 1) != 0 ? OPENRAC_MATERIAL_LINEAR_MAG : 0u;
    material->flags |=
        reduced == 1 || reduced == 4 || reduced == 5 ? OPENRAC_MATERIAL_LINEAR_MIN : 0u;
    material->flags |= field(from->filter, 2, 3) > 0 && reduced >= 2 ? OPENRAC_MATERIAL_MIPMAP : 0u;
    material->flags |= wrap_s == 0 ? OPENRAC_MATERIAL_REPEAT_S : 0u;
    material->flags |= wrap_t == 0 ? OPENRAC_MATERIAL_REPEAT_T : 0u;
    material->flags |= field(from->depth, 32, 1) == 0 && !colour_only(material)
                           ? OPENRAC_MATERIAL_DEPTH_WRITE
                           : 0u;

    return 1;
}

int openrac_strip_material(const openrac_strip_settings* from, openrac_material* material) {
    /* The bits of the texture's word a material reads: its format, its alpha and its function. */
    const uint64_t read = ((uint64_t)0x3F << 20) | ((uint64_t)7 << 34);

    /* The last settings and what they gave: an effect draws a thousand quads with the same ones.
     * The game's thread only. */
    static struct {
        openrac_strip_settings from;
        openrac_material material;
        int made;
        int known;
    } last;

    openrac_strip_settings key = *from;

    key.texture &= read;

    /* Other settings than the last ones. */
    if (!last.known || key.texture != last.from.texture || key.clamp != last.from.clamp
        || key.filter != last.from.filter || key.blend != last.from.blend
        || key.tests != last.from.tests || key.depth != last.from.depth) {
        last.made = make_material(&key, &last.material);
        last.from = key;
        last.known = 1;
    }

    *material = last.material;

    return last.made;
}

/* Whether a strip of `material` is a liquid: mixed over the picture by one weight, most of it its
 * own, and written to the depth. The window draws it with the world's liquids. */
static int liquid(const openrac_material* material) {
    return material->source_k == 1 && material->source_m == 0 && material->dest_k == -1
           && material->dest_m == 1 && material->weight == OPENRAC_MATERIAL_WEIGHT_CONSTANT
           && material->constant > 0x60 && !colour_only(material);
}

int openrac_strip_paletted_image(
    uint64_t texture, uint32_t pixels, uint32_t palette, openrac_game_ui_image* image
) {
    const uint32_t format = field(texture, 20, 6);
    const uint32_t log2_width = field(texture, 26, 4), log2_height = field(texture, 30, 4);

    /* Eight or four bits a texel (formats 0x13 and 0x14), 32-bit colours, 1024 texels a side. */
    if (pixels == 0 || palette == 0 || (format != 0x13 && format != 0x14)
        || field(texture, 51, 4) != 0 || log2_width > 10 || log2_height > 10) {
        return OPENRAC_STRIP_NO_IMAGE;
    }

    memset(image, 0, sizeof *image);
    image->pixels = pixels;
    image->palette = palette;
    image->width = (uint16_t)(1u << log2_width);
    image->height = (uint16_t)(1u << log2_height);
    image->bits = format == 0x14 ? 4 : 8;
    image->swizzled = format == 0x13;

    return OPENRAC_STRIP_IMAGE;
}

int openrac_strip_draw(const openrac_strip* strip) {
    const openrac_strip_settings* from = &s.layers[strip->layer];
    openrac_frame_strip_desc out;

    memset(&out, 0, sizeof out);

    /* A state the window cannot hold, or a count it does not take. */
    if (strip->count < 3 || strip->count > (int)OPENRAC_STRIP_MOST_VERTICES
        || !openrac_strip_material(from, &out.material)) {
        return 0;
    }

    /* What it samples: an image, or the picture drawn so far. */
    switch (strip->image(from->texture, &out.image)) {
        case OPENRAC_STRIP_IMAGE:
            break;
        case OPENRAC_STRIP_PICTURE:
            out.flags |= OPENRAC_STRIP_FRAME_COPY;
            break;
        default:
            return 0;
    }

    out.count = (uint32_t)strip->count;
    out.position = (const float*)G(strip->positions);
    out.st = (const float*)G(strip->coordinates);
    out.rgba = (const uint32_t*)G(strip->colours);
    out.flags |= strip->flags;
    out.flags |= strip->layer != 0 ? OPENRAC_STRIP_SECOND_LAYER : 0u;
    out.flags |= liquid(&out.material) ? OPENRAC_STRIP_LIQUID : 0u;

    /* The strip program fogs every strip, once it has a fog line. */
    if (s.fogged) {
        out.flags |= OPENRAC_STRIP_FOG;
        memcpy(out.fog, s.fog, sizeof out.fog);
        out.fog_colour = s.fog_colour;
    }

    /* And cuts those it is told to. */
    if (s.viewed && strip->cut) {
        out.flags |= OPENRAC_STRIP_GAME_CUT;
        memcpy(out.cut, s.cut, sizeof out.cut);
    }

    /* Only a strip the window draws with the liquids writes its depth. */
    out.flags |= (out.flags & OPENRAC_STRIP_LIQUID) == 0 ? OPENRAC_STRIP_CHAIN_DEPTH : 0u;

    return openrac_frame_strip(&out);
}

/* `bytes` rounded up to a row of 16. */
static gaddr whole_rows(gaddr bytes) {
    return (bytes + 15u) & ~15u;
}

int openrac_strip_draw_sent(gaddr packet, gaddr vertices, int cut, openrac_strip_image image) {
    /* A packet (seen in game code: ripple_emit_sub_block, blarg_draw_strand_strip): six rows of
     * its own, then the coordinates, colours and positions, each after a row that says how many.
     * The second row's first words hold the count, and one bit for the second layer. */
    enum {
        TAG = 16,
        HEAD = 6 * 16,
        ROW = 16
    };

    const uint32_t* tag = (const uint32_t*)G(packet + TAG);
    const gaddr count = tag[0] & 0x7FFFu;
    openrac_strip strip = {.count = (int)count, .cut = cut, .image = image};

    strip.layer = (int)((tag[1] >> 24) & 1u);
    strip.coordinates = packet + HEAD;
    strip.colours = vertices + HEAD + whole_rows(8u * count) + ROW;
    strip.positions = strip.colours + whole_rows(4u * count) + ROW;

    return openrac_strip_draw(&strip);
}

gaddr openrac_strip_next_packet(gaddr packet) {
    /* Its first word's low half is how many rows follow the first. */
    return packet + 16u * (1u + (GREF(uint32_t, packet) & 0xFFFFu));
}
