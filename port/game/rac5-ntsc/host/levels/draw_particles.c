/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Size Matters' particles and transparent sprites, taken where the game draws them. Both functions make the
 * packets for the console's graphics chip in their own loops, so that they are written again here from the
 * records the game keeps. Without a window the game's own run. */
#include <stdlib.h>
#include <string.h>

#include "draw.h"
#include "game_protos.h"
#include "library.h"

/* The originals (libraries.tsv). */
void func_01E79380__game(int unused, unsigned int layer);
void func_1E79510__game(gaddr first, gaddr last);
void func_L01_00DE4B90__game(int unused, int layer);
void func_L01_00DE4D30__game(gaddr first, gaddr last);
void func_L01_00DDA818__game(gaddr view, unsigned char which);

/* The game's switches for all 2D and all 3D (g_DRAW_Do2D, g_DRAW_Do3D). */
#define DRAW_2D 0x01EF0D81u
#define DRAW_3D 0x01EF0D82u

/* The vertices of the game's records have the form that draw.h gives them. */
_Static_assert(
    sizeof(rac5_particle_vertex) == 0x30, "a particle's vertex is three rows of four numbers"
);

/* ---- Batches of particles ---- */

/* A batch: how it is drawn, how many vertices, and where they are. */
enum {
    BATCH_STATE = 0,
    BATCH_COUNT = 6,  /* of one group */
    BATCH_FIELDS = 7, /* what its packet has */
    BATCH_TOTAL = 0xA,
    BATCH_VERTICES = 0xC,
    BATCH_PACKET = 0x10,
    BATCH_BYTES = 0x14
};

/* A batch's fields; those it does not have are the layer's plain ones. */
enum {
    FIELD_MATRIX = 1,
    FIELD_UV = 2 | 4,
    FIELD_COLOUR = 8,
    FIELD_ALL = 15
};

/* A batch's state, bit by bit. */
enum {
    STATE_SHAPE = 3,
    STATE_MODE_SHIFT = 2,
    STATE_BLEND_SHIFT = 6,
    STATE_HIDDEN = 0xC00,
    STATE_HIDDEN_IS = 0x800,
    STATE_CLAMPED = 0x1000,
    STATE_ALPHA_TEST = 0x2000,
    STATE_DEPTH_WRITE = 0x8000,
    STATE_TEXTURE_SHIFT = 16
};

/* Texture numbers with a meaning of their own: none, and the one before. */
enum {
    NO_TEXTURE = 0x7FC,
    SAME_TEXTURE = 0x7FD
};

/* The most vertices that the game sends at a time; a longer strip goes on with its last two again. */
enum {
    PIECE = 40
};

/* Takes the `fields` that the packet at `packet` has: each is two headers and its rows. */
static void take_fields(gaddr packet, int fields, float colour[4]) {
    if (fields & FIELD_MATRIX) {
        rac5_take_prepared_matrix(packet);
        packet += 0x60;
    }

    if (fields & FIELD_UV) {
        memcpy(rac5_draw.uv, G(packet + 0x20), sizeof(rac5_draw.uv));
        packet += 0x30;
    }

    if (fields & FIELD_COLOUR) {
        memcpy(colour, G(packet + 0x20), sizeof(float[4]));
    }
}

/* What draws the batches: the executable or a level, each with its own library and tables. */
typedef struct batch_library {
    gaddr blends; /* the blends' words, eight bytes each */
    gaddr pairs;  /* for each kind of blend, two numbers of them */
    gaddr shapes; /* the chip's number for each shape */
    gaddr plain;  /* a packet with every field as the layer has it */
    int (*program)(int program);
    void (*alpha_test)(int on);
    void (*depth_write)(int on);
    void (*texture)(unsigned int number); /* TEXMGR_SetCurrent */
} batch_library;

/* The blend that kind `kind` of a batch has in the `other` one of its two passes. */
static uint64_t blend_of(const batch_library* library, uint32_t kind, int other) {
    const uint32_t blend = GREF(uint32_t, library->pairs + kind * 8 + (other ? 4 : 0));

    return GREF(uint64_t, library->blends + blend * 8);
}

/* What a layer's batches are drawn with, from one to the next: each sets only what differs from the one before. */
typedef struct layer {
    uint32_t state; /* the last batch's */
    int blended;
    int textured;
} layer;

/* Sets what `state` changes of the material. */
static void take_batch_material(const batch_library* library, layer* now, uint32_t state) {
    enum {
        BLEND = 0xFu << STATE_BLEND_SHIFT,
        TEXTURE = 0x7FFu << STATE_TEXTURE_SHIFT
    };

    const uint32_t changed = now->state ^ state;

    if (changed & BLEND) {
        const uint32_t kind = (state & BLEND) >> STATE_BLEND_SHIFT;

        now->blended = kind != 0;

        /* The blend stays as it was for a batch without one. */
        if (kind != 0) {
            rac5_draw.blend = blend_of(library, kind, 0);
        }
    }

    if (changed & STATE_CLAMPED) {
        rac5_draw.clamp_u = rac5_draw.clamp_v = (state & STATE_CLAMPED) != 0;
    }

    if (changed & STATE_ALPHA_TEST) {
        library->alpha_test((state & STATE_ALPHA_TEST) != 0);
    }

    if (changed & STATE_DEPTH_WRITE) {
        library->depth_write((state & STATE_DEPTH_WRITE) != 0);
    }

    if (changed & TEXTURE) {
        const uint32_t texture = (state & TEXTURE) >> STATE_TEXTURE_SHIFT;

        now->textured = texture != NO_TEXTURE;

        if (texture != NO_TEXTURE && texture != SAME_TEXTURE) {
            library->texture(texture);
        }
    }
}

/* The shapes by the chip's numbers. */
static int shape_of(uint32_t primitive) {
    enum {
        TRIANGLES = 3,
        STRIP = 4,
        FAN = 5
    };

    /* Points, lines and flat rectangles are none of these. */
    switch (primitive) {
        case TRIANGLES:
            return RAC5_TRIANGLES;
        case STRIP:
            return RAC5_STRIP;
        case FAN:
            return RAC5_FAN;
        default:
            return -1;
    }
}

/* Draws the batch at `batch`, whose material is taken; `colour` 0: it is in 2D pixels. */
static void draw_batch(
    const batch_library* library, const layer* now, gaddr batch, uint32_t state, const float* colour
) {
    const uint32_t mode = state >> STATE_MODE_SHIFT & 0xFu;
    const uint32_t kind = state >> STATE_BLEND_SHIFT & 0xFu;
    const int shape = shape_of(GREF(uint32_t, library->shapes + (state & STATE_SHAPE) * 4));
    const int count = GREF(uint8_t, batch + BATCH_COUNT);
    const int total = GREF(uint16_t, batch + BATCH_TOTAL);
    const int textured = now->textured && mode != 2 && mode != 9;
    const int smooth = mode != 3 && mode != 5 && mode != 7;
    /* A strip is one group; the other kinds, and fans, are drawn group by group. */
    const int grouped = kind >= 8 || shape == RAC5_FAN;
    const int groups = grouped && count > 0 ? total / count : 1;
    const rac5_particle_vertex* vertices =
        (const rac5_particle_vertex*)G(GREF(gaddr, batch + BATCH_VERTICES));
    int first = 0;

    if (shape < 0) {
        return;
    }

    for (int group = 0; group < groups; ++group) {
        int left = grouped ? count : total;

        /* Every other group has the kind's second blend. */
        if (kind >= 8 && group > 0) {
            rac5_draw.blend = blend_of(library, kind, group & 1);
        }

        while (left > 0) {
            const int piece = left < PIECE ? left : PIECE;

            if (colour != NULL) {
                rac5_draw_particles(
                    vertices + first, piece, shape, colour, smooth, textured, now->blended
                );
            } else {
                rac5_draw_flat_particles(
                    vertices + first, piece, shape, smooth, textured, now->blended
                );
            }

            first += piece - 2;
            left = left + 2 - piece > 3 ? left + 2 - piece : 0;
        }

        /* Where the game has the next group: a fan's right after, the other kinds' a group further. */
        first += kind >= 8 ? count : 2;
    }
}

/* The batches from `first` up to `last`. Those of modes 0 to 2 are in the screen's coordinates: 2D. */
static void draw_batches(const batch_library* library, gaddr first, gaddr last) {
    enum {
        PROGRAM_FLAT = 11,
        PROGRAM_PARTICLES = 12,
        /* What the game takes for set at the start: a clamped texture and the alpha test, among others. */
        STATE_AT_START = 0x07FF3040
    };

    layer now = {STATE_AT_START, 1, 1};

    for (gaddr batch = first; batch != last; batch += BATCH_BYTES) {
        const uint32_t state = GREF(uint32_t, batch + BATCH_STATE);
        const int flat = (state >> STATE_MODE_SHIFT & 0xFu) < 3;
        float colour[4];

        if ((state & STATE_HIDDEN) == STATE_HIDDEN_IS) {
            continue;
        }

        take_batch_material(library, &now, state);
        library->program(flat ? PROGRAM_FLAT : PROGRAM_PARTICLES);

        /* A batch that the game's switches turn off leaves its material behind, but does not count as the last. */
        if (!GREF(uint8_t, flat ? DRAW_2D : DRAW_3D)) {
            continue;
        }

        if (!flat) {
            take_fields(library->plain, FIELD_ALL, colour);
            take_fields(
                GREF(gaddr, batch + BATCH_PACKET), GREF(uint8_t, batch + BATCH_FIELDS), colour
            );
        }

        draw_batch(library, &now, batch, state, flat ? NULL : colour);
        now.state = state;
    }

    /* The first set, texture coordinates with perspective, and the plain blend. */
    game_dlib_displist_set_texture_state__FP13DLIB_DISPLISTiUlUlUlUl(
        GREF(gaddr, RAC5_CURRENT_LIST), 1, 0, 1, 0x44, 0x7F00000000u
    );
    library->depth_write(1);
}

/* The packet with every field of the layer, in the drawing's record at `context`. */
static gaddr plain_packet(gaddr context) {
    enum {
        CONTEXT_PACKETS = 0x1708
    };

    return GREF(gaddr, GREF(gaddr, context + CONTEXT_PACKETS) + FIELD_ALL * 4 - 4);
}

/* What a layer of particles starts with: a clamped texture, and light added to the picture. */
static void begin_layer(void) {
    rac5_draw.clamp_u = rac5_draw.clamp_v = 1;
    rac5_draw.blend = 0x48;
}

/* The executable's. */
static void set_alpha_test(int on) {
    game_SYSTEM_SetAlphaTestMode__FbUcUi(on, 0, OPENRAC_MATERIAL_TEST_GREATER);
}

void func_01E79380(int unused, unsigned int layer) {
    begin_layer();
    func_01E79380__game(unused, layer);
}

/* DrawBatches: the particles of one layer. Its caller has this name for it, 0x01E79510. */
void func_1E79510(gaddr first, gaddr last) {
    if (rac5_draw_native()) {
        const batch_library library =
            {.blends = 0x01F1E7F8u,
             .pairs = 0x01F1E838u,
             .shapes = 0x01F1E880u,
             .plain = plain_packet(0x01F67E50u),
             .program = game_SYSTEM_ActivateMicrocode__F13PS2_MICROCODE,
             .alpha_test = set_alpha_test,
             .depth_write = game_SYSTEM_SetDepthWrite__Fb,
             .texture = game_TEXMGR_SetCurrent__FUi};

        draw_batches(&library, first, last);

        return;
    }

    func_1E79510__game(first, last);
}

/* The level's (LEVEL_01:0x099810 and 0x0999B0). */
static void set_level_alpha_test(int on) {
    func_L01_00DED370((unsigned char)on, 0, OPENRAC_MATERIAL_TEST_GREATER);
}

void func_L01_00DE4B90(int unused, int layer) {
    begin_layer();
    func_L01_00DE4B90__game(unused, layer);
}

void func_L01_00DE4D30(gaddr first, gaddr last) {
    if (rac5_draw_native()) {
        const batch_library library =
            {.blends = RAC5_LEVEL_DATA(0x002109F8u),
             .pairs = RAC5_LEVEL_DATA(0x00210A38u),
             .shapes = RAC5_LEVEL_DATA(0x00210A80u),
             .plain = plain_packet(RAC5_LEVEL_DATA(0x0029AEF8u)),
             .program = func_L01_00DED088,
             .alpha_test = set_level_alpha_test,
             .depth_write = func_L01_00DED7E8,
             .texture = func_L01_00DEE2A0};

        draw_batches(&library, first, last);

        return;
    }

    func_L01_00DE4D30__game(first, last);
}

/* ---- Transparent sprites ---- */

/* A group of sprites that a mesh asked for, and its points. */
enum {
    GROUP_WORLD = 0x40,
    GROUP_POINTS = 0x80,
    GROUP_OFFSET_U = 0x84,
    GROUP_OFFSET_V = 0x85,
    GROUP_VIEW = 0x86,
    GROUP_BYTES = 0x90,
    POINTS_CENTRE = 0,
    POINTS_COUNT = 0x10,
    POINTS_MATERIAL = 0x14,
    POINTS_PLACES = 0x18,
    POINTS_SPRITES = 0x1C,
    SPRITE_BYTES = 0x90
};

/* How many groups wait (g_ALPHASORT_nBatchesToRender). */
#define GROUP_NUMBER 0x01EF583Cu

/* The most groups the game keeps, and the most points it draws of one. */
enum {
    MOST_GROUPS = 0x200,
    MOST_POINTS = 455
};

/* Something to draw, by its depth: the farthest first, and equal ones in their own order. */
typedef struct sorted {
    uint32_t key;
    int number;
} sorted;

static int compare_sorted(const void* a, const void* b) {
    const sorted* one = (const sorted*)a;
    const sorted* other = (const sorted*)b;

    if (one->key != other->key) {
        return one->key < other->key ? -1 : 1;
    }

    return (one->number > other->number) - (one->number < other->number);
}

/* `m` times `v`. */
static void transform(float out[4], float m[4][4], const float v[4]) {
    for (int r = 0; r < 4; ++r) {
        out[r] = m[0][r] * v[0] + m[1][r] * v[1] + m[2][r] * v[2] + m[3][r] * v[3];
    }
}

/* The depth of point `point` of a group: its distance before the camera. */
static float depth_of(float world[4][4], float view[4][4], gaddr point) {
    float place[4];
    float seen[4];
    float out[4];

    memcpy(place, G(point), sizeof(place));
    transform(seen, world, place);
    transform(place, view, seen);
    transform(out, rac5_draw.projection, place);

    return out[3];
}

/* The sprites of one group, the farthest first. */
static void draw_sprites(gaddr points, float view[4][4], const float colour[4]) {
    const int given = GREF(uint16_t, points + POINTS_COUNT);
    const int count = given < MOST_POINTS ? given : MOST_POINTS;
    const gaddr places = GREF(gaddr, points + POINTS_PLACES);
    const gaddr sprites = GREF(gaddr, points + POINTS_SPRITES);
    sorted order[MOST_POINTS];

    /* The game sorts by the depth in 65,536ths: by sixteen bits of it, without the lowest twelve. */
    for (int i = 0; i < count; ++i) {
        const float depth = depth_of(rac5_draw.world, view, places + (gaddr)i * 16);

        order[i].key = (0x80000000u - (uint32_t)(int32_t)(depth * 65536.0f)) >> 12 & 0xFFFFu;
        order[i].number = i;
    }

    qsort(order, (size_t)count, sizeof(order[0]), compare_sorted);

    for (int i = 0; i < count; ++i) {
        rac5_particle_vertex corners[3];

        memcpy(corners, G(sprites + (gaddr)order[i].number * SPRITE_BYTES), sizeof(corners));

        /* The game sets the fourth number itself. */
        for (int c = 0; c < 3; ++c) {
            corners[c].position[3] = 1.0f;
        }

        rac5_draw_particles(corners, 3, RAC5_TRIANGLES, colour, 1, 1, 1);
    }
}

/* The groups of sprites that belong to view `which`, the farthest first. */
static void draw_sprite_groups(gaddr view_matrix, int which) {
    enum {
        WORLD_MATRICES = 2,
        /* A smaller number than any address is a texture's, for the material below. */
        TEXTURE_NUMBERS = 0x300,
        MATERIAL_TEXTURE = 0x84
    };

    const uint32_t count = GREF(uint32_t, GROUP_NUMBER);
    const gaddr groups = RAC5_LEVEL_DATA(0x00248060u);
    static sorted order[MOST_GROUPS];
    float view[4][4];
    float colour[4];
    int used = 0;

    rac5_copy_rows(view, view_matrix, 4);
    memcpy(colour, G(RAC5_LEVEL_DATA(0x00210090u)), sizeof(colour));

    /* By the depth of each group's middle in 8,192ths, without the lowest ten bits. */
    for (uint32_t i = 0; i < count && i < MOST_GROUPS; ++i) {
        const gaddr group = groups + i * GROUP_BYTES;
        float world[4][4];

        rac5_copy_rows(world, group + GROUP_WORLD, 4);
        const float depth =
            depth_of(world, view, GREF(gaddr, group + GROUP_POINTS) + POINTS_CENTRE);

        order[used].key = (0x80000000u - (uint32_t)(int32_t)(depth * 8192.0f)) >> 10;
        order[used++].number = (int)i;
    }

    qsort(order, (size_t)used, sizeof(order[0]), compare_sorted);
    game_MatrixMode__Q34scee3Psp3GumQ44scee3Psp2Gu11EMatrixType(WORLD_MATRICES);
    func_L01_00DEBE20(1.0f, 1.0f);
    func_L01_00DED7E8(0);

    for (int i = 0; i < used; ++i) {
        const gaddr group = groups + (gaddr)order[i].number * GROUP_BYTES;
        const gaddr points = GREF(gaddr, group + GROUP_POINTS);
        gaddr material = GREF(gaddr, points + POINTS_MATERIAL);

        if (GREF(uint8_t, group + GROUP_VIEW) != which) {
            continue;
        }

        func_L01_00DEBEF8(
            (float)GREF(uint8_t, group + GROUP_OFFSET_U) / 256.0f,
            (float)GREF(uint8_t, group + GROUP_OFFSET_V) / 256.0f
        );
        game_LoadMatrix__Q34scee3Psp3GumPC14ScePspFMatrix4(group + GROUP_WORLD);
        game_UpdateMatrix__Q34scee3Psp3Gumv();

        if (material < TEXTURE_NUMBERS) {
            const gaddr shared = RAC5_LEVEL_DATA(0x0025A060u);

            GREF(uint16_t, shared + MATERIAL_TEXTURE) = (uint16_t)material;
            material = shared;
        }

        func_L01_00DDF530(material, 0, 0, 1);
        draw_sprites(points, view, colour);
    }
}

/* DrawSortedSpriteBatches (LEVEL_01:0x08F498): the transparent sprites of one view. */
void func_L01_00DDA818(gaddr view, unsigned char which) {
    if (rac5_draw_native()) {
        enum {
            PROGRAM_SPRITES = 12
        };

        func_L01_00D4C5A8();
        func_L01_00DED088(PROGRAM_SPRITES);

        if (GREF(uint32_t, GROUP_NUMBER) != 0) {
            draw_sprite_groups(view, which);
        }

        func_L01_00DED7E8(1);

        return;
    }

    func_L01_00DDA818__game(view, which);
}
