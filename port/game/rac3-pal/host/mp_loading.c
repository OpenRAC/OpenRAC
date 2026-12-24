/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A match's LOADING screen (level 39's func_L39_0067A4E0). The front end draws it over the game's
 * own sliding picture, in the window's whole width; without the front end the game draws its own.
 * And the picture that slides behind the small LOADING box between two programs. */
#include <math.h>
#include <rac3_version.h>
#include <stdint.h>
#include <string.h>

#include "exec.h"
#include "mp/game_protos.h"
#include "mp_front.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

/* The view of the frame, and the one the screen gives it. */
#define VIEW_PLACE OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024DE00u))
#define VIEW_ROWS OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024DE20u))
#define SCREEN_PLACE OPENRAC_LDATA(39, RAC3_LADDR(39, 0x00352D00u))
#define SCREEN_ANGLES OPENRAC_LDATA(39, RAC3_LADDR(39, 0x00352D10u))
#define SCREEN_MAP OPENRAC_LDATA(39, RAC3_LADDR(39, 0x00352CECu))
/* How dark the sliding picture is, 0 to 1. */
#define SCREEN_DARK OPENRAC_LDATA(39, RAC3_LADDR(39, 0x002466E4u))

/* The sliding picture: where its two copies stand, each two screens wide. */
#define SLIDE_FIRST OPENRAC_LDATA(39, RAC3_LADDR(39, 0x00246674u))
#define SLIDE_SECOND OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024D000u))
#define SLIDE_COLOUR 0x69696969u
#define SLIDE_TEXELS 0x100

/* The picture behind the LOADING box between two programs: where its two copies stand, how far
 * they move in a frame, and whether the second one has its place yet. The core and level 39 have
 * a copy of the code and of these each. */
typedef struct box_slide {
    gaddr first;
    gaddr second;
    gaddr second_placed;
    gaddr step;
} box_slide;

typedef void (*draw_quad)(
    int, int, int, int, unsigned long long, unsigned long long, float, float, float, float
);

/* The sizes of the game's picture. */
#define PICTURE_WIDTH RAC3_MADDR(0x00240300u)
#define PICTURE_HEIGHT RAC3_MADDR(0x00240304u)

/* The first of the maps' pictures. */
#define MAP_PICTURES 0x1A

/* Whether a window wider than 4:3 shows the left of a sliding picture whose first copy starts at
 * `left`: where the game's two copies leave a gap right after one has gone round. Only then does a
 * third go there. A 2D place is 16 bits, so a copy that far left with no gap to fill would come back
 * in at the right, over the others. */
static int gap_at_left(float left) {
    const float beside = (openrac_game_picture_wider() - 1.0f) * 0.5f;

    return left > -beside * (float)GREF(int32_t, PICTURE_WIDTH);
}

/* Moves and draws the sliding picture `texture`, and a third copy in a gap at its left. */
void mp_func_L39_006793D8(int texture) {
    rac3_front_spread(1);
    mp_func_L39_006793D8__game(texture);

    if (texture >= 0) {
        const float first = GREF(float, SLIDE_FIRST), second = GREF(float, SLIDE_SECOND);
        const float wide = 2.0f * (float)GREF(int32_t, PICTURE_WIDTH);
        const float left = fminf(first, second);

        if (gap_at_left(left)) {
            mp_func_L39_0058B9F8(
                0,
                0,
                SLIDE_TEXELS,
                SLIDE_TEXELS,
                SLIDE_COLOUR,
                mp_func_L39_00589890(texture),
                left - wide,
                0.0f,
                wide,
                (float)GREF(int32_t, PICTURE_HEIGHT)
            );
        }
    }

    rac3_front_spread(0);
}

/* Draws a third copy of the box's picture to the left of where the game is about to put the other
 * two, when they leave the same gap. */
static void draw_box_copy(const box_slide* slide, draw_quad draw, const uint64_t textures[2][2]) {
    const float wide = (float)GREF(int32_t, PICTURE_WIDTH);
    const float half = (float)GREF(int32_t, PICTURE_HEIGHT) * 0.5f;
    const float copy = 2.0f * wide;
    const float step = GREF(float, slide->step);
    float first = GREF(float, slide->first) + step;
    float second = (GREF(int32_t, slide->second_placed) ? GREF(float, slide->second) : copy) + step;

    /* As the game does it: a copy that has left goes behind the other. */
    if (fabsf(first) > copy) {
        first = second + copy;
    }
    if (fabsf(second) > copy) {
        second = first + copy;
    }

    const float left = fminf(first, second) - copy;

    if (!gap_at_left(left + copy)) {
        return;
    }

    for (int row = 0; row < 2; row++) {
        for (int column = 0; column < 2; column++) {
            draw(
                0,
                0,
                SLIDE_TEXELS,
                SLIDE_TEXELS,
                SLIDE_COLOUR,
                textures[row][column],
                left + wide * (float)column,
                half * (float)row,
                wide,
                half
            );
        }
    }
}

/* The box's picture in the core, then the dark over it and the box. */
void mp_func_00297978(void) {
    const box_slide slide = {
        RAC3_MADDR(0x00243AA4u),
        RAC3_MADDR(0x00244658u),
        RAC3_MADDR(0x0024465Cu),
        RAC3_MADDR(0x00243AA8u),
    };
    const uint64_t textures[2][2] = {
        {(uint64_t)mp_func_0027E360(0x2D), (uint64_t)mp_func_0027E360(0x2C)},
        {(uint64_t)mp_func_0027E360(0x2F), (uint64_t)mp_func_0027E360(0x2E)},
    };

    draw_box_copy(&slide, mp_func_0027F5E8, textures);
    mp_func_00297978__game();
}

/* The same in level 39, which stands there after a match. */
void mp_func_L39_00679630(void) {
    const box_slide slide = {
        OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024667Cu)),
        OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024D010u)),
        OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024D014u)),
        OPENRAC_LDATA(39, RAC3_LADDR(39, 0x00246680u)),
    };
    const uint64_t textures[2][2] = {
        {(uint64_t)mp_func_L39_00589890(0x2D), (uint64_t)mp_func_L39_00589890(0x2C)},
        {(uint64_t)mp_func_L39_00589890(0x2F), (uint64_t)mp_func_L39_00589890(0x2E)},
    };

    draw_box_copy(&slide, mp_func_L39_0058B9F8, textures);
    mp_func_L39_00679630__game();
}

/* Draws a frame of LOADING. */
void mp_func_L39_0067A4E0(void) {
    if (!rac3_front_loads()) {
        mp_func_L39_0067A4E0__game();
        return;
    }

    /* The game's own frame: the view, its picture and the dark over it. */
    mp_func_L39_00590CD8(VIEW_ROWS, SCREEN_ANGLES);
    memcpy(G(VIEW_PLACE), G(SCREEN_PLACE), 16);
    mp_func_L39_00586108();
    mp_func_L39_00589538(1);
    mp_func_L39_006793D8(GREF(int32_t, SCREEN_MAP) + MAP_PICTURES);
    rac3_front_spread(1);
    mp_func_L39_0058B1B8(0, 0, 0, (int)(GREF(float, SCREEN_DARK) * 128.0f));
    rac3_front_spread(0);

    rac3_front_draw_loading();

    mp_func_L39_00589668();
}
