/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors */
#ifndef OPENRAC_RAC3_MP_PING_H
#define OPENRAC_RAC3_MP_PING_H

#include <stdint.h>

#include "openrac/guest.h"
#include "rac3_coll_line.h"

/* Borrowed only during one map's reticle pass. */
typedef void (*mp_ping_marker)(int, float, float);
typedef int (*mp_ping_font)(int);
typedef void (*mp_ping_print)(
    float, float, float, float, int, int, int, int, int, unsigned long long, float, float
);

/* These are all copies in the currently resident map. */
typedef struct {
    mp_ping_marker marker;
    mp_ping_font font;
    mp_ping_print print;
    int (*width)(int, int, float);
    int (*text)(int);
    int (*team)(int);
    void (*box)(int, int, int, int, unsigned long long);
} MpHud;

int mp_hud_size(float* w, float* h);
/* How far the HUD's sides lie outside a view `width` pixels wide: the player's "HUD: Edges" in a
 * picture wider than 4:3, and 0 in a view that has only part of the picture's width. */
float mp_hud_side(float width);
/* The visible element `id` of a GUI page, 0 for none. */
uint32_t mp_hud_element(uint32_t page, uint32_t id);
const char* mp_hud_caption(const MpHud* hud, int id, const char* fallback);
void mp_hud_icon(mp_ping_marker draw, int texture, uint32_t colour, float x, float y, float size);
/* Mark only visible directional widgets in this player's view. */
void mp_hud_radar(int local, const MpHud* hud);

/* Add a team badge to a name the map has just printed with its current font. */
void mp_hud_name(
    const MpHud* hud,
    float x,
    float y,
    float scale,
    uint32_t ink,
    uint32_t text,
    int length,
    int align
);
void mp_chat_view(int local, const MpHud* hud);
void mp_ping_view(int map, int local, const MpHud* hud);
/* The way from the pause menu to the multiplayer settings (mp_pause_hud.c), in local play too.
 * mp_pause_pads notes the button's presses, once an update; mp_pause_view opens the settings when
 * player `local` has pressed it. mp_pause_waits returns 1 until mp_pause_draw has drawn the line
 * that names it, over the darkened view. */
void mp_pause_pads(void);
void mp_pause_view(int local, const MpHud* hud);
int mp_pause_waits(void);
void mp_pause_draw(void);
/* Returns the pad of local player `local` while their pause menu is up in a match, 0 otherwise
 * (mp_fixes.c). */
gaddr rac3_mp_paused_pad(int local);

enum {
    PING_SLOTS = 24,
    PING_LIMIT = 3,
    PING_LIFE_MS = 6000,
    PING_SCALE = 32
};

typedef struct {
    uint16_t xyz[3];
} PingPoint;

typedef struct {
    PingPoint point;
    int32_t session;
    int id, kind;
    int64_t expires;
} PingMarker;

typedef struct {
    float eye[3], forward[3], left[3], up[3], tx, ty, width, height;
    float side, out;          /* How far the HUD, and the world, go on past the view's sides. */
    float corner_x, corner_y; /* The view's top left in the picture. */
    int split;                /* One of two players' views. */
} PingCamera;

/* Returns map `map`'s own line query, bounded to the scratchpad, or NULL for no map. */
rac3_coll_line_fn mp_ping_line(int map);
/* The collision function is the loaded map's bounded wrapper. */
int mp_ping_camera(PingCamera* camera);
int mp_ping_trace(const PingCamera* camera, rac3_coll_line_fn line, int skip, PingPoint* point);
void mp_ping_draw(
    const PingCamera* camera,
    const PingMarker* markers,
    int64_t now,
    int selection,
    int touch,
    const MpHud* hud
);

#endif
