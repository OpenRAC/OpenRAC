/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: the follow camera put back when one of its numbers is NaN or infinite.
 *
 * The console's floats never become NaN or infinite, but players' ports did once: after Notak's
 * robot scene the game's camera went NaN and stayed so for minutes. The frontend then drew the
 * last good view (the scene's), Ratchet walked blind, fell and started again far back.
 *
 * Each tick, before the follow camera reads the stick (camera_latch.c), its floats and the camera
 * block's are checked. All finite: they are kept. Any not: the kept ones are written back, the eye
 * moved by as much as Ratchet moved since. Finite values are never changed, so the game runs as
 * the original wherever the original could.
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "openrac/game_host.h"
#include "rac2.h"

/* The camera block the game builds the view from (g_active_camera; wide_view.c). */
#define ACTIVE_CAMERA OPENRAC_DATA(RAC2_ADDR(0x001B5200u))

/* The follow camera's data (its +0x70) must lie this far inside RAM to be read. */
#define DATA_BYTES 0x200u

/* Where a group of floats lives: in the camera block or in the follow camera's data. */
enum {
    IN_BLOCK,
    IN_DATA
};

/* A group of floats checked, and whether it is a place in the world (moved with Ratchet). */
typedef struct {
    uint8_t base;
    uint16_t offset;
    uint8_t count;
    uint8_t in_world;
} CameraFloats;

/* The floats checked (seen in game code: cam_update_state, func_00272368, for the block; the
 * follow camera func_L00_00426340 and camera_latch.c for its data). */
static const CameraFloats k_floats[] = {
    {IN_BLOCK, 0x140u, 3u, 1u}, /* the eye */
    {IN_BLOCK, 0x150u, 3u, 0u}, /* the turns about x, y and z */
    {IN_BLOCK, 0x370u, 3u, 0u}, /* the rows: forward */
    {IN_BLOCK, 0x380u, 3u, 0u}, /* left */
    {IN_BLOCK, 0x390u, 3u, 0u}, /* up */
    {IN_DATA, 0x160u, 3u, 0u},  /* the eye it wants, from Ratchet */
    {IN_DATA, 0x170u, 3u, 0u},  /* the eye it eases towards, from Ratchet */
    {IN_DATA, 0x18Cu, 2u, 0u},  /* the eye's distance and height */
    {IN_DATA, 0x1A0u, 1u, 0u},  /* the distance goal */
    {IN_DATA, 0x1ACu, 1u, 0u},  /* the height goal */
    {IN_DATA, 0x1C0u, 4u, 0u},  /* the stick spring, its speed, the tilt target and its speed */
    {IN_DATA, 0x1D4u, 1u, 0u},  /* the turn speed */
};

/* How many floats k_floats checks in all: 5 groups of 3 in the block, 15 in the data. */
#define GUARD_FLOATS 30

/* A session logs only the first few repairs. */
#define MOST_LOGGED 4

static float s_kept[GUARD_FLOATS]; /* the last all-finite values, in k_floats' order */
static gaddr s_kept_data;          /* the follow camera data they were read from; 0 for none */
static float s_kept_hero[3];       /* Ratchet's place when they were read */
static uint32_t s_kept_loads;      /* the programs loaded by then: a new level drops them */
static unsigned s_bad_ticks;       /* ticks in a row the camera was repaired */
static unsigned s_logged;          /* repairs logged this session */

/* Returns the guest address of group `g`'s first float. */
static gaddr floats_at(const CameraFloats* g, gaddr data) {
    return (g->base == IN_BLOCK ? ACTIVE_CAMERA : data) + g->offset;
}

/* Reads every checked float into `out`; returns how many are NaN or infinite. */
static unsigned read_floats(gaddr data, float out[GUARD_FLOATS]) {
    unsigned bad = 0;
    unsigned n = 0;

    /* Each group, then each float of it, in k_floats' order. */
    for (size_t i = 0; i < sizeof k_floats / sizeof k_floats[0]; ++i) {
        const gaddr at = floats_at(&k_floats[i], data);

        /* A float the console could hold is finite; NaN and infinity are counted. */
        for (unsigned k = 0; k < k_floats[i].count; ++k) {
            out[n] = GREF(float, at + 4u * k);
            bad += isfinite(out[n]) ? 0u : 1u;
            ++n;
        }
    }

    return bad;
}

/* Writes the kept floats back, places in the world moved by Ratchet's move `moved`. */
static void write_kept(gaddr data, const float moved[3]) {
    unsigned n = 0;

    /* The same order as read_floats kept them in. */
    for (size_t i = 0; i < sizeof k_floats / sizeof k_floats[0]; ++i) {
        const gaddr at = floats_at(&k_floats[i], data);

        /* Every float of the group is written, so the camera is one tick's whole. */
        for (unsigned k = 0; k < k_floats[i].count; ++k) {
            /* A place in the world (the eye) keeps its place from Ratchet. */
            const float shift = k_floats[i].in_world ? moved[k] : 0.0f;

            GREF(float, at + 4u * k) = s_kept[n] + shift;
            ++n;
        }
    }
}

/* Logs the first tick of a repair, a few a session, so that a player's log shows it happened. */
static void log_repair(unsigned bad, int put_back) {
    char line[160];

    /* Only the first tick of a run is logged, and only a few runs a session. */
    if (s_bad_ticks != 1 || s_logged >= MOST_LOGGED) {
        return;
    }

    ++s_logged;
    snprintf(
        line,
        sizeof line,
        "camera: %u of the follow camera's numbers were not numbers; %s",
        bad,
        put_back ? "put the last good camera back" : "no good camera kept yet to put back"
    );
    openrac_game_warn(line);
}

void rac2_camera_guard(gaddr camera) {
    const gaddr data = GREF(gaddr, camera + 0x70u);

    /* Data past RAM is not a camera to check. */
    if (data == 0 || data > openrac_guest_ram_size - DATA_BYTES) {
        return;
    }

    float now[GUARD_FLOATS];
    float hero[3];
    const unsigned bad = read_floats(data, now);

    /* Ratchet's place, three floats. */
    for (unsigned k = 0; k < 3u; ++k) {
        hero[k] = GREF(float, RAC2_g_heroPos + 4u * k);
    }

    const int hero_ok = isfinite(hero[0]) && isfinite(hero[1]) && isfinite(hero[2]);

    /* A finite camera is the game's own: kept, never changed. */
    if (bad == 0) {
        /* The kept eye moves with Ratchet, so only a finite place of his is kept with it. */
        if (hero_ok) {
            memcpy(s_kept, now, sizeof s_kept);
            memcpy(s_kept_hero, hero, sizeof s_kept_hero);
            s_kept_data = data;
            s_kept_loads = rac2_program_loads();
        }

        s_bad_ticks = 0;
        return;
    }

    ++s_bad_ticks;
    /* The kept camera fits only the same follow camera in the same level, and Ratchet must be
     * somewhere. */
    const int put_back = s_kept_data == data && s_kept_loads == rac2_program_loads() && hero_ok;

    log_repair(bad, put_back);

    /* With no camera kept for this one the frontend's own guard draws the last good view. */
    if (!put_back) {
        return;
    }

    const float moved[3] = {
        hero[0] - s_kept_hero[0],
        hero[1] - s_kept_hero[1],
        hero[2] - s_kept_hero[2],
    };

    write_kept(data, moved);
}
