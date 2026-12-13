/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Ratchet & Clank: a camera given from outside, for looking at one exact view (OPENRAC_CAMERA,
 * docs/port/DEBUGGING.md; port/tools/regress routes' "camera").
 *
 * Every view the game draws with is built by BuildViewMatrices (func_001F2608; US FUN_001f2260):
 * from the camera block's eye (0x187040 + 0x140) and rotation rows forward, left, up (0x187390)
 * it makes the view, the clip and cull matrices and the sky's view, and the window reads the same
 * eye and rows for the world it draws itself (game_state.cpp). A player's report gives the eye
 * and the forward the debug drawer showed; turning the right stick to it is never exact. With
 * OPENRAC_CAMERA=X,Y,Z,FX,FY,FZ the eye and rows are written right before each build, so the
 * game's matrices, the sky and the window's world all see that camera. The rows are made without
 * roll, as the follow camera's are: left is the world's up crossed with forward, up is forward
 * crossed with left. The game's logic reads the rows too (the hero walks along the view), so
 * this is a debugging switch only, applied in a level only (the menus' panel views are built here
 * too); unset, the build runs as the game wrote it.
 *
 * A mod's camera (interface 1.12, openrac_api.camera_set) is written the same way, in the level's
 * own context only (not under the pause menu, whose camera is its own), until the mod lets it go
 * or the level goes. The camera the game made itself is kept first (openrac_api.camera_view).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openrac/host_env.h"
#include "rac1.h"

/* The camera block's eye and its rotation rows (the file comment). */
#define CAMERA_POS RAC1_ADDR(0x00187180u)
#define CAMERA_ROWS RAC1_ADDR(0x00187390u)
/* The moby context (world.c's): 0 the level's, 1 the pause menu's. */
#define CONTEXT OPENRAC_LDATA(0, RAC1_LADDR(00, 0x0015F808u))
/* The level's game mode: 0 play, 3 paused. */
#define LEVEL_MODE OPENRAC_LDATA(0, RAC1_LADDR(00, 0x0015F6A8u))

/* The mod's camera, and the game's own as it made it before the last build. */
static struct {
    int on;                 /* a mod's camera is held */
    uint32_t loads;         /* the program load it was set in */
    float eye[3], rows[12]; /* its eye, and its rows of four floats */
} mod_camera;

/* A developer camera (OPENRAC_CAMERA) is held now: its eye and rows are written over the game's. */
static int debug_camera_on = 0;

/* Whether the view build writes a camera other than the game's (a mod's camera_set, or the debug
 * camera): the picture then looks from a place the game's zone visibility was not made for. */
int rac1_camera_overridden(void) {
    return rac1_level_running() && (mod_camera.on || debug_camera_on);
}

/* The camera the game made itself at the last build, for openrac_api.camera_view. */
static struct {
    int seen;              /* a build has run in a level */
    uint32_t loads;        /* the program load it ran in */
    float eye[3], rows[9]; /* its eye, and its rows of three floats */
} game_camera;

int rac1_camera_set(const float eye[3], const float rows[9]) {
    /* No eye or rows lets the mod's camera go. */
    if (eye == NULL || rows == NULL) {
        mod_camera.on = 0;
        return 1;
    }

    /* Outside a level there is no camera to set. */
    if (!rac1_level_running()) {
        return 0;
    }

    memcpy(mod_camera.eye, eye, sizeof(mod_camera.eye));

    /* Each row of three floats goes into the game's row of four, the fourth 0. */
    for (int i = 0; i < 3; ++i) {
        memcpy(mod_camera.rows + 4 * i, rows + 3 * i, 3 * sizeof(float));
        mod_camera.rows[4 * i + 3] = 0.0f;
    }

    mod_camera.loads = rac1_program_loads();
    mod_camera.on = 1;

    return 1;
}

int rac1_camera_view(float eye[3], float rows[9]) {
    /* No level, no camera seen yet, or one from the program before: nothing to give. */
    if (!rac1_level_running() || !game_camera.seen || game_camera.loads != rac1_program_loads()) {
        return 0;
    }

    memcpy(eye, game_camera.eye, sizeof(game_camera.eye));
    memcpy(rows, game_camera.rows, sizeof(game_camera.rows));

    return 1;
}

#if !RAC1_OMIT(level_camera_shake)
/* gCameraLvl's shake channels (CameraSystem.shake at +0x160, a CameraShake of 0x10 bytes:
 * amplitude, offset, frames, frames_max). The game's apply_camera_shake reads them each frame. */
#define LEVEL_SHAKE OPENRAC_LDATA(0, RAC1_LADDR(00, 0x00166EE0u))
/* frame_scale (D_0015EE60): the factor the game's scale_ticks multiplies a countdown by. */
#define FRAME_SCALE RAC1_ADDR(0x0015EE60u)

int rac1_camera_shake(int channel, float amplitude, int frames) {
    /* Only the two channels, an amplitude from 0 to 1 and at most 600 frames are taken. */
    if (!rac1_level_running() || (channel != 0 && channel != 1)
        || !(amplitude >= 0.0f && amplitude <= 1.0f) || frames < 0 || frames > 600) {
        return 0;
    }
    /* scale_ticks (func_001F9850): n * frame_scale + 0.5, truncated, as the game's own calls get
     * it. */
    const int ticks = (int)openrac_f2i(0.5f + (float)frames * GREF(float, FRAME_SCALE));
    const gaddr base = LEVEL_SHAKE + 0x10u * (unsigned)channel;

    /* What the game's own trigger writes (moby_ground_collision.c:2877), and frames_max, which the
     * game's apply sets to the countdown on its first frame anyway. */
    GREF(float, base) = amplitude;
    GREF(int, base + 8u) = ticks;
    GREF(int, base + 12u) = ticks;

    return 1;
}
#else
int rac1_camera_shake(int channel, float amplitude, int frames) {
    (void)channel;
    (void)amplitude;
    (void)frames;
    return 0; /* this version's level camera address is not verified (rac1_version.h) */
}
#endif

/* OPENRAC_CAMERA's views: one for the whole run (X,Y,Z,FX,FY,FZ), or a list "cN@view;cN@view..."
 * where each holds from N window frames after control till the next (the renderer tests' routes
 * look at one thing after another). */
#define CAMERA_VIEWS 512

/* The parsed views of OPENRAC_CAMERA, in the order given, and how many; read once on the game's
 * thread. */
static struct {
    long from;              /* the frame after control it holds from, 0 always */
    float eye[3], rows[12]; /* its eye, and its rows of four floats */
} camera_views[CAMERA_VIEWS];

static int camera_view_count = 0;

/* Adds the view "X,Y,Z,FX,FY,FZ" in `text`, held from `from` frames after control (0: always).
 * Returns 0 when the list is full or the text is not a view with a level forward. */
static int read_view(const char* text, long from) {
    float eye[3], f[3];

    /* Six numbers: the eye and the forward. */
    if (camera_view_count >= CAMERA_VIEWS
        || sscanf(text, "%f,%f,%f,%f,%f,%f", &eye[0], &eye[1], &eye[2], &f[0], &f[1], &f[2]) != 6) {
        return 0;
    }

    const float n = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    const float h = sqrtf(f[0] * f[0] + f[1] * f[1]);

    /* A forward straight up or down leaves left undefined, as it does for the game's camera. */
    if (!(n > 0.0f && h > 0.0f)) {
        return 0;
    }

    const float fw[3] = {f[0] / n, f[1] / n, f[2] / n};
    const float l[3] = {-f[1] / h, f[0] / h, 0.0f};

    const float u[3] =
        {fw[1] * l[2] - fw[2] * l[1], fw[2] * l[0] - fw[0] * l[2], fw[0] * l[1] - fw[1] * l[0]};
    float* rows = camera_views[camera_view_count].rows;

    memset(rows, 0, sizeof(camera_views[0].rows));
    /* Three rows of four floats: forward, left, up (the fourth of each 0). */
    memcpy(rows + 0, fw, sizeof(fw));
    memcpy(rows + 4, l, sizeof(l));
    memcpy(rows + 8, u, sizeof(u));
    memcpy(camera_views[camera_view_count].eye, eye, sizeof(eye));
    camera_views[camera_view_count].from = from;
    camera_view_count++;

    return 1;
}

/* BuildViewMatrices: the game's camera kept, then a mod's or a developer's written over it, then
 * the build. */
void func_001F2608(void) {
    static int read = 0;

    /* OPENRAC_CAMERA is read at the first build only. */
    if (!read) {
        read = 1;
        const char* v = openrac_env_string("OPENRAC_CAMERA");

        /* One view per ';'-separated entry; the loop ends after the last. */
        for (const char* at = v; at && *at;) {
            long from = 0;
            const char* view = at;

            /* "cN@": the frame after control from which the view holds. */
            if (*at == 'c') {
                char* end = NULL;

                from = strtol(at + 1, &end, 10);
                view = (end && *end == '@') ? end + 1 : at;
            }

            read_view(view, from);
            at = strchr(at, ';');
            at = at ? at + 1 : NULL;
        }
    }
    /* The view held now: the last whose frame has come. */
    const long since = camera_view_count > 0 ? openrac_game_since_control() : -1;
    int on = 0;

    float eye[3], rows[12];

    /* Each view in turn; the last that has started is the one held. */
    for (int i = 0; i < camera_view_count; ++i) {
        /* Views are in frame order, so the last one that has started wins. */
        if (camera_views[i].from == 0 || (since >= 0 && since >= camera_views[i].from)) {
            memcpy(eye, camera_views[i].eye, sizeof(eye));
            memcpy(rows, camera_views[i].rows, sizeof(rows));
            on = 1;
        }
    }

    debug_camera_on = on;

    /* The level's own camera (not the pause menu's), as the game made it; then a mod's over it. */
    if (openrac_guest_overlay() >= 0 && rac1_level_running() && GREF(int, CONTEXT) == 0) {
        const float* pos = (const float*)G(OPENRAC_DATA(CAMERA_POS));
        const float* r = (const float*)G(OPENRAC_DATA(CAMERA_ROWS));

        memcpy(game_camera.eye, pos, sizeof(game_camera.eye));

        /* Each row's first three floats. */
        for (int i = 0; i < 3; ++i) {
            memcpy(game_camera.rows + 3 * i, r + 4 * i, 3 * sizeof(float));
        }

        game_camera.loads = rac1_program_loads();
        game_camera.seen = 1;

        /* A mod's camera set before the program changed is the level's before, so it goes. */
        if (mod_camera.on && mod_camera.loads != game_camera.loads) {
            mod_camera.on = 0;
        }

        /* Only in play: the pause menu sets itself up from the camera it finds. */
        if (mod_camera.on && GREF(int, LEVEL_MODE) == 0) {
            float* p = (float*)G(OPENRAC_DATA(CAMERA_POS));
            float* w = (float*)G(OPENRAC_DATA(CAMERA_ROWS));

            memcpy(p, mod_camera.eye, sizeof(mod_camera.eye));

            /* Each row's first three floats, over the game's. */
            for (int i = 0; i < 3; ++i) {
                memcpy(w + 4 * i, mod_camera.rows + 4 * i, 3 * sizeof(float));
            }
        }
    }

    /* Only in a level: the boot program's title and menus build their own views here too. */
    if (on && openrac_guest_overlay() >= 0) {
        float* pos = (float*)G(OPENRAC_DATA(CAMERA_POS));
        float* r = (float*)G(OPENRAC_DATA(CAMERA_ROWS));

        memcpy(pos, eye, sizeof(eye));

        /* Each row's first three floats, over the game's. */
        for (int i = 0; i < 3; ++i) {
            memcpy(r + 4 * i, rows + 4 * i, 3 * sizeof(float));
        }
    }

    func_001F2608__game();
}
