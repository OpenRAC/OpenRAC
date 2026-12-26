/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The modules' copy of Size Matters' graphics library, wrapped as draw_state.c wraps the executable's. The menu's and
 * every level's are the same functions, but for the one that starts a vertex program: the menu knows fewer of them. */
#include "draw.h"
#include "game_protos.h"
#include "library.h"
#include "openrac/game_host.h"

/* The number of the menu's module (FRONTEND.REL). */
#define RAC5_MENU 0
/* g_SYSTEM_BlendEnabled: whether what is drawn in 2D is blended. */
#define BLEND_ENABLED RAC5_LEVEL_DATA(0x001F67B1u)
/* g_bTryAntialias: whether what is opaque there has smooth edges. */
#define SMOOTH_EDGES RAC5_LEVEL_DATA(0x001F68A8u)

void func_L01_00DECAC8__game(int slot, gaddr matrix);
int func_L01_00DED088__game(int program);
int func_L00_00F9ED60__game(int program);
void func_L01_00DED370__game(unsigned char on, unsigned char reference, unsigned int compare);
void func_L01_00DED490__game(int on, int compare);
void func_L01_00DED7E8__game(int on);
void func_L01_00DEF0D0__game(
    gaddr list, gaddr image, unsigned int place, unsigned int palette_place
);
void func_L01_00DEDFD8__game(gaddr target, int palette);
void func_L01_00DEF400__game(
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
void func_L01_00DEF930__game(
    float s0,
    float t0,
    float s1,
    float t1,
    float angle,
    short x,
    short y,
    short width,
    short height,
    unsigned int colour0,
    unsigned int colour1,
    unsigned int colour2,
    unsigned int colour3,
    unsigned int depth
);
void func_L01_00DF0740__game(
    unsigned short x,
    unsigned short y,
    short width,
    short height,
    unsigned int colour,
    unsigned int depth
);
void func_L01_00DEFEB0__game(unsigned int count, gaddr points, unsigned int depth);
void func_L01_00DF0318__game(
    unsigned int count, gaddr points, unsigned int colour, unsigned int depth
);

/* ---- What it sets ---- */

/* SYSTEM_UploadMatrix. */
void func_L01_00DECAC8(int slot, gaddr matrix) {
    rac5_take_matrix(slot, matrix);
    func_L01_00DECAC8__game(slot, matrix);
}

/* SYSTEM_ActivateMicrocode: the levels' and the menu's. */
int func_L01_00DED088(int program) {
    rac5_take_program(program);
    rac5_draw.sending_data = 1;
    const int changed = func_L01_00DED088__game(program);
    rac5_draw.sending_data = 0;

    return changed;
}

int func_L00_00F9ED60(int program) {
    rac5_take_program(program);
    rac5_draw.sending_data = 1;
    const int changed = func_L00_00F9ED60__game(program);
    rac5_draw.sending_data = 0;

    return changed;
}

/* The loaded module's vertex program for flat things in 2D. */
static void activate_2d(void) {
    if (openrac_game_loaded_overlay() == RAC5_MENU) {
        func_L00_00F9ED60(RAC5_PROGRAM_2D);
    } else {
        func_L01_00DED088(RAC5_PROGRAM_2D);
    }
}

/* SYSTEM_SetAlphaTestMode. */
void func_L01_00DED370(unsigned char on, unsigned char reference, unsigned int compare) {
    rac5_take_alpha_test(on, reference, compare);
    func_L01_00DED370__game(on, reference, compare);
}

/* SYSTEM_SetDepthTestMode. */
void func_L01_00DED490(int on, int compare) {
    rac5_take_depth_test(on, compare);
    func_L01_00DED490__game(on, compare);
}

/* SYSTEM_SetDepthWrite. */
void func_L01_00DED7E8(int on) {
    rac5_take_depth_write(on);
    func_L01_00DED7E8__game(on);
}

/* image_upload. */
void func_L01_00DEF0D0(gaddr list, gaddr image, unsigned int place, unsigned int palette_place) {
    rac5_take_texture(image);
    rac5_draw.sending_data = 1;
    func_L01_00DEF0D0__game(list, image, place, palette_place);
    rac5_draw.sending_data = 0;
}

/* TEXMGR_SetActiveTextureFromRenderTarget. */
void func_L01_00DEDFD8(gaddr target, int palette) {
    rac5_take_drawn_texture();
    func_L01_00DEDFD8__game(target, palette);
}

/* ---- What it draws in 2D ---- */

/* UTIL_DrawTexturedRect. */
void func_L01_00DEF400(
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

        activate_2d();
        rac5_draw_textured_rect(
            x, y, width, height, texels, colour, depth, GREF(uint8_t, BLEND_ENABLED)
        );

        return;
    }

    func_L01_00DEF400__game(x, y, width, height, s0, t0, s1, t1, colour, depth);
}

/* DrawRotatedTexturedRectangle, as the decompilation calls it. */
void func_L01_00DEF930(
    float s0,
    float t0,
    float s1,
    float t1,
    float angle,
    short x,
    short y,
    short width,
    short height,
    unsigned int colour0,
    unsigned int colour1,
    unsigned int colour2,
    unsigned int colour3,
    unsigned int depth
) {
    if (rac5_draw_native()) {
        const float texels[4] = {s0, t0, s1, t1};
        const uint32_t colours[4] = {colour0, colour1, colour2, colour3};

        activate_2d();
        rac5_draw_turned_rect(
            x, y, width, height, texels, angle, colours, depth, GREF(uint8_t, BLEND_ENABLED)
        );

        return;
    }

    func_L01_00DEF930__game(
        s0, t0, s1, t1, angle, x, y, width, height, colour0, colour1, colour2, colour3, depth
    );
}

/* UTIL_DrawFlatShadedRect. */
void func_L01_00DF0740(
    unsigned short x,
    unsigned short y,
    short width,
    short height,
    unsigned int colour,
    unsigned int depth
) {
    if (rac5_draw_native()) {
        activate_2d();
        rac5_draw_flat_rect(x, y, width, height, colour, depth, GREF(uint8_t, BLEND_ENABLED));

        return;
    }

    func_L01_00DF0740__game(x, y, width, height, colour, depth);
}

/* DrawColoredVertexRun: a strip of points, each a colour and a place. */
void func_L01_00DEFEB0(unsigned int count, gaddr points, unsigned int depth) {
    if (rac5_draw_native()) {
        enum {
            POINT_BYTES = 0x10,
            POINT_PLACE = 4
        };

        activate_2d();

        if (points != 0) {
            rac5_draw_run(
                points + POINT_PLACE,
                points,
                POINT_BYTES,
                count,
                0,
                depth,
                GREF(uint8_t, SMOOTH_EDGES)
            );
        }

        return;
    }

    func_L01_00DEFEB0__game(count, points, depth);
}

/* The same in one colour. */
void func_L01_00DF0318(unsigned int count, gaddr points, unsigned int colour, unsigned int depth) {
    if (rac5_draw_native()) {
        game_dlib_displist_set_texture_state__FP13DLIB_DISPLISTiUlUlUlUl(
            GREF(gaddr, RAC5_CURRENT_LIST), 1, 0, 1, 0x44, 0x7F00000000u
        );
        activate_2d();
        rac5_draw_run(
            points, 0, sizeof(float[3]), count, colour, depth, GREF(uint8_t, SMOOTH_EDGES)
        );

        return;
    }

    func_L01_00DF0318__game(count, points, colour, depth);
}
