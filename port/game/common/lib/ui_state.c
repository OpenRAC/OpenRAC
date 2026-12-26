/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The 2D layer's draw state (ui_state.h). The names and the words' fields are the graphics chip's
 * registers and their layout (documented). One state for the program: the settings hold from one
 * display list to the next, and across a level's load, as on the console.
 */
#include "ui_state.h"

#include <string.h>

#include "strip_state.h"

/* The settings the 2D layer draws with, by the game's names. */
enum {
    kClamp = 0x08,
    kFilter = 0x14,
    kOrigin = 0x18,
    kScissor = 0x40,
    kBlend = 0x42,
    kTests = 0x47,
    kTarget = 0x4C,
    kDepth = 0x4E,
};

/* The state now. Before the game sets any: mixed by alpha, drawn everywhere. */
static openrac_ui_state s_state = {
    .material =
        {.source_k = 1,
         .dest_k = -1,
         .dest_m = 1,
         .alpha_test = OPENRAC_MATERIAL_TEST_ALWAYS,
         .writes = OPENRAC_MATERIAL_WRITE_COLOUR,
         .flags = OPENRAC_MATERIAL_BLEND | OPENRAC_MATERIAL_DEPTH_WRITE | OPENRAC_MATERIAL_REPEAT_S
                  | OPENRAC_MATERIAL_REPEAT_T},
    .depth_bits = 24,
};

/* Bits `first` to `first + count - 1` of `word`. */
static uint32_t field(uint64_t word, unsigned first, unsigned count) {
    return (uint32_t)(word >> first) & ((1u << count) - 1u);
}

/* Sets or clears `flag` of the material. */
static void set_flag(uint32_t flag, int on) {
    s_state.material.flags = on ? s_state.material.flags | flag : s_state.material.flags & ~flag;
}

int openrac_game_blend(uint64_t word, openrac_material* material) {
    /* (a - b) * weight + d, each the source (0), the target (1) or zero (2). */
    const uint32_t a = field(word, 0, 2), b = field(word, 2, 2);
    const uint32_t weight = field(word, 4, 2), d = field(word, 6, 2);

    material->source_k = (int8_t)((a == 0) - (b == 0));
    material->dest_k = (int8_t)((a == 1) - (b == 1));
    material->source_m = d == 0;
    material->dest_m = d == 1;
    material->weight = weight == 0   ? OPENRAC_MATERIAL_WEIGHT_SOURCE_ALPHA
                       : weight == 1 ? OPENRAC_MATERIAL_WEIGHT_DEST_ALPHA
                                     : OPENRAC_MATERIAL_WEIGHT_CONSTANT;
    material->constant = weight >= 2 ? (uint8_t)field(word, 32, 8) : 0;

    return a != 3 && b != 3 && weight != 3 && d != 3;
}

void openrac_game_tests(uint64_t word, openrac_material* material) {
    static const uint8_t alpha_tests[8] = {
        OPENRAC_MATERIAL_TEST_NEVER,
        OPENRAC_MATERIAL_TEST_ALWAYS,
        OPENRAC_MATERIAL_TEST_LESS,
        OPENRAC_MATERIAL_TEST_LESS_EQUAL,
        OPENRAC_MATERIAL_TEST_EQUAL,
        OPENRAC_MATERIAL_TEST_GREATER_EQUAL,
        OPENRAC_MATERIAL_TEST_GREATER,
        OPENRAC_MATERIAL_TEST_NOT_EQUAL,
    };
    static const uint8_t alpha_fails[4] = {
        OPENRAC_MATERIAL_FAIL_NOTHING,
        OPENRAC_MATERIAL_FAIL_COLOUR,
        OPENRAC_MATERIAL_FAIL_DEPTH,
        OPENRAC_MATERIAL_FAIL_RGB,
    };
    static const uint8_t depth_tests[4] = {
        OPENRAC_MATERIAL_DEPTH_NEVER,
        OPENRAC_MATERIAL_DEPTH_ALWAYS,
        OPENRAC_MATERIAL_DEPTH_NEARER_OR_EQUAL,
        OPENRAC_MATERIAL_DEPTH_NEARER,
    };
    const int alpha = field(word, 0, 1) != 0;
    const int depth = field(word, 16, 1) != 0;

    material->alpha_test = alpha ? alpha_tests[field(word, 1, 3)] : OPENRAC_MATERIAL_TEST_ALWAYS;
    material->alpha_reference = alpha ? (uint8_t)field(word, 4, 8) : 0;
    material->alpha_fail = alpha ? alpha_fails[field(word, 12, 2)] : OPENRAC_MATERIAL_FAIL_NOTHING;
    material->depth_test = depth ? depth_tests[field(word, 17, 2)] : OPENRAC_MATERIAL_DEPTH_ALWAYS;
}

/* The filters: linear when enlarged; when reduced, the three kinds that blend texels. */
static void set_filters(uint64_t word) {
    const uint32_t reduced = field(word, 6, 3);

    set_flag(OPENRAC_MATERIAL_LINEAR_MAG, field(word, 5, 1) != 0);
    set_flag(OPENRAC_MATERIAL_LINEAR_MIN, reduced == 1 || reduced == 4 || reduced == 5);
}

/* The channels written: a channel with every bit of its byte masked is kept. */
static void set_writes(uint64_t word) {
    uint8_t writes = 0;

    /* Each channel's byte of the mask, red first. */
    for (unsigned channel = 0; channel < 4; ++channel) {
        writes |= field(word, 32 + 8 * channel, 8) != 0xFFu ? (uint8_t)(1u << channel) : 0;
    }

    s_state.material.writes = writes;
}

/* The depth values' size by the buffer's format (0: 32 bits, 1: 24, the others 16), and whether
 * they are written. */
static void set_depth(uint64_t word) {
    const uint32_t format = field(word, 24, 4);

    s_state.depth_bits = format == 0 ? 32 : format == 1 ? 24 : 16;
    set_flag(OPENRAC_MATERIAL_DEPTH_WRITE, field(word, 32, 1) == 0);
}

void openrac_ui_state_set(uint32_t name, uint64_t word) {
    openrac_strip_state_set(name, word);

    /* The settings of the first of the chip's two contexts, which the 2D layer draws with. */
    switch (name) {
        case kClamp:
            set_flag(OPENRAC_MATERIAL_REPEAT_S, field(word, 0, 2) == 0);
            set_flag(OPENRAC_MATERIAL_REPEAT_T, field(word, 2, 2) == 0);
            s_state.wrap = word;
            break;
        case kFilter:
            set_filters(word);
            break;
        case kOrigin:
            s_state.origin_x = (int32_t)field(word, 0, 16);
            s_state.origin_y = (int32_t)field(word, 32, 16);
            break;
        case kScissor:
            /* The first and last column, the first and last line. */
            for (unsigned i = 0; i < 4; ++i) {
                s_state.scissor[i] = (uint16_t)field(word, 16 * i, 11);
            }

            break;
        case kBlend:
            openrac_game_blend(word, &s_state.material);
            break;
        case kTests:
            openrac_game_tests(word, &s_state.material);
            break;
        case kTarget:
            set_writes(word);
            break;
        case kDepth:
            set_depth(word);
            break;
        default:
            break;
    }
}

/* Reads the settings among the `quadwords` of drawing data at `data`: blocks of a head and its rows,
 * of which only the rows that hold a word and its name are settings (documented: a GIF tag, and its
 * PACKED A+D data). */
static void read_settings(gaddr data, uint32_t quadwords) {
    /* Each block, while its rows are all there. */
    for (uint32_t at = 0; at < quadwords;) {
        const uint64_t head = GREF(uint64_t, data + 16u * at);
        const uint64_t names = GREF(uint64_t, data + 16u * at + 8u);
        const uint32_t kind = field(head, 58, 2);
        const uint32_t columns = field(head, 60, 4) == 0 ? 16 : field(head, 60, 4);
        const uint32_t cells = field(head, 0, 15) * columns;
        const uint32_t rows = kind == 0 ? cells : kind == 1 ? (cells + 1) / 2 : field(head, 0, 15);

        ++at;

        /* A block that runs past the data is not one. */
        if (rows > quadwords - at) {
            return;
        }

        /* Only the first kind has named words. */
        for (uint32_t row = 0; kind == 0 && row < rows; ++row) {
            const gaddr cell = data + 16u * (at + row);

            /* A cell of another column is a vertex. */
            if (field(names, 4 * (row % columns), 4) == 0xE) {
                openrac_ui_state_set(GREF(uint32_t, cell + 8u) & 0xFFu, GREF(uint64_t, cell));
            }
        }

        at += rows;
    }
}

void openrac_ui_state_sent(gaddr from, gaddr to) {
    /* Each packet: its tag, and its data after it or at the tag's address (documented: the DMA
     * tags CNT, REF and NEXT, with the VIF code DIRECT in their last word). A list goes back and
     * forth where the game leaves a place for textures it sends later, but takes no packet twice. */
    gaddr packets = (to - from) / 16u;

    for (gaddr tag = from; tag >= from && tag + 16u <= to && packets > 0; --packets) {
        const uint32_t word = GREF(uint32_t, tag);
        const uint32_t quadwords = word & 0xFFFFu;
        const uint32_t kind = (word >> 28) & 7u;
        const int drawing = (GREF(uint32_t, tag + 12u) >> 24) == 0x50u;
        const gaddr address = GREF(gaddr, tag + 4u);
        const gaddr data = kind == 3 ? address : tag + 16u;
        /* The next packet: after this one, or where this one says. */
        const gaddr next = kind == 2 ? address : data + 16u * quadwords;

        /* Left empty by the game, which fills it later (openrac_ui_state_list). */
        if (word == 0 && GREF(uint32_t, tag + 12u) == 0) {
            tag += 16u;
            continue;
        }

        /* Another kind of tag leads elsewhere: the routines told of send none. Nor does one send
         * what is outside the console's memory: a place left empty in a program's first list can
         * hold anything. */
        if (kind == 0 || kind > 3 || data > openrac_guest_ram_size
            || openrac_guest_ram_size - data < 16u * (quadwords + 1u)) {
            return;
        }

        /* A picture alone, after a row that says so; settings; or the strip program's view, which is
         * all that is read of the data of the world's programs. */
        if (drawing && kind == 3 && field(GREF(uint64_t, data), 58, 2) == 2) {
            openrac_strip_state_picture(data + 16u);
        } else if (drawing) {
            read_settings(data, quadwords);
        } else if (quadwords > OPENRAC_STRIP_VIEW_ROWS
                   && GREF(uint32_t, data + 12u) == OPENRAC_STRIP_VIEW_CODE) {
            openrac_strip_state_view(data + 16u);
        }

        tag = kind == 3 ? tag + 16u : next;
    }
}

/* Where the list was when what a followed routine sends was last taken, and how many followed
 * routines are running, each called by the one before. */
static gaddr s_followed;
static int s_running;

void openrac_ui_state_catch_up(gaddr to) {
    /* No routine has been followed yet. */
    if (s_followed == 0) {
        return;
    }

    openrac_ui_state_sent(s_followed, to);
    s_followed = to;
}

/* A display list followed: where it starts, and the last place reached in it. */
typedef struct followed_list {
    gaddr from;
    gaddr to;
} followed_list;

void openrac_ui_state_list(gaddr from, int swapped) {
    /* The two lists the game builds in turn, the one followed now first. */
    static followed_list lists[2];
    const followed_list older = lists[1];

    /* An initialization has none before it: what lies in either place may not be a list's. */
    lists[1] = swapped ? (followed_list){lists[0].from, s_followed} : (followed_list){0, 0};
    lists[0] = (followed_list){.from = from, .to = from};

    /* The list built here before: its packets go, so one left empty now reads as such. */
    if (swapped && older.from == from && older.to > from && older.to <= openrac_guest_ram_size) {
        memset(G(from), 0, older.to - from);
    }

    s_followed = from;
}

void openrac_ui_state_follow(gaddr from) {
    /* One called by a followed routine goes on from what that one sent; another starts here. */
    if (s_running > 0) {
        openrac_ui_state_catch_up(from);
    } else {
        s_followed = from;
    }

    ++s_running;
}

void openrac_ui_state_followed(gaddr to) {
    openrac_ui_state_catch_up(to);
    --s_running;
}

const openrac_ui_state* openrac_ui_state_now(void) {
    return &s_state;
}

/* The room beside the window now, in 16ths. */
static int s_room;

void openrac_ui_room(float side) {
    s_room = side > 0.0f ? (int)(side * 16.0f) : 0;
}

int openrac_ui_glyph_outside(const int corners[4], int moved) {
    const int left = OPENRAC_UI_WINDOW_LOW - s_room + (moved < 0 ? moved : 0);
    const int right = OPENRAC_UI_WINDOW_HIGH + s_room + (moved > 0 ? moved : 0);

    return corners[0] > right || corners[2] < left || corners[1] > OPENRAC_UI_WINDOW_HIGH
           || corners[3] < OPENRAC_UI_WINDOW_LOW;
}
