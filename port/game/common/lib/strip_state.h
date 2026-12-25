/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The state a game's world strips are drawn with (seas, liquids, glints: openrac_frame_strip), and
 * its quads (world_quad.h), followed where the game sets it, as ui_state.h follows the 2D layer's. A game's strip routine
 * is wrapped to hand its vertices to openrac_strip_draw, which records them with what holds then.
 */
#ifndef OPENRAC_LIB_STRIP_STATE_H
#define OPENRAC_LIB_STRIP_STATE_H

#include <stdint.h>

#include "openrac/guest.h"
#include "openrac/material.h"
#include "openrac/ui_item.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The first word of the block a game sends its strip program its view with (documented: the VIF
 * code of twelve rows of four floats, to the program's address 0x3A4). */
#define OPENRAC_STRIP_VIEW_CODE 0x6C0C43A4u
/* The rows of that block. */
#define OPENRAC_STRIP_VIEW_ROWS 12u

/* The settings something is drawn with, as the game's words. */
typedef struct openrac_strip_settings {
    uint64_t texture;
    uint64_t clamp;
    uint64_t filter;
    uint64_t blend;
    uint64_t tests;
    uint64_t depth;
} openrac_strip_settings;

/* The settings the game has set for what it draws next. */
openrac_strip_settings openrac_strip_state_now(void);

/* Reads `from` into `material`: 0 when a setting names an operand that does not exist or keeps to a
 * part of the texture, which nothing of the games does. */
int openrac_strip_material(const openrac_strip_settings* from, openrac_material* material);

/* The game sets `name` to `word` for the strips it draws next (openrac_ui_state_set tells of every
 * one). */
void openrac_strip_state_set(uint32_t name, uint64_t word);

/* The game sends the picture whose texels are at `pixels` to the place its last settings gave
 * (openrac_ui_state_sent). */
void openrac_strip_state_picture(gaddr pixels);

/* The game sends its strip program the view whose rows are at `rows` (openrac_ui_state_sent). */
void openrac_strip_state_view(gaddr rows);

/* The game gives its strip program the fog line `fog`: slope, offset, far and near F. */
void openrac_strip_state_fog(const float fog[4]);

/* What an openrac_strip_image finds. */
enum {
    OPENRAC_STRIP_NO_IMAGE = 0, /* it is not in the game's memory */
    OPENRAC_STRIP_IMAGE = 1,    /* the image filled in */
    OPENRAC_STRIP_PICTURE = 2,  /* the picture drawn so far, the coordinates a place in it */
};

/* Finds the image of the game's texture word `texture`. */
typedef int (*openrac_strip_image)(uint64_t texture, openrac_game_ui_image* image);

/* A strip of the game's: `count` vertices with their positions (three floats each), colours (a word
 * each) and texture coordinates (two floats each) at these addresses. `layer`: 0, or 1 for the
 * second layer of a pair, which has settings of its own. `cut`: the game's program cuts it at the
 * edges of the view. `flags`: more of openrac_frame_strip_desc's. */
typedef struct openrac_strip {
    int count;
    gaddr positions;
    gaddr colours;
    gaddr coordinates;
    int layer;
    int cut;
    uint32_t flags;
    openrac_strip_image image;
} openrac_strip;

/* Records `strip` at the anchor in effect with the state its layer has now. 1 when the window took
 * it; 0: the game draws it its own way. */
int openrac_strip_draw(const openrac_strip* strip);

/* Records the strip in the packet at `packet`, which a routine of the game made for its strip
 * program from vertices of its own; `vertices`: the packet its positions and colours are in, the
 * same one but for a second layer over the first's. As openrac_strip_draw. */
int openrac_strip_draw_sent(gaddr packet, gaddr vertices, int cut, openrac_strip_image image);

/* The packet after the one at `packet`. */
gaddr openrac_strip_next_packet(gaddr packet);

/* The image texture word `texture` names, its texels at `pixels` and its 32-bit palette at
 * `palette`: OPENRAC_STRIP_IMAGE, or OPENRAC_STRIP_NO_IMAGE when the word names no such image. */
int openrac_strip_paletted_image(
    uint64_t texture, uint32_t pixels, uint32_t palette, openrac_game_ui_image* image
);

/* The image texture word `texture` names when it is a picture of 32-bit texels the game sent itself
 * (openrac_strip_state_picture): OPENRAC_STRIP_IMAGE, or OPENRAC_STRIP_NO_IMAGE. */
int openrac_strip_sent_image(uint64_t texture, openrac_game_ui_image* image);

#ifdef __cplusplus
}
#endif

#endif
