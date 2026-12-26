/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Size Matters' meshes, taken where the game draws them. Most of its drawing functions go through the graphics
 * library for everything (draw_state.c), so that they run as they are and each block of geometry is taken as
 * they refer to it (dlib_displist_add_ref). Some write a colour into their list themselves: it is set here
 * before they run. Four do more than that in their loops, and are written again here with the library's calls:
 * the characters' (SKIN_DrawMesh) and the models' of which there are many, the light models' queue and the props'.
 * Without a window the game's own run. */
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "draw.h"
#include "game_protos.h"
#include "library.h"

/* The originals (libraries.tsv). */
void game_dlib_displist_add_ref__FP13DLIB_DISPLISTP6QWdatai__game(
    gaddr list, gaddr data, int count
);
void game_dlib_displist_add_call__FP13DLIB_DISPLISTP6QWdata__game(gaddr list, gaddr packet);
void game_GDEMESH_RenderStaticMeshSimple__FP7MATRIX4UiUiUi__game(
    gaddr transform, unsigned int id, unsigned int colour, unsigned int bones
);
void game_GDEMESH_RenderTieMeshImmediate__FP7MATRIX4PC14GDE_Header_PS2UcUibN24__game(
    gaddr matrix,
    gaddr mesh,
    unsigned char part,
    unsigned int mask,
    int materials,
    int special,
    int lights
);
void game_SKIN_DrawMesh__FP14GDE_Header_PS2PUiUiibUiffT4fT4__game(
    gaddr mesh,
    gaddr matrices,
    int detail,
    unsigned int skipped,
    int bind,
    int frame,
    float u,
    float v,
    int tinted,
    float scale,
    int lit
);
void func_L01_00D7FD98__game(int queue);
int func_L01_00DCA640__game(gaddr body, unsigned int colour);
void func_L01_00DD7CE0__game(void);
void func_L01_00DD0E70__game(
    gaddr matrix,
    gaddr mesh,
    unsigned char part,
    unsigned int mask,
    int materials,
    int special,
    int lights
);
void func_L01_00DD1288__game(
    gaddr transform, unsigned int id, unsigned int colour, unsigned int bones
);
void func_L01_00DD36D0__game(
    gaddr mesh,
    gaddr matrices,
    int detail,
    unsigned int skipped,
    int bind,
    int frame,
    float u,
    float v,
    float scale,
    int tinted,
    int lit
);
void func_L01_00DDB8E8__game(unsigned int first_layer, unsigned int last_layer);
void func_L01_00F11A10__game(gaddr actor);
void func_L01_00F17B90__game(gaddr set);
void func_L16_01009130__game(gaddr actor);
void func_L08_00D2F4E0__game(gaddr settings, gaddr target);
void func_L08_00D2F728__game(
    gaddr instances, unsigned int count, gaddr model, gaddr settings, gaddr pose, int detail
);

/* The colour of a prop that the executable draws: white. */
#define PROP_TINT 0x01F1F128u

/* The crates' function is running: the packets it calls are matrices. */
static int prepared_matrices;
/* A field of copies of one model is drawn: its ambient colour, which is sent after its lights. */
static gaddr field_ambient;

/* The list that the game writes. */
static gaddr current_list(void) {
    return GREF(gaddr, RAC5_CURRENT_LIST);
}

/* dlib_displist_add_ref: the list goes on with `count` quadwords at `data`. Under a mesh's vertex program that is
 * a mesh, but for a picture on its way to the chip. */
void game_dlib_displist_add_ref__FP13DLIB_DISPLISTP6QWdatai(gaddr list, gaddr data, int count) {
    if (!rac5_draw.sending_data && rac5_draw.mesh != RAC5_MESH_NONE && count > 0) {
        if (field_ambient != 0) {
            memcpy(rac5_draw.light[RAC5_LIGHT_AMBIENT], G(field_ambient), sizeof(float[4]));
        }

        rac5_draw_mesh(data, (uint32_t)count * 16u);
    }

    game_dlib_displist_add_ref__FP13DLIB_DISPLISTP6QWdatai__game(list, data, count);
}

/* dlib_displist_add_call: the list goes through a packet that was prepared before. */
void game_dlib_displist_add_call__FP13DLIB_DISPLISTP6QWdata(gaddr list, gaddr packet) {
    if (prepared_matrices && !rac5_draw.sending_data) {
        rac5_take_prepared_matrix(packet);
    }

    game_dlib_displist_add_call__FP13DLIB_DISPLISTP6QWdata__game(list, packet);
}

/* ---- Functions that set a colour themselves ---- */

/* The state of a fixed mesh in one colour: no point light, and the colour. */
static void take_simple_mesh(unsigned int colour) {
    rac5_set_row(rac5_draw.light[RAC5_LIGHT_POINT], 0.0f, 0.0f, 0.0f, 0.0f);
    rac5_set_row(rac5_draw.light[RAC5_LIGHT_POINT_COLOUR], 0.0f, 0.0f, 0.0f, 0.0f);
    rac5_unpack_colour(rac5_draw.light[RAC5_LIGHT_AMBIENT], colour, 1.0f / 255.0f);
}

/* GDEMESH_RenderStaticMeshSimple. */
void game_GDEMESH_RenderStaticMeshSimple__FP7MATRIX4UiUiUi(
    gaddr transform, unsigned int id, unsigned int colour, unsigned int bones
) {
    take_simple_mesh(colour);
    game_GDEMESH_RenderStaticMeshSimple__FP7MATRIX4UiUiUi__game(transform, id, colour, bones);
}

/* The level's copy (LEVEL_01:0x085F08). */
void func_L01_00DD1288(gaddr transform, unsigned int id, unsigned int colour, unsigned int bones) {
    take_simple_mesh(colour);
    func_L01_00DD1288__game(transform, id, colour, bones);
}

/* The colours of one prop, a light model or a crate: nothing added, and the `tint` that the game keeps. */
static void take_prop_tint(gaddr tint) {
    rac5_set_row(rac5_draw.added, 0.0f, 0.0f, 0.0f, 1.0f);
    memcpy(rac5_draw.tint, G(tint), sizeof(rac5_draw.tint));
}

/* A character all in one colour (LEVEL_01:0x07F2C0). */
int func_L01_00DCA640(gaddr body, unsigned int colour) {
    rac5_set_row(rac5_draw.added, 0.0f, 0.0f, 0.0f, 1.0f);
    rac5_unpack_colour(rac5_draw.tint, colour, 1.0f / 255.0f);

    return func_L01_00DCA640__game(body, colour);
}

/* The lights and the colours of what stands in a menu (LEVEL_01:0x08C960). */
void func_L01_00DD7CE0(void) {
    take_prop_tint(RAC5_LEVEL_DATA(0x0020FFE0u));
    func_L01_00DD7CE0__game();
}

/* GDEMESH_RenderTieMeshImmediate. */
void game_GDEMESH_RenderTieMeshImmediate__FP7MATRIX4PC14GDE_Header_PS2UcUibN24(
    gaddr matrix,
    gaddr mesh,
    unsigned char part,
    unsigned int mask,
    int materials,
    int special,
    int lights
) {
    take_prop_tint(PROP_TINT);
    game_GDEMESH_RenderTieMeshImmediate__FP7MATRIX4PC14GDE_Header_PS2UcUibN24__game(
        matrix, mesh, part, mask, materials, special, lights
    );
}

/* The level's copy (LEVEL_01:0x085AF0). */
void func_L01_00DD0E70(
    gaddr matrix,
    gaddr mesh,
    unsigned char part,
    unsigned int mask,
    int materials,
    int special,
    int lights
) {
    take_prop_tint(RAC5_LEVEL_DATA(0x0020FD40u));
    func_L01_00DD0E70__game(matrix, mesh, part, mask, materials, special, lights);
}

/* DrawModelField (LEVEL_01:0x1C6690): a field of copies of one model. */
void func_L01_00F11A10(gaddr actor) {
    take_prop_tint(RAC5_LEVEL_DATA(0x00229DC0u));
    field_ambient = RAC5_LEVEL_DATA(0x00229DD0u);
    func_L01_00F11A10__game(actor);
    field_ambient = 0;
}

/* DrawWaterWaves (LEVEL_16:0x17DDB0): the sea of one level, a field of its waves. */
void func_L16_01009130(gaddr actor) {
    const gaddr level = openrac_guest_module_base(16);

    take_prop_tint(level + 0x001D8EF8u);
    field_ambient = level + 0x001D8F08u;
    func_L16_01009130__game(actor);
    field_ambient = 0;
}

/* DrawCrateSet (LEVEL_01:0x1CC810): the crates, each with a matrix that the set keeps. */
void func_L01_00F17B90(gaddr set) {
    take_prop_tint(RAC5_LEVEL_DATA(0x0022A430u));
    prepared_matrices = 1;
    func_L01_00F17B90__game(set);
    prepared_matrices = 0;
}

/* ---- Characters ---- */

/* The commands of a character's mesh: the highest byte says what, the rest is its argument. */
enum {
    COMMAND_DRAW = 0x01,
    COMMAND_PART = 0xF9,
    COMMAND_BONE = 0xFA,
    COMMAND_BONE_TOO = 0xFB,
    COMMAND_MATERIAL = 0xFC,
    COMMAND_END = 0xFE
};

/* The functions of the graphics library that a character is drawn with: the executable's or the level's. */
typedef struct skin_library {
    int (*program)(int program);
    void (*offset)(float u, float v);
    void (*flush_offset)(void);
    int (*material)(gaddr material, unsigned int slot, unsigned int frame, int colours);
} skin_library;

/* 1 over `value`. Of 0 the console makes its largest number, not infinity, which stays a number when it is multiplied
 * by 0: what the game shrinks away has no size at all. */
static float one_over(float value) {
    return value != 0.0f ? 1.0f / value : FLT_MAX;
}

/* Loads bone `bone` with `matrix`, and one over the length of each of its axes for the normals. */
static void load_bone(int bone, gaddr matrix) {
    rac5_bone* out = &rac5_draw.bones[bone];

    rac5_copy_rows(out->matrix, matrix, 4);
    out->inverse_scale[3] = 1.0f;

    /* The three axes. */
    for (int axis = 0; axis < 3; ++axis) {
        const float* m = out->matrix[axis];

        out->inverse_scale[axis] = one_over(sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]));
    }
}

/* Runs the commands of a character's mesh from `command` on, as SKIN_DrawMesh does. */
static void draw_character(
    gaddr mesh,
    gaddr matrices,
    gaddr command,
    unsigned int skipped,
    int bind,
    int frame,
    float u,
    float v,
    const skin_library* library
) {
    enum {
        MATERIALS = 0xC,
        MATERIAL_BYTES = 0xF8,
        MATERIAL_FLAGS = 0x68,
        MATERIAL_SLOTS = 0x6C,
        MATERIAL_SCROLLS = 0x40,
        MATRIX_BYTES = 0x40,
        PACKET_SIZE = 8,
        PACKET_DATA = 0xC
    };

    unsigned int part = 1;
    int drawn = 0;

    for (;; command += 4) {
        const uint32_t word = GREF(uint32_t, command);

        switch (word >> 24) {
            case COMMAND_BONE:
            case COMMAND_BONE_TOO: {
                const int bone = (int)(word >> 16 & 0xF);

                /* The game's program has room for six. */
                if (bone < RAC5_BONES) {
                    load_bone(bone, matrices + (word & 0xFFFFu) * MATRIX_BYTES);
                }

                break;
            }
            case COMMAND_DRAW:
                /* Not a part that the character does not show now, nor a material without a texture. */
                if (drawn && !(part & skipped)) {
                    const gaddr packet = mesh + (word & 0xFFFFFFu);

                    rac5_draw_mesh(
                        GREF(gaddr, packet + PACKET_DATA), GREF(uint32_t, packet + PACKET_SIZE)
                    );
                }

                break;
            case COMMAND_MATERIAL: {
                const gaddr material =
                    GREF(gaddr, mesh + MATERIALS) + (word & 0xF) * MATERIAL_BYTES;

                drawn = GREF(uint32_t, material + MATERIAL_SLOTS) != 0;

                /* A texture that moves, with the caller's offset. */
                if (GREF(uint32_t, material + MATERIAL_FLAGS) & MATERIAL_SCROLLS) {
                    library->offset(u, v);
                    library->flush_offset();
                }

                /* Else the caller has set one for all. */
                if (bind) {
                    library->material(material, 0, (unsigned int)frame, 1);
                }

                break;
            }
            case COMMAND_PART:
                part = 1u << (word & 0xF);
                break;
            case COMMAND_END:
                return;
            default:
                break;
        }
    }
}

/* Draws a character's mesh in one of seven levels of detail, with the functions of `library`. */
static void draw_skin(
    gaddr mesh,
    gaddr matrices,
    int detail,
    unsigned int skipped,
    int bind,
    int frame,
    float u,
    float v,
    float scale,
    int tinted,
    int lit,
    const skin_library* library
) {
    enum {
        DETAILS = 0x1C,
        FIRST_DETAIL = 0x18,
        DETAIL_COUNT = 7,
        PROGRAM_ONE_BONE = 8,
        PROGRAM_BONES = 9,
        PROGRAM_TINTED = 10
    };

    game_dlib_displist_set_blend_state__FP13DLIB_DISPLISTUl(current_list(), 0x44);
    rac5_set_row(rac5_draw.normal_scale, scale, scale, scale, 1.0f);
    game_DirtyAllMatricies__Q34scee3Psp3Gumv();
    game_UpdateMatrix__Q34scee3Psp3Gumv();
    library->program(tinted ? PROGRAM_TINTED : lit ? PROGRAM_BONES : PROGRAM_ONE_BONE);

    if (detail < 0 || detail >= DETAIL_COUNT) {
        return;
    }

    /* The level of detail asked for, or the next finer one that the mesh has. */
    const gaddr details = GREF(gaddr, mesh + DETAILS) + FIRST_DETAIL;
    gaddr command = GREF(gaddr, details + (gaddr)detail * 4);

    while (command == 0 && detail != 0) {
        command = GREF(gaddr, details + (gaddr)--detail * 4);
    }

    if (command != 0) {
        draw_character(mesh, matrices, command, skipped, bind, frame, u, v, library);
    }
}

/* SKIN_DrawMesh. */
void game_SKIN_DrawMesh__FP14GDE_Header_PS2PUiUiibUiffT4fT4(
    gaddr mesh,
    gaddr matrices,
    int detail,
    unsigned int skipped,
    int bind,
    int frame,
    float u,
    float v,
    int tinted,
    float scale,
    int lit
) {
    static const skin_library library =
        {game_SYSTEM_ActivateMicrocode__F13PS2_MICROCODE,
         game_TexOffset__Q34scee3Psp2Guff,
         game_FlushTexTransform__Q34scee3Psp2Guv,
         game_MATERIAL_Activate__FPC12Material_PS2UiUib};

    if (rac5_draw_native()) {
        draw_skin(mesh, matrices, detail, skipped, bind, frame, u, v, scale, tinted, lit, &library);

        return;
    }

    game_SKIN_DrawMesh__FP14GDE_Header_PS2PUiUiibUiffT4fT4__game(
        mesh, matrices, detail, skipped, bind, frame, u, v, tinted, scale, lit
    );
}

/* The level's copy (LEVEL_01:0x088350). */
void func_L01_00DD36D0(
    gaddr mesh,
    gaddr matrices,
    int detail,
    unsigned int skipped,
    int bind,
    int frame,
    float u,
    float v,
    float scale,
    int tinted,
    int lit
) {
    static const skin_library library =
        {func_L01_00DED088, func_L01_00DEBEF8, func_L01_00DEBE40, func_L01_00DDF530};

    if (rac5_draw_native()) {
        draw_skin(mesh, matrices, detail, skipped, bind, frame, u, v, scale, tinted, lit, &library);

        return;
    }

    func_L01_00DD36D0__game(mesh, matrices, detail, skipped, bind, frame, u, v, scale, tinted, lit);
}

/* ---- Many copies of one model ---- */

/* BeginLightModels (LEVEL_08:0x03A160): the lights and the colours of what SubmitModelInstances draws. */
void func_L08_00D2F4E0(gaddr settings, gaddr target) {
    take_prop_tint(openrac_guest_module_base(8) + 0x00257950u);
    func_L08_00D2F4E0__game(settings, target);
}

/* SubmitModelInstances (LEVEL_08:0x03A3A8), which three levels have: a character's commands, where each draws its
 * packet once for every copy, with the matrix that the copy keeps. */
void func_L08_00D2F728(
    gaddr instances, unsigned int count, gaddr model, gaddr settings, gaddr pose, int detail
) {
    enum {
        /* The model. */
        TABLE = 0x4,
        MATERIALS = 0x34,
        MATERIAL_BYTES = 0xF8,
        MATERIAL_FLAGS = 0x68,
        MATERIAL_PASSES = 0x6C,
        MATERIAL_SCROLLS = 0x40,
        PACKETS = 0x80,
        PACKETS_BYTES = 8,
        PACKETS_LENGTHS = 4,
        FIRST_DETAIL = 0x18,
        DETAIL_COUNT = 7,
        /* The settings. */
        SECOND = 0x4,
        FIRST = 0x8,
        OFFSET_U = 0xC,
        OFFSET_V = 0x10,
        HIDDEN = 0x14,
        FRAME = 0x15,
        /* The pose, a copy, and a packet's DMA tag: its size in quadwords and its place. */
        MATRICES = 0xBC,
        MATRIX_BYTES = 0x40,
        INSTANCE_BYTES = 0x90,
        INSTANCE_MATRIX = 0x10,
        TAG_BYTES = 0x10,
        TAG_DATA = 0x4,
        PROGRAM_TINTED = 10
    };

    if (!rac5_draw_native()) {
        func_L08_00D2F728__game(instances, count, model, settings, pose, detail);

        return;
    }

    GREF(int32_t, RAC5_LEVEL_DATA(0x001F63D0u)) = GREF(int32_t, settings + FIRST);
    GREF(int32_t, RAC5_LEVEL_DATA(0x001F63D4u)) = GREF(int32_t, settings + SECOND);

    if (detail >= DETAIL_COUNT) {
        return;
    }

    /* The level of detail asked for, or the next finer one that the model has. */
    const gaddr details = GREF(gaddr, model + TABLE) + FIRST_DETAIL;
    gaddr command = GREF(gaddr, details + (gaddr)detail * 4);

    while (command == 0 && detail > 0) {
        command = GREF(gaddr, details + (gaddr)--detail * 4);
    }

    if (command == 0) {
        return;
    }

    const gaddr matrices = GREF(gaddr, pose + MATRICES);
    const gaddr packets = model + PACKETS + (gaddr)detail * PACKETS_BYTES;
    const unsigned int hidden = GREF(uint8_t, settings + HIDDEN);
    unsigned int part = 1;
    unsigned int index = 0;
    int drawn = 0;

    func_L01_00DED088(PROGRAM_TINTED);

    for (;; command += 4) {
        const uint32_t word = GREF(uint32_t, command);

        switch (word >> 24) {
            case COMMAND_BONE:
            case COMMAND_BONE_TOO: {
                const int bone = (int)(word >> 16 & 0xF);

                if (bone < RAC5_BONES) {
                    load_bone(bone, matrices + (word & 0xFFFFu) * MATRIX_BYTES);
                }

                break;
            }
            case COMMAND_DRAW: {
                const gaddr tag = GREF(gaddr, packets) + index * TAG_BYTES;
                const gaddr lengths = GREF(gaddr, packets + PACKETS_LENGTHS);

                for (unsigned int i = 0; drawn && !(part & hidden) && i < count; ++i) {
                    rac5_take_prepared_matrix(instances + i * INSTANCE_BYTES + INSTANCE_MATRIX);
                    rac5_draw_mesh(GREF(gaddr, tag + TAG_DATA), GREF(uint16_t, tag) * 16u);
                }

                /* The packet's own words follow its command. */
                command += (GREF(uint16_t, lengths + index * 2) - 1u) * 4u;
                ++index;
                break;
            }
            case COMMAND_MATERIAL: {
                const gaddr material =
                    GREF(gaddr, model + MATERIALS) + (word & 0xF) * MATERIAL_BYTES;

                drawn = GREF(uint32_t, material + MATERIAL_PASSES) != 0;

                if (GREF(uint32_t, material + MATERIAL_FLAGS) & MATERIAL_SCROLLS) {
                    func_L01_00DEBEF8(
                        GREF(float, settings + OFFSET_U), GREF(float, settings + OFFSET_V)
                    );
                }

                func_L01_00DDF530(material, 0, GREF(uint8_t, settings + FRAME), 1);
                break;
            }
            case COMMAND_PART:
                part = 1u << (word & 0xF);
                break;
            case COMMAND_END:
                return;
            default:
                break;
        }
    }
}

/* ---- Queues ---- */

/* The game's order of two light models: by the difference of their keys (LEVEL_01:0x0348B8). */
static int compare_keys(const void* a, const void* b) {
    const int32_t apart = (int32_t)(*(const uint32_t*)a - *(const uint32_t*)b);

    return (apart > 0) - (apart < 0);
}

/* The level's first two lights and its ambient colour, each at half strength, as the light models have them. */
static void take_level_lights(void) {
    enum {
        LIGHTS = 0xC,
        LIGHT_COUNT = 0x10,
        LIGHT_BYTES = 0x14,
        LIGHT_COLOUR = 0x10
    };

    const gaddr world = GREF(gaddr, RAC5_LEVEL_DATA(0x00206D90u));
    const gaddr lights = GREF(gaddr, world + LIGHTS);
    const uint32_t count = GREF(uint32_t, world + LIGHT_COUNT);

    memset(rac5_draw.light, 0, sizeof(rac5_draw.light));

    /* The directions are by axis: a row has one axis of each light. */
    for (uint32_t i = 0; i < count && i < 2; ++i) {
        const gaddr light = lights + i * LIGHT_BYTES;

        for (int axis = 0; axis < 3; ++axis) {
            rac5_draw.light[RAC5_LIGHT_DIRECTIONS + axis][i] = GREF(float, light + (gaddr)axis * 4);
        }

        rac5_unpack_colour(
            rac5_draw.light[RAC5_LIGHT_COLOURS + i], GREF(uint32_t, light + LIGHT_COLOUR), 0.5f
        );
    }

    rac5_unpack_colour(rac5_draw.light[RAC5_LIGHT_AMBIENT], GREF(uint32_t, world), 0.5f);
    rac5_draw.light[RAC5_LIGHT_AMBIENT][3] = 128.0f;
}

/* The light models of `queue`, sorted by their key, each at every place it was asked for. */
static void draw_model_queue(gaddr renderer, int queue, int count) {
    enum {
        PACKET_BYTES = 0x18,
        QUEUE_LENGTH = 128,
        PLACES = 4,
        PLACE_COUNT = 8,
        DATA = 0xC,
        BYTES = 0x10,
        MATERIAL = 0x14,
        PLACE_BYTES = 0x90,
        PLACE_COLOUR = 4,
        PLACE_MATRIX = 0x10,
        PLACE_SCALE = 0x80,
        CUT_BY_VIEW = 3,
        PROGRAM_CUTS = 0x14,
        PROGRAM_PLAIN = 0x11,
        FEATURE_BLEND = 0,
        FEATURE_ALPHA_TEST = 4
    };

    const gaddr packets = renderer + (gaddr)(queue * QUEUE_LENGTH * PACKET_BYTES);
    uint32_t order[QUEUE_LENGTH];
    int state = -1;

    /* A key's low 13 bits are its packet's number. */
    for (int i = 0; i < count; ++i) {
        order[i] = GREF(uint32_t, packets + (gaddr)(i * PACKET_BYTES));
    }

    qsort(order, (size_t)count, sizeof(order[0]), compare_keys);

    for (int i = 0; i < count; ++i) {
        const gaddr packet = packets + (order[i] & 0x1FFFu) * PACKET_BYTES;
        const int next = (int)(order[i] >> 21 & 0x3FFu);
        gaddr place = GREF(gaddr, packet + PLACES);

        /* Another material, in the queue's frame of its pictures. */
        if (next != state) {
            state = next;
            func_L01_00DDF530(GREF(gaddr, packet + MATERIAL), 0, order[i] >> 18 & 7u, 0);

            /* The second queue's models are see-through. */
            if (queue == 1) {
                func_L01_00DEBC88(FEATURE_ALPHA_TEST);
                func_L01_00DEBCA8(FEATURE_BLEND);
            }
        }

        for (int left = GREF(int32_t, packet + PLACE_COUNT); left > 0;
             --left, place += PLACE_BYTES) {
            const int visibility = GREF(int32_t, place);
            const float scale = GREF(float, place + PLACE_SCALE);
            const uint32_t colour = GREF(uint32_t, place + PLACE_COLOUR);

            /* The game leaves the program as it was for one that the view does not reach. */
            if (visibility != 0) {
                func_L01_00DED088(visibility == CUT_BY_VIEW ? PROGRAM_CUTS : PROGRAM_PLAIN);
            }

            /* Half of each byte, without its lowest bit. */
            rac5_unpack_colour(
                rac5_draw.light[RAC5_LIGHT_AMBIENT], colour >> 1 & 0x7F7F7F7Fu, 1.0f
            );
            rac5_set_row(rac5_draw.tint, 1.0f, 1.0f, 1.0f, 1.0f);
            rac5_take_prepared_matrix(place + PLACE_MATRIX);
            rac5_set_row(rac5_draw.normal_scale, scale, scale, scale, 1.0f);
            rac5_draw_mesh(GREF(gaddr, packet + DATA), GREF(uint32_t, packet + BYTES));
        }
    }
}

/* DrawModelQueue (LEVEL_01:0x034A18): one of the two queues of light models. */
void func_L01_00D7FD98(int queue) {
    enum {
        COUNTS = 0x1A00,
        ENTRY = 0x1A08,
        CENTRE = 0x1AA8,
        MODE = 0x1AB4
    };

    const gaddr renderer = RAC5_LEVEL_DATA(0x002330F8u);
    const int count = GREF(int32_t, renderer + COUNTS + (gaddr)queue * 4);

    if (rac5_draw_native()) {
        /* As the game's: nothing at all for an empty queue. */
        if (count != 0) {
            take_level_lights();
            rac5_set_row(rac5_draw.added, 0.0f, 0.0f, 0.0f, 1.0f);
            func_L01_00D7FC48(queue);
            func_L01_00DEBE20(1.0f, 1.0f);
            func_L01_00DEBEF8(0.0f, 0.0f);

            /* The lights near the queue's middle, kept for later (LEVEL_01:0x08CEA0). */
            GREF(int32_t, renderer + ENTRY) =
                func_L01_00DD8220(renderer + CENTRE, GREF(int32_t, renderer + MODE), 0, 0);

            draw_model_queue(renderer, queue, count);
            func_L01_00D7FD38();
        }

        return;
    }

    func_L01_00D7FD98__game(queue);
}

/* An entry of the props' queue. */
enum {
    ENTRY_OFFSET_U = 0, /* a byte each */
    ENTRY_OFFSET_V = 1,
    ENTRY_BITS = 0,
    ENTRY_KEY = 4,
    ENTRY_SCALE = 8,
    ENTRY_COLOUR = 0xC,
    ENTRY_FLAT_COLOUR = 0x10,
    ENTRY_DATA = 0x14,
    ENTRY_BYTES = 0x18,
    ENTRY_LIGHTS = 0x1C,
    ENTRY_MATERIAL = 0x20,
    ENTRY_NEXT = 0x24
};

/* A material's flags and the first of its slots. */
enum {
    MATERIAL_FLAGS = 0x68,
    MATERIAL_GLOWS = 4,
    MATERIAL_UNLIT = 8,
    MATERIAL_FLAT = 0x20,
    MATERIAL_SCROLLS = 0x40,
    MATERIAL_OFFSET_U = 0x94,
    MATERIAL_OFFSET_V = 0x98,
    MATERIAL_ALPHA_MODE = 0xA5
};

/* What of the props' queue stays from one entry to the next. */
typedef struct prop_queue {
    gaddr material;
    uint32_t frame;
    uint32_t flat_colour;
    uint32_t reference; /* of the alpha test */
} prop_queue;

/* The colours of `entry`, whose material has `flags`: what it adds, and what the light is multiplied by. */
static void take_prop_colours(gaddr entry, uint32_t flags) {
    /* One colour without light. */
    if (flags & MATERIAL_FLAT) {
        rac5_unpack_colour(rac5_draw.added, GREF(uint32_t, entry + ENTRY_FLAT_COLOUR), 1.0f);
        rac5_set_row(rac5_draw.tint, 0.0f, 0.0f, 0.0f, 1.0f);

        if (flags & MATERIAL_GLOWS) {
            rac5_draw.added[3] = 253.0f;
        }

        return;
    }

    if (flags & MATERIAL_UNLIT) {
        rac5_set_row(rac5_draw.tint, 1.0f, 1.0f, 1.0f, 1.0f);
        rac5_set_row(rac5_draw.added, 255.0f, 255.0f, 255.0f, 128.0f);
    } else {
        rac5_unpack_colour(rac5_draw.tint, GREF(uint32_t, entry + ENTRY_COLOUR), 1.0f / 255.0f);
        rac5_set_row(rac5_draw.added, 0.0f, 0.0f, 0.0f, 0.0f);
    }

    if (flags & MATERIAL_GLOWS) {
        rac5_draw.tint[3] = 0.99f;
    }
}

/* The material of `entry`, when it is not the one before. */
static void take_prop_material(prop_queue* queue, gaddr entry) {
    const gaddr material = GREF(gaddr, entry + ENTRY_MATERIAL);
    const uint32_t frame = GREF(uint32_t, entry + ENTRY_BITS) >> 26 & 7u;
    const uint32_t flat_colour = GREF(uint32_t, entry + ENTRY_FLAT_COLOUR);
    const uint32_t flags = GREF(uint32_t, material + MATERIAL_FLAGS);

    if (material == queue->material && frame == queue->frame
        && (!(flags & MATERIAL_FLAT) || flat_colour == queue->flat_colour)) {
        return;
    }

    /* The two words that MATERIAL_Activate has its colours from. */
    if (flags & MATERIAL_FLAT) {
        GREF(uint32_t, RAC5_LEVEL_DATA(0x001F63D0u)) = flat_colour;
        queue->flat_colour = flat_colour;
    } else {
        GREF(uint32_t, RAC5_LEVEL_DATA(0x001F63D4u)) = GREF(uint32_t, entry + ENTRY_COLOUR);
    }

    func_L01_00DDF530(material, 0, frame, 1);
    queue->frame = frame;
    queue->material = material;
}

/* The alpha test of `entry`: a quarter of its alpha for a material with cut edges, else none. */
static void take_prop_alpha_test(prop_queue* queue, gaddr entry) {
    const int cut = GREF(uint8_t, queue->material + MATERIAL_ALPHA_MODE) == 1;
    const uint32_t reference = cut ? GREF(uint32_t, entry + ENTRY_COLOUR) >> 26 : 0;

    if (reference != queue->reference) {
        queue->reference = reference;
        func_L01_00DED370((unsigned char)cut, (unsigned char)(cut ? reference : 0x40), 5);
    }
}

/* One prop. */
static void draw_prop(prop_queue* queue, gaddr entry) {
    const uint32_t matrix = GREF(uint32_t, entry + ENTRY_KEY) & 0x1FFu;
    const gaddr lights = GREF(gaddr, entry + ENTRY_LIGHTS);
    const float scale = one_over(GREF(float, entry + ENTRY_SCALE));

    take_prop_material(queue, entry);
    rac5_set_row(rac5_draw.normal_scale, scale, scale, scale, 1.0f);

    /* Without lights of its own it has those of the prop before. */
    if (lights != 0) {
        rac5_take_lights(lights);
    }

    rac5_take_prepared_matrix(GREF(gaddr, RAC5_LEVEL_DATA(0x0028A190u) + matrix * 4));

    const uint32_t flags = GREF(uint32_t, queue->material + MATERIAL_FLAGS);

    take_prop_colours(entry, flags);
    take_prop_alpha_test(queue, entry);

    /* A texture that moves has its place in the entry. */
    if (flags & MATERIAL_SCROLLS) {
        func_L01_00DEBEF8(
            (float)GREF(uint8_t, entry + ENTRY_OFFSET_U) / 256.0f,
            (float)GREF(uint8_t, entry + ENTRY_OFFSET_V) / 256.0f
        );
    } else {
        func_L01_00DEBEF8(
            GREF(float, queue->material + MATERIAL_OFFSET_U),
            GREF(float, queue->material + MATERIAL_OFFSET_V)
        );
    }

    func_L01_00DEBE40();
    rac5_draw_mesh(GREF(gaddr, entry + ENTRY_DATA), GREF(uint32_t, entry + ENTRY_BYTES));
}

/* The props of the layers from `first` to `last`: those that the view does not cut, then those it does. */
static void draw_props(uint32_t first, uint32_t last) {
    enum {
        TEXTURES = 768,
        CUT_BY_VIEW = 3,
        PROGRAM_CUTS = 0x14,
        PROGRAM_PLAIN = 0x11
    };

    const gaddr lowest = RAC5_LEVEL_DATA(0x00294D98u);
    const gaddr highest = RAC5_LEVEL_DATA(0x00294DA0u);
    const gaddr heads = RAC5_LEVEL_DATA(0x00294DA8u);
    prop_queue queue = {0, 0, 0, 0x40};

    for (int cut = 0; cut < 2; ++cut) {
        func_L01_00DED088(cut ? PROGRAM_CUTS : PROGRAM_PLAIN);

        /* Every texture that a layer uses has a list. */
        for (uint32_t layer = first; layer <= last; ++layer) {
            const uint32_t end = GREF(uint16_t, highest + layer * 2);

            for (uint32_t texture = GREF(uint16_t, lowest + layer * 2); texture <= end; ++texture) {
                gaddr entry = GREF(gaddr, heads + (layer * TEXTURES + texture) * 4);

                for (; entry != 0; entry = GREF(gaddr, entry + ENTRY_NEXT)) {
                    const int visibility = (int)(GREF(uint32_t, entry + ENTRY_BITS) >> 29 & 3u);

                    if ((visibility == CUT_BY_VIEW) == cut) {
                        draw_prop(&queue, entry);
                    }
                }
            }
        }
    }
}

/* DrawQueuedMeshParts (LEVEL_01:0x090568): the props of some layers. */
void func_L01_00DDB8E8(unsigned int first_layer, unsigned int last_layer) {
    if (rac5_draw_native()) {
        /* Features of the game's library, by its numbers. */
        static const int on[] = {5, 4, 0, 9, 10, 1};

        for (size_t i = 0; i < sizeof(on) / sizeof(on[0]); ++i) {
            func_L01_00DEBC88(on[i]);
        }

        /* The lights near the origin, whose three zeros are the first row's last ones of a unit matrix. */
        func_L01_00DD82C0((int)(RAC5_LEVEL_DATA(0x00217DC0u) + 4), 2, 0, 0);
        func_L01_00DEBE20(1.0f, 1.0f);
        func_L01_00DDF228(0);
        GREF(int32_t, RAC5_LEVEL_DATA(0x001F6244u)) = 0x18;
        func_L01_00DED370(1, 0x40, 5);
        draw_props(first_layer, last_layer);
        func_L01_00DED370(0, 0x40, 5);
        func_L01_00DEBEF8(0.0f, 0.0f);
        func_L01_00DDF228(0);

        return;
    }

    func_L01_00DDB8E8__game(first_layer, last_layer);
}
