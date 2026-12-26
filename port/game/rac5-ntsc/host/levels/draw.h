/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What Size Matters draws its meshes with. The game has one small graphics library that every drawing
 * function goes through: matrices, lights, a material, a vertex program. draw_state.c listens to it and keeps
 * the state here; draw_meshes.c and draw_particles.c take the meshes where the game draws them, draw_2d.c the text,
 * the pictures and the rectangles; mesh_strips.cpp makes a frame of them for the window (openrac/frame.h). Nothing here reads the lists
 * that the game writes for the console's graphics chip.
 *
 * The executable's functions have their own names, a level's have the name of the first level that has them, mostly
 * LEVEL_01. The other levels have the same ones at other addresses, and run the same C. */
#ifndef RAC5_DRAW_H
#define RAC5_DRAW_H

#include <stdint.h>

#include "openrac/guest.h"
#include "openrac/material.h"
#include "openrac/ui_item.h"

#ifdef __cplusplus
extern "C" {
#endif

/* LEVEL_01's data at `offset` of its module, in the level that is loaded. */
#define RAC5_LEVEL_DATA(offset) OPENRAC_LDATA(1, 0x00D4B380u + (offset))

/* The game's vertex programs that draw meshes, by its own numbers (PS2_MICROCODE), as families: which form
 * the mesh's data has. */
enum {
    RAC5_MESH_NONE = -1, /* no mesh: 2D, particles, or a program not known here */
    RAC5_MESH_STATIC,    /* the level and its fixed parts */
    RAC5_MESH_SKINNED,   /* characters */
    RAC5_MESH_SHRUB,     /* small plants */
    RAC5_MESH_TIE        /* props, crates and light models */
};

#define RAC5_BONES 6

/* The rows of rac5_draw_state::light. A static mesh has a point light, its colour and a tint where the others
 * have their second and third lights and the ambient colour. */
enum {
    RAC5_LIGHT_DIRECTIONS = 0, /* three rows: the x of each light, the y, the z */
    RAC5_LIGHT_COLOURS = 3,    /* three rows */
    RAC5_LIGHT_AMBIENT = 6,
    RAC5_LIGHT_POINT = 4,        /* its place and falloff */
    RAC5_LIGHT_POINT_COLOUR = 5, /* its colour, and the scale of the mesh's positions */
    RAC5_LIGHT_ROWS = 7
};

typedef struct rac5_bone {
    float matrix[4][4];
    float inverse_scale[4];
} rac5_bone;

/* What the next mesh is drawn with. Matrices are four columns. */
typedef struct rac5_draw_state {
    int mesh;         /* RAC5_MESH_* */
    int one_bone;     /* skinned: a vertex follows one bone */
    int projected;    /* the mesh is drawn again, with a texture projected on it */
    int target_width; /* of the picture that is drawn to, in pixels */

    float world[4][4];
    float view[4][4];
    float projection[4][4];
    float screen[4][4]; /* onto the chip's coordinates: from the projection, or from 2D pixels */
    float normal_scale[4];
    float uv[4]; /* scale, then offset */
    float light[RAC5_LIGHT_ROWS][4];
    float added[4];
    float tint[4];
    rac5_bone bones[RAC5_BONES];

    /* The part of the colour that fog leaves, in 255ths: `base` plus `slope` over the depth. */
    float fog_base;
    float fog_slope;
    uint32_t fog_colour;

    /* The blend's words are the game's own (rac5_draw_material); a picture without pixels is one that the game
     * drew itself. */
    uint64_t blend;
    int alpha_test; /* on */
    int alpha_reference;
    int alpha_compare;
    int depth_test; /* on */
    int depth_compare;
    int depth_write;
    int clamp_u;
    int clamp_v;
    openrac_game_ui_image image;

    int sending_data; /* what the list takes now is a texture or a program, not a mesh */
} rac5_draw_state;

/* The state, as the game has set it so far. */
extern rac5_draw_state rac5_draw;

/* Nonzero when the window takes meshes: they are drawn from the game's data, not by its own lists. */
int rac5_draw_native(void);

/* The material that the state makes, for a mesh that is `textured` and `blended`. */
openrac_material rac5_draw_material(const rac5_draw_state* state, int textured, int blended);

/* Copies `count` rows of four numbers from the game. */
void rac5_copy_rows(float (*out)[4], gaddr from, int count);

/* Puts four numbers into a row. */
void rac5_set_row(float out[4], float x, float y, float z, float w);

/* The four numbers of colour `word`, its lowest byte first, each times `scale`. */
void rac5_unpack_colour(float out[4], uint32_t word, float scale);

/* What a function that draws by itself sets in place of the game's library. */
void rac5_take_lights(gaddr block);
void rac5_take_prepared_matrix(gaddr packet);

/* The width and the height of the picture that the player sees, in pixels. The pictures that the game draws for its
 * own use (shadows, glow) are smaller. */
#define RAC5_SCREEN_WIDTH 512
#define RAC5_SCREEN_HEIGHT 416

/* mesh_strips.cpp */

/* Draws the block of geometry at `data`, `bytes` long, with the state as it is. */
void rac5_draw_mesh(gaddr data, uint32_t bytes);

/* A vertex of a particle, as the game keeps it. */
typedef struct rac5_particle_vertex {
    float uv[4];
    float colour[4]; /* 0 to 255, 0x80 the full colour */
    float position[4];
} rac5_particle_vertex;

/* How the vertices of a batch of particles make triangles. */
enum {
    RAC5_TRIANGLES,
    RAC5_STRIP,
    RAC5_FAN
};

/* Draws `count` particle vertices with the state's world matrix, texture coordinates and material, each colour
 * times `colour`; `smooth` 0: a triangle has the colour of its last vertex. */
void rac5_draw_particles(
    const rac5_particle_vertex* vertices,
    int count,
    int shape,
    const float colour[4],
    int smooth,
    int textured,
    int blended
);

/* Draws a quad of the 2D layer: over the meshes drawn so far, or under all of them when it is `behind`. */
void rac5_draw_item(const openrac_game_ui_item* item, int behind);

/* Hands the frame to the window: the game has drawn everything. */
void rac5_draw_frame_done(void);

/* Forgets what was drawn since the last frame: the game starts its frame again. */
void rac5_draw_frame_dropped(void);

/* The camera of the last frame handed over. 0 when there was none. */
int rac5_draw_camera(float view[4][4], float projection[4][4]);

/* draw_film.c */

/* Starts the frame with the film's picture, when one was decoded since the last frame: 1 then, 0 without. */
int rac5_film_begin(void);

/* Puts a quad of the 2D layer where it is seen over a film. */
void rac5_film_place(openrac_game_ui_item* item);

/* Darkens the frame as much as the game does. */
void rac5_film_end(void);

/* draw_2d.c */

/* Draws `count` particle vertices that are in 2D pixels, their texture coordinates in texels. */
void rac5_draw_flat_particles(
    const rac5_particle_vertex* vertices,
    int count,
    int shape,
    int smooth,
    int textured,
    int blended
);

#ifdef __cplusplus
}
#endif

#endif /* RAC5_DRAW_H */
