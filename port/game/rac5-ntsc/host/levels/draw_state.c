/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Size Matters' graphics library, listened to: every function here runs the game's own and keeps what it set
 * (draw.h). The executable has the library, with its names, and draws the flights between levels with it; every
 * module has a copy of its own. library_modules.c wraps what the menu's and the levels' copies share; the rest, which
 * only the levels have, comes in pairs here. */
#include <string.h>

#include "draw.h"
#include "game_protos.h"
#include "library.h"
#include "openrac/frame.h"

/* The originals (libraries.tsv). */
void game_SYSTEM_UploadMatrix__F15PS2_MATRIX_SLOTP7MATRIX4__game(int slot, gaddr matrix);
void game_dlib_displist_qw__FP13DLIB_DISPLISTiP6QWdatai__game(
    gaddr list, int place, gaddr rows, int count
);
void game_dlib_displist_set_blend_state__FP13DLIB_DISPLISTUl__game(
    gaddr list, unsigned long long state
);
void game_dlib_displist_set_tex_clamp__FP13DLIB_DISPLISTbT1__game(
    gaddr list, unsigned long long u, unsigned long long v
);
void game_dlib_displist_set_texture_state__FP13DLIB_DISPLISTiUlUlUlUl__game(
    gaddr list,
    int context,
    unsigned long long clamp,
    unsigned long long perspective,
    unsigned long long blend,
    unsigned long long alphas
);
void game_dlib_displist_send_dma__FP13DLIB_DISPLISTi__game(gaddr list, int channel);
void game_dlib_displist_clear__FP13DLIB_DISPLIST__game(gaddr list);
void game_FOG_Update__FUi__game(unsigned int index);
int game_SYSTEM_ActivateMicrocode__F13PS2_MICROCODE__game(int program);
void game_SYSTEM_SetAlphaTestMode__FbUcUi__game(int on, int reference, unsigned int compare);
void game_SYSTEM_SetDepthTestMode__FbUi__game(int on, unsigned int compare);
void game_SYSTEM_SetDepthWrite__Fb__game(int on);
void game_TexScale__Q34scee3Psp2Guff__game(float u, float v);
void game_TexOffset__Q34scee3Psp2Guff__game(float u, float v);
void game_FlushTexTransform__Q34scee3Psp2Guv__game(void);
void game_image_upload__FP13DLIB_DISPLISTP10PS2Textureii__game(
    gaddr list, gaddr image, unsigned int place, unsigned int palette_place
);
int game_MATERIAL_Activate__FPC12Material_PS2UiUib__game(
    gaddr material, unsigned int slot, unsigned int frame, int colours
);
void game_LIGHT_SetupLightsNearPoint__FPC4VEC314LIGHTING_MODELUiPC9NodeLightUiPC16DirectionalLightUiPC10PointLight__game(
    gaddr position,
    int model,
    unsigned int node_count,
    gaddr node_lights,
    unsigned int directional_count,
    gaddr directional_lights,
    unsigned int point_count,
    gaddr point_lights
);
void game_TEXMGR_SetActiveTextureFromRenderTarget__FP12RenderTargetb__game(
    gaddr target, int palette
);
void func_L01_00DEBE20__game(float u, float v);
void func_L01_00DEBEF8__game(float u, float v);
void func_L01_00DEBE40__game(void);
int func_L01_00DDF530__game(gaddr material, unsigned int slot, unsigned int frame, int colours);
void func_L01_00DD9B38__game(
    unsigned int position,
    unsigned int model,
    unsigned int node_count,
    unsigned int node_lights,
    unsigned int directional_count,
    unsigned int directional_lights,
    unsigned int point_count,
    unsigned int point_lights
);
void func_L01_00DF0DD0__game(gaddr target, unsigned int clear);
void game_VRAM_RenderTo__FP12RenderTargetUi__game(gaddr target, unsigned int clear);

/* Where a display list has the place of its next packet. */
#define LIST_PACKET 8u

/* The game's fogs (g_Fog): {on, near, far, {r, g, b, a}, ...}, 0x14 bytes. */
#define FOGS 0x01F70AE0u
#define FOG_BYTES 0x14u
#define FOG_COLOUR 0xCu

/* Where MATERIAL_Activate has its two colours from: the executable's (g_CurrentDynamicColor and
 * g_CurrentAmbientColor) and the level's. */
#define FLAT_COLOUR 0x01EF5910u
#define TINT_COLOUR 0x01EF5914u
#define LEVEL_FLAT_COLOUR 0x001F63D0u
#define LEVEL_TINT_COLOUR 0x001F63D4u

rac5_draw_state rac5_draw =
    {.mesh = RAC5_MESH_NONE,
     .target_width = RAC5_SCREEN_WIDTH,
     .fog_base = 255.0f,
     .blend = 0x44,
     .alpha_compare = OPENRAC_MATERIAL_TEST_ALWAYS,
     .depth_test = 1,
     .depth_compare = 2,
     .depth_write = 1,
     .uv = {1.0f, 1.0f, 0.0f, 0.0f},
     .added = {0.0f, 0.0f, 0.0f, 1.0f},
     .tint = {1.0f, 1.0f, 1.0f, 1.0f}};

/* The texture coordinates' scale and offset that the game has set but not sent. */
static float next_uv[4] = {1.0f, 1.0f, 0.0f, 0.0f};

int rac5_draw_native(void) {
    return openrac_frame_native();
}

void rac5_copy_rows(float (*out)[4], gaddr from, int count) {
    memcpy(out, G(from), (size_t)count * sizeof(*out));
}

void rac5_set_row(float out[4], float x, float y, float z, float w) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

void rac5_unpack_colour(float out[4], uint32_t word, float scale) {
    /* Red, green, blue, alpha. */
    for (int c = 0; c < 4; ++c) {
        out[c] = (float)(word >> (8 * c) & 0xFFu) * scale;
    }
}

/* ---- Matrices ---- */

/* PS2_MATRIX_SLOT: what a matrix is for. The bones of a skinned mesh follow. */
enum {
    SLOT_PROJECTION = 0,
    SLOT_VIEW = 1,
    SLOT_WORLD = 2,
    SLOT_SCREEN = 4,
    SLOT_FIRST_BONE = 6
};

/* Keeps the matrix that the game loads for `slot`. */
void rac5_take_matrix(int slot, gaddr matrix) {
    switch (slot) {
        case SLOT_PROJECTION:
            rac5_copy_rows(rac5_draw.projection, matrix, 4);
            break;
        case SLOT_VIEW:
            rac5_copy_rows(rac5_draw.view, matrix, 4);
            break;
        case SLOT_WORLD:
            rac5_copy_rows(rac5_draw.world, matrix, 4);
            break;
        case SLOT_SCREEN:
            rac5_copy_rows(rac5_draw.screen, matrix, 4);
            break;
        default:
            /* A bone; the rest are the textures', for what the game projects on its meshes. */
            if (slot >= SLOT_FIRST_BONE && slot < SLOT_FIRST_BONE + RAC5_BONES) {
                rac5_copy_rows(rac5_draw.bones[slot - SLOT_FIRST_BONE].matrix, matrix, 4);
            }
            break;
    }
}

/* SYSTEM_UploadMatrix: the game's matrix stacks (Gum) come through it. */
void game_SYSTEM_UploadMatrix__F15PS2_MATRIX_SLOTP7MATRIX4(int slot, gaddr matrix) {
    rac5_take_matrix(slot, matrix);
    game_SYSTEM_UploadMatrix__F15PS2_MATRIX_SLOTP7MATRIX4__game(slot, matrix);
}

/* A matrix that SYSTEM_BuildMatrixUploadCallList prepared: two headers, then the four columns. Every one that
 * a mesh is drawn with is a world matrix. */
void rac5_take_prepared_matrix(gaddr packet) {
    rac5_copy_rows(rac5_draw.world, packet + 0x20, 4);
}

/* ---- The constants of the vertex programs ---- */

/* dlib_displist_qw: sets `count` constants from `place` on. */
void game_dlib_displist_qw__FP13DLIB_DISPLISTiP6QWdatai(
    gaddr list, int place, gaddr rows, int count
) {
    enum {
        NORMAL_SCALE = 0,
        FOG_BASE = 1,
        FOG_SLOPE = 2,
        LIGHTS = 0x15,
        BONE_SCALE = 0x22,
        BONE_STEP = 5
    };

    /* The fourth number of each is the fog's. */
    if (place == NORMAL_SCALE) {
        memcpy(rac5_draw.normal_scale, G(rows), sizeof(rac5_draw.normal_scale));
    } else if (place == FOG_BASE) {
        rac5_draw.fog_base = GREF(float, rows + 0xC);
    } else if (place == FOG_SLOPE) {
        rac5_draw.fog_slope = GREF(float, rows + 0xC);
    } else if (place >= LIGHTS && place + count <= LIGHTS + RAC5_LIGHT_ROWS) {
        rac5_copy_rows(&rac5_draw.light[place - LIGHTS], rows, count);
    } else if (place >= BONE_SCALE && place < BONE_SCALE + BONE_STEP * RAC5_BONES
               && (place - BONE_SCALE) % BONE_STEP == 0) {
        memcpy(
            rac5_draw.bones[(place - BONE_SCALE) / BONE_STEP].inverse_scale,
            G(rows),
            sizeof(float[4])
        );
    }

    game_dlib_displist_qw__FP13DLIB_DISPLISTiP6QWdatai__game(list, place, rows, count);
}

/* FOG_Update: the fog of the view that is drawn next. */
void game_FOG_Update__FUi(unsigned int index) {
    rac5_draw.fog_colour = GREF(uint32_t, FOGS + index * FOG_BYTES + FOG_COLOUR) & 0xFFFFFFu;
    game_FOG_Update__FUi__game(index);
}

/* ---- Lights ---- */

/* What LIGHT_SetupLightsNearPoint wrote at `block`: two headers, then three rows for a static mesh or seven for
 * the others. The second header's last word says which. */
void rac5_take_lights(gaddr block) {
    const int rows = GREF(uint8_t, block + 0x1E);

    /* A static mesh's rows are the last ones. */
    if (rows > 0 && rows <= RAC5_LIGHT_ROWS) {
        rac5_copy_rows(&rac5_draw.light[RAC5_LIGHT_ROWS - rows], block + 0x20, rows);
    }
}

/* The place where the list in use has its next packet: the lights come there. */
static gaddr next_packet(void) {
    return GREF(gaddr, GREF(gaddr, RAC5_CURRENT_LIST) + LIST_PACKET);
}

/* LIGHT_SetupLightsNearPoint: the lights near a place, for what is drawn next. */
void game_LIGHT_SetupLightsNearPoint__FPC4VEC314LIGHTING_MODELUiPC9NodeLightUiPC16DirectionalLightUiPC10PointLight(
    gaddr position,
    int model,
    unsigned int node_count,
    gaddr node_lights,
    unsigned int directional_count,
    gaddr directional_lights,
    unsigned int point_count,
    gaddr point_lights
) {
    const gaddr block = next_packet();

    game_LIGHT_SetupLightsNearPoint__FPC4VEC314LIGHTING_MODELUiPC9NodeLightUiPC16DirectionalLightUiPC10PointLight__game(
        position,
        model,
        node_count,
        node_lights,
        directional_count,
        directional_lights,
        point_count,
        point_lights
    );
    rac5_take_lights(block);
}

/* The level's copy. */
void func_L01_00DD9B38(
    unsigned int position,
    unsigned int model,
    unsigned int node_count,
    unsigned int node_lights,
    unsigned int directional_count,
    unsigned int directional_lights,
    unsigned int point_count,
    unsigned int point_lights
) {
    const gaddr block = next_packet();

    func_L01_00DD9B38__game(
        position,
        model,
        node_count,
        node_lights,
        directional_count,
        directional_lights,
        point_count,
        point_lights
    );
    rac5_take_lights(block);
}

/* ---- The vertex program ---- */

/* Keeps which kind of mesh program `program` draws. */
void rac5_take_program(int program) {
    static const int8_t families[] =
        {[4] = RAC5_MESH_STATIC + 1,
         [5] = RAC5_MESH_STATIC + 1,
         [6] = RAC5_MESH_STATIC + 1,
         [8] = RAC5_MESH_SKINNED + 1,
         [9] = RAC5_MESH_SKINNED + 1,
         [10] = RAC5_MESH_SKINNED + 1,
         [14] = RAC5_MESH_SHRUB + 1,
         [15] = RAC5_MESH_SHRUB + 1,
         [16] = RAC5_MESH_SHRUB + 1,
         [17] = RAC5_MESH_TIE + 1,
         [18] = RAC5_MESH_TIE + 1,
         [19] = RAC5_MESH_TIE + 1,
         [20] = RAC5_MESH_TIE + 1,
         [21] = RAC5_MESH_TIE + 1};

    rac5_draw.mesh =
        program >= 0 && program < (int)sizeof(families) ? families[program] - 1 : RAC5_MESH_NONE;
    rac5_draw.one_bone = program == 8;
    rac5_draw.projected = program == 6 || program == 16 || program == 21;
}

/* SYSTEM_ActivateMicrocode. */
int game_SYSTEM_ActivateMicrocode__F13PS2_MICROCODE(int program) {
    rac5_take_program(program);
    rac5_draw.sending_data = 1;
    const int changed = game_SYSTEM_ActivateMicrocode__F13PS2_MICROCODE__game(program);
    rac5_draw.sending_data = 0;

    return changed;
}

/* ---- The material ---- */

void rac5_take_alpha_test(int on, int reference, unsigned int compare) {
    rac5_draw.alpha_test = (on & 0xFF) != 0;
    rac5_draw.alpha_reference = reference & 0xFF;
    rac5_draw.alpha_compare = (int)compare;
}

/* SYSTEM_SetAlphaTestMode. */
void game_SYSTEM_SetAlphaTestMode__FbUcUi(int on, int reference, unsigned int compare) {
    rac5_take_alpha_test(on, reference, compare);
    game_SYSTEM_SetAlphaTestMode__FbUcUi__game(on, reference, compare);
}

void rac5_take_depth_test(int on, int compare) {
    rac5_draw.depth_test = (on & 0xFF) != 0;
    rac5_draw.depth_compare = compare;
}

/* SYSTEM_SetDepthTestMode. */
void game_SYSTEM_SetDepthTestMode__FbUi(int on, unsigned int compare) {
    rac5_take_depth_test(on, (int)compare);
    game_SYSTEM_SetDepthTestMode__FbUi__game(on, compare);
}

void rac5_take_depth_write(int on) {
    rac5_draw.depth_write = (on & 0xFF) != 0;
}

/* SYSTEM_SetDepthWrite. */
void game_SYSTEM_SetDepthWrite__Fb(int on) {
    rac5_take_depth_write(on);
    game_SYSTEM_SetDepthWrite__Fb__game(on);
}

/* dlib_displist_set_blend_state. */
void game_dlib_displist_set_blend_state__FP13DLIB_DISPLISTUl(gaddr list, unsigned long long state) {
    rac5_draw.blend = state;
    game_dlib_displist_set_blend_state__FP13DLIB_DISPLISTUl__game(list, state);
}

/* dlib_displist_set_tex_clamp. */
void game_dlib_displist_set_tex_clamp__FP13DLIB_DISPLISTbT1(
    gaddr list, unsigned long long u, unsigned long long v
) {
    rac5_draw.clamp_u = (u & 0xFF) != 0;
    rac5_draw.clamp_v = (v & 0xFF) != 0;
    game_dlib_displist_set_tex_clamp__FP13DLIB_DISPLISTbT1__game(list, u, v);
}

/* dlib_displist_set_texture_state: both at once, for what the game draws by itself (2D, particles). */
void game_dlib_displist_set_texture_state__FP13DLIB_DISPLISTiUlUlUlUl(
    gaddr list,
    int context,
    unsigned long long clamp,
    unsigned long long perspective,
    unsigned long long blend,
    unsigned long long alphas
) {
    /* The chip can keep two sets of these; the meshes have the first. */
    if (context == 1) {
        rac5_draw.clamp_u = (int)(clamp & 1);
        rac5_draw.clamp_v = (int)(clamp >> 2 & 1);
        rac5_draw.blend = blend;
    }

    game_dlib_displist_set_texture_state__FP13DLIB_DISPLISTiUlUlUlUl__game(
        list, context, clamp, perspective, blend, alphas
    );
}

/* TexScale. */
void game_TexScale__Q34scee3Psp2Guff(float u, float v) {
    next_uv[0] = u;
    next_uv[1] = v;
    game_TexScale__Q34scee3Psp2Guff__game(u, v);
}

/* The level's copy. */
void func_L01_00DEBE20(float u, float v) {
    next_uv[0] = u;
    next_uv[1] = v;
    func_L01_00DEBE20__game(u, v);
}

/* TexOffset. */
void game_TexOffset__Q34scee3Psp2Guff(float u, float v) {
    next_uv[2] = u;
    next_uv[3] = v;
    game_TexOffset__Q34scee3Psp2Guff__game(u, v);
}

/* The level's copy. */
void func_L01_00DEBEF8(float u, float v) {
    next_uv[2] = u;
    next_uv[3] = v;
    func_L01_00DEBEF8__game(u, v);
}

/* FlushTexTransform: the scale and the offset take effect. */
void game_FlushTexTransform__Q34scee3Psp2Guv(void) {
    memcpy(rac5_draw.uv, next_uv, sizeof(next_uv));
    game_FlushTexTransform__Q34scee3Psp2Guv__game();
}

/* The level's copy. */
void func_L01_00DEBE40(void) {
    memcpy(rac5_draw.uv, next_uv, sizeof(next_uv));
    func_L01_00DEBE40__game();
}

/* Keeps the texture that is drawn with from here on. The picture is a GIM: its description, and the pixels and
 * the palette of its first frame. */
void rac5_take_texture(gaddr image) {
    enum {
        FORMAT = 4, /* 4: 16 colours, 5: 256 colours; others have no palette */
        ORDER = 6,  /* 1: the chip's blocks */
        WIDTH = 8,
        HEIGHT = 0xA,
        BITS = 0xC
    };

    const gaddr about = GREF(gaddr, image + 0xC);
    const int format = GREF(uint16_t, about + FORMAT);
    const int paletted = format == 4 || format == 5;

    memset(&rac5_draw.image, 0, sizeof(rac5_draw.image));
    rac5_draw.image.pixels =
        (gaddr)game_sceGimPictureGetImagePixels__FP13SceGimPictureii(image, 0, 0);
    rac5_draw.image.palette =
        paletted ? (gaddr)game_sceGimPictureGetPalettePixels__FP13SceGimPictureii(image, 0, 0) : 0;
    rac5_draw.image.width = GREF(uint16_t, about + WIDTH);
    rac5_draw.image.height = GREF(uint16_t, about + HEIGHT);
    rac5_draw.image.bits = (uint8_t)GREF(uint16_t, about + BITS);
    rac5_draw.image.swizzled =
        (uint8_t)((format == 5 ? OPENRAC_UI_SWIZZLED_PALETTE : 0u)
                  | (paletted && GREF(uint16_t, about + ORDER) == 1 ? OPENRAC_UI_SWIZZLED_PIXELS
                                                                    : 0u));
}

/* image_upload. */
void game_image_upload__FP13DLIB_DISPLISTP10PS2Textureii(
    gaddr list, gaddr image, unsigned int place, unsigned int palette_place
) {
    rac5_take_texture(image);
    rac5_draw.sending_data = 1;
    game_image_upload__FP13DLIB_DISPLISTP10PS2Textureii__game(list, image, place, palette_place);
    rac5_draw.sending_data = 0;
}

void rac5_take_drawn_texture(void) {
    memset(&rac5_draw.image, 0, sizeof(rac5_draw.image));
}

/* TEXMGR_SetActiveTextureFromRenderTarget: a picture that the game drew is the texture. */
void game_TEXMGR_SetActiveTextureFromRenderTarget__FP12RenderTargetb(gaddr target, int palette) {
    rac5_take_drawn_texture();
    game_TEXMGR_SetActiveTextureFromRenderTarget__FP12RenderTargetb__game(target, palette);
}

/* Keeps the two colours that MATERIAL_Activate sends for `material`: what is added to the light, and what the light
 * is multiplied by. */
static void take_material_colours(gaddr material, uint32_t flat_colour, uint32_t tint_colour) {
    enum {
        FLAGS = 0x68,
        GLOWS = 4,
        UNLIT = 8,
        FLAT = 0x20
    };

    const uint32_t flags = GREF(uint32_t, material + FLAGS);

    /* A flat material has one colour and no light. */
    if (flags & FLAT) {
        rac5_unpack_colour(rac5_draw.added, flat_colour, 1.0f);
        rac5_set_row(rac5_draw.tint, 0.0f, 0.0f, 0.0f, 1.0f);

        if (flags & GLOWS) {
            rac5_draw.added[3] = 253.0f;
        }

        return;
    }

    rac5_set_row(rac5_draw.added, 0.0f, 0.0f, 0.0f, 1.0f);
    rac5_unpack_colour(rac5_draw.tint, flags & UNLIT ? 0xFFFFFFFFu : tint_colour, 1.0f / 255.0f);

    if (flags & GLOWS) {
        rac5_draw.tint[3] = 0.99f;
    }
}

/* MATERIAL_Activate: 1 when the material has the slot. The colours are sent only when asked for. */
int game_MATERIAL_Activate__FPC12Material_PS2UiUib(
    gaddr material, unsigned int slot, unsigned int frame, int colours
) {
    const int done =
        game_MATERIAL_Activate__FPC12Material_PS2UiUib__game(material, slot, frame, colours);

    if (done && (colours & 0xFF)) {
        take_material_colours(material, GREF(uint32_t, FLAT_COLOUR), GREF(uint32_t, TINT_COLOUR));
    }

    return done;
}

/* The level's copy. */
int func_L01_00DDF530(gaddr material, unsigned int slot, unsigned int frame, int colours) {
    const int done = func_L01_00DDF530__game(material, slot, frame, colours);

    if (done && (colours & 0xFF)) {
        take_material_colours(
            material,
            GREF(uint32_t, RAC5_LEVEL_DATA(LEVEL_FLAT_COLOUR)),
            GREF(uint32_t, RAC5_LEVEL_DATA(LEVEL_TINT_COLOUR))
        );
    }

    return done;
}

openrac_material rac5_draw_material(const rac5_draw_state* state, int textured, int blended) {
    /* The game's blend is (A - B) C + D of the source's, the target's or no colour, two bits each: 0, 1, 2. */
    const int a = (int)(state->blend & 3);
    const int b = (int)(state->blend >> 2 & 3);
    const int weight = (int)(state->blend >> 4 & 3);
    const int d = (int)(state->blend >> 6 & 3);
    openrac_material material;

    memset(&material, 0, sizeof(material));
    material.source_k = (int8_t)((a == 0) - (b == 0));
    material.dest_k = (int8_t)((a == 1) - (b == 1));
    material.source_m = d == 0;
    material.dest_m = d == 1;
    material.weight = weight == 0   ? OPENRAC_MATERIAL_WEIGHT_SOURCE_ALPHA
                      : weight == 1 ? OPENRAC_MATERIAL_WEIGHT_DEST_ALPHA
                                    : OPENRAC_MATERIAL_WEIGHT_CONSTANT;
    material.constant = (uint8_t)(state->blend >> 32);

    /* The game's comparisons have the numbers of the contract's. */
    material.alpha_test =
        state->alpha_test ? (uint8_t)(state->alpha_compare & 7) : OPENRAC_MATERIAL_TEST_ALWAYS;
    material.alpha_reference = state->alpha_test ? (uint8_t)state->alpha_reference : 0;
    material.alpha_fail = OPENRAC_MATERIAL_FAIL_NOTHING;

    static const uint8_t depth_tests[4] =
        {OPENRAC_MATERIAL_DEPTH_NEVER,
         OPENRAC_MATERIAL_DEPTH_ALWAYS,
         OPENRAC_MATERIAL_DEPTH_NEARER_OR_EQUAL,
         OPENRAC_MATERIAL_DEPTH_NEARER};

    material.depth_test =
        state->depth_test ? depth_tests[state->depth_compare & 3] : OPENRAC_MATERIAL_DEPTH_ALWAYS;
    material.combine = OPENRAC_MATERIAL_MODULATE;
    material.writes = OPENRAC_MATERIAL_WRITE_COLOUR;
    material.flags = OPENRAC_MATERIAL_TEXTURE_ALPHA | OPENRAC_MATERIAL_LINEAR_MAG
                     | OPENRAC_MATERIAL_LINEAR_MIN | (blended ? OPENRAC_MATERIAL_BLEND : 0u)
                     | (state->depth_test && state->depth_write ? OPENRAC_MATERIAL_DEPTH_WRITE : 0u)
                     | (state->clamp_u ? 0u : OPENRAC_MATERIAL_REPEAT_S)
                     | (state->clamp_v ? 0u : OPENRAC_MATERIAL_REPEAT_T)
                     | (textured ? 0u : OPENRAC_MATERIAL_UNTEXTURED);

    return material;
}

/* ---- The frame ---- */

/* What follows is drawn to `target`. */
static void take_target(gaddr target) {
    rac5_draw.target_width = GREF(uint16_t, target + 8);
}

/* VRAM_RenderTo: each frame starts with it. */
void game_VRAM_RenderTo__FP12RenderTargetUi(gaddr target, unsigned int clear) {
    take_target(target);
    game_VRAM_RenderTo__FP12RenderTargetUi__game(target, clear);
}

/* The level's copy. */
void func_L01_00DF0DD0(gaddr target, unsigned int clear) {
    take_target(target);
    func_L01_00DF0DD0__game(target, clear);
}

/* dlib_displist_send_dma: the frame's list is complete, so its meshes are too. */
void game_dlib_displist_send_dma__FP13DLIB_DISPLISTi(gaddr list, int channel) {
    rac5_draw_frame_done();
    game_dlib_displist_send_dma__FP13DLIB_DISPLISTi__game(list, channel);
}

/* dlib_displist_clear: the list starts again. After it was sent nothing is left; otherwise the game drops a frame. */
void game_dlib_displist_clear__FP13DLIB_DISPLIST(gaddr list) {
    if (list == GREF(gaddr, RAC5_CURRENT_LIST)) {
        rac5_draw_frame_dropped();
    }

    game_dlib_displist_clear__FP13DLIB_DISPLIST__game(list);
}
