/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors */
#ifndef OPENRAC_RAC3_MP_PING_H
#define OPENRAC_RAC3_MP_PING_H

#include <stdint.h>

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
const char* mp_hud_caption(const MpHud* hud, int id, const char* fallback);
void mp_hud_icon(mp_ping_marker draw, int texture, uint32_t colour, float x, float y, float size);
void mp_chat_view(int local, const MpHud* hud);
void mp_ping_view(int map, int local, const MpHud* hud);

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
    float eye[3], forward[3], left[3], up[3], tx, ty, width, height, side;
} PingCamera;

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
