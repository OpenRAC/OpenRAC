/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The view tests of the draw callbacks in a picture wider than the game's, what the games with the
 * same camera and view blocks share (rac1/host/wide_view.c says what the tests are, and why; rac2-ntsc/
 * host/wide_view.c). The includer defines WIDE_CAMERA, the camera block (+0x100 the cull matrix), and
 * WIDE_VIEW, the view block (+0x2C0 the clip constants' tangent, +0x2C8 and +0x2E0 its secant; the
 * vertical ones 4 bytes on), both as the loaded program's addresses, and wraps its list runners and
 * its sphere test with these. The view opens sideways by how much wider the picture is, and both
 * ways by how much the player's Field of View opens it (openrac_game_view_opened). A game whose view
 * may be wider than the picture's share (rac3's split screen) defines WIDE_PICTURE, that share.
 */
#ifndef OPENRAC_WIDE_VIEW_LISTS_H
#define OPENRAC_WIDE_VIEW_LISTS_H

#include <stdint.h>
#include <string.h>

#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "wide_view.h"

/* How many times wider than the game's the view being drawn is. */
#ifndef WIDE_PICTURE
#define WIDE_PICTURE openrac_game_picture_wider()
#endif

enum {
    WIDE_CULL_MATRIX = 0x100,  /* camera block: the cull matrix */
    WIDE_CLIP_TAN_X = 0x2C0,   /* view block: the clip constants' tangent ... */
    WIDE_CLIP_SEC_X = 0x2C8,   /* ... its secant ... */
    WIDE_CLIP_SCALE_X = 0x2E0, /* ... and the secant again (the sphere test's) */
    WIDE_CLIP_Y = 0x4,         /* each one's vertical one, next to it */
    WIDE_SLOTS = 8
};

/* Words opened for a test or a list's run: where, what they were, what they were set to. */
typedef struct {
    gaddr at[WIDE_SLOTS];     /* Where each word is in game memory. */
    uint32_t was[WIDE_SLOTS]; /* What each word held before. */
    uint32_t set[WIDE_SLOTS]; /* What each word was set to. */
    int count;                /* How many of the slots are in use. */
} wide_opened;

/* Reads the float at `at` in game memory. */
static float wide_get(gaddr at) {
    float f;

    memcpy(&f, G(at), 4);
    return f;
}

/* Sets the float at `at` in game memory to `value`, and keeps the word it held in `o`. */
static void wide_put(wide_opened* o, gaddr at, float value) {
    uint32_t bits;

    memcpy(&bits, &value, 4);
    o->at[o->count] = at;
    o->was[o->count] = GREF(uint32_t, at);
    o->set[o->count] = bits;
    GREF(uint32_t, at) = bits;
    o->count++;
}

/* Back as they were, those still as they were set (a test that set the view up again keeps it). */
static void wide_close_view(const wide_opened* o) {
    /* The words go back last first, so a word opened twice ends as it was before the first. */
    for (int i = o->count - 1; i >= 0; i--) {
        /* A word the game changed since keeps the game's value. */
        if (GREF(uint32_t, o->at[i]) == o->set[i]) {
            GREF(uint32_t, o->at[i]) = o->was[i];
        }
    }
}

/* The cull matrix opened `wider` times sideways and `taller` times up and down: the first terms of
 * each column (x) divided by one, the second terms (y) by the other. */
static void wide_open_matrix(wide_opened* o, float wider, float taller) {
    const gaddr matrix = (WIDE_CAMERA) + WIDE_CULL_MATRIX;

    o->count = 0;

    /* Each of the matrix's four columns is 16 bytes, its x term first and its y term next. */
    for (int column = 0; column < 4; column++) {
        const gaddr at = matrix + (gaddr)column * 16u;

        wide_put(o, at, wide_get(at) / wider);

        /* The y terms change only when the Field of View opens the view up and down. */
        if (taller > 1.0f) {
            wide_put(o, at + 4u, wide_get(at + 4u) / taller);
        }
    }
}

/* The clip constants opened as the matrix: each tangent times its factor, its secants the new
 * tangent's. */
static void wide_open_clip(wide_opened* o, float wider, float taller) {
    const gaddr view = WIDE_VIEW;

    float tan, sec;
    o->count = 0;
    wide_clip(wide_get(view + WIDE_CLIP_TAN_X), wider, &tan, &sec);
    wide_put(o, view + WIDE_CLIP_TAN_X, tan);
    wide_put(o, view + WIDE_CLIP_SEC_X, sec);
    wide_put(o, view + WIDE_CLIP_SCALE_X, sec);

    /* The vertical constants change only when the Field of View opens the view up and down. */
    if (taller > 1.0f) {
        wide_clip(wide_get(view + WIDE_CLIP_TAN_X + WIDE_CLIP_Y), taller, &tan, &sec);
        wide_put(o, view + WIDE_CLIP_TAN_X + WIDE_CLIP_Y, tan);
        wide_put(o, view + WIDE_CLIP_SEC_X + WIDE_CLIP_Y, sec);
        wide_put(o, view + WIDE_CLIP_SCALE_X + WIDE_CLIP_Y, sec);
    }
}

/* Whether every word `o` opened still holds what it was set to. */
static int wide_still_open(const wide_opened* o) {
    /* One word the game has changed since means the view is not the opened one any more. */
    for (int i = 0; i < o->count; i++) {
        /* This word no longer holds what it was set to. */
        if (GREF(uint32_t, o->at[i]) != o->set[i]) {
            return 0;
        }
    }

    return o->count > 0;
}

/* How many draw callback lists are running (a callback could run a list); how much wider than 4:3
 * the picture is while they do, and how much taller the Field of View makes it (asked once a run,
 * not at every test); the words opened for the whole run. */
static int g_lists;
static float g_wider = 1.0f;
static float g_taller = 1.0f;
static wide_opened g_list_matrix, g_list_clip;

/* How many times the view opens for the game fix `key`: sideways (the picture wider than 4:3, and
 * the player's Field of View), returned, and up and down (the Field of View alone), in `taller`;
 * 1 and 1 (the game's own view) while the player has it off. `*flag` is its flag, asked for the
 * first time. */
static float wide_wider_for(const unsigned char** flag, const char* key, float* taller) {
    /* The flag is looked up once, on the first call. */
    if (!*flag) {
        *flag = openrac_game_fix(key);
    }

    /* With the fix off the view stays the game's own. */
    const float opened = **flag ? openrac_game_view_opened() : 1.0f;

    *taller = opened;

    /* With the fix off the view stays the game's own. */
    return **flag ? WIDE_PICTURE * opened : 1.0f;
}

/* A list's run, with the view opened by `wider` and `taller` for the callbacks' tests. */
static void wide_run_list(void (*run)(void), float wider, float taller) {
    /* A list run from inside another uses the view the outer run opened. */
    if (g_lists > 0) {
        g_lists++;
        run();
        g_lists--;
        return;
    }

    g_wider = wider;
    g_taller = taller;

    /* A picture no wider than 4:3 needs no opened view. */
    if (!(g_wider > 1.0f)) {
        run();
        return;
    }

    wide_open_matrix(&g_list_matrix, g_wider, g_taller);
    wide_open_clip(&g_list_clip, g_wider, g_taller);
    g_lists = 1;
    run();
    g_lists = 0;
    wide_close_view(&g_list_clip);
    wide_close_view(&g_list_matrix);
    g_list_matrix.count = g_list_clip.count = 0;
}

/* The sphere test `game`: against the opened view while a list runs, or `effects` updates that
 * stand for what the player sees (at `effect_wider` and `effect_taller`) do. */
static int wide_sphere(
    int (*game)(gaddr, float),
    gaddr sphere,
    float far,
    int effects,
    float effect_wider,
    float effect_taller
) {
    const float wider = wide_sphere_wider(g_lists, g_wider, effects, effect_wider);

    /* The game's own test runs when the view needs no opening, or a list's run has it open already. */
    if (!(wider > 1.0f) || (g_lists > 0 && wide_still_open(&g_list_clip))) {
        return game(sphere, far);
    }

    wide_opened o;

    /* Inside a list's run, the run's height; outside, the effects' own. */
    wide_open_clip(&o, wider, g_lists > 0 ? g_taller : effect_taller);
    const int result = game(sphere, far);

    wide_close_view(&o);

    return result;
}

#endif
