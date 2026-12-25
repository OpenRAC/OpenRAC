/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/*
 * Novalis's enhanced water: hooks on the level's water draws and ripple functions. Each draw tells
 * the frame recorder which water surface its strips are and how their textures move
 * (openrac_frame_water_surface). With enhanced water on, the pool's ripple simulation stops and the
 * GPU makes the waves. Tested by water_host (polaris/enhanced/tests/water_host_test.c).
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "openrac/frame.h"
#include "rac1.h"

/* l01_packet_r, the level's display list cursor. */
#define PACKET OPENRAC_LDATA(1, RAC1_LADDR(01, 0x00161240u))
/* pool_tiles: 21 tiles of 0x1190 bytes. */
#define POOL_TILES OPENRAC_LDATA(1, RAC1_LADDR(01, 0x001E3780u))
/* novalis_scroll_layers, novalis_bounded_scroll_layers, novalis_four_scroll_layers and
 * novalis_pulse_scroll_layers. */
#define SCROLL_LAYERS OPENRAC_LDATA(1, RAC1_LADDR(01, 0x001E32A0u))
#define BOUNDED_LAYERS OPENRAC_LDATA(1, RAC1_LADDR(01, 0x001E3660u))
#define FOUR_LAYERS OPENRAC_LDATA(1, RAC1_LADDR(01, 0x001FBF40u))
#define CAVE_LAYERS OPENRAC_LDATA(1, RAC1_LADDR(01, 0x00203040u))

/* The strips the level draws from here on are water surface `surface`; 0 ends it. */
static void water_surface(unsigned surface) {
    openrac_frame_anchor_at(PACKET);
    openrac_frame_water_surface(surface);
}

/* The strips from here on move their textures as `layer` does. The game's own update still scrolls
 * the layer and counts its wave. */
static void water_motion(gaddr layer) {
    /* The layer's wave size (+0x18), wave counter (+0x50) and four UV offsets (+0x40), as the
     * shader takes them (assumed). */
    openrac_frame_water_motion_desc motion;

    motion.amplitude = GREF(float, layer + 0x18u);
    motion.phase = GREF(uint32_t, layer + 0x50u);
    memcpy(motion.offsets, G(layer + 0x40u), sizeof motion.offsets);
    openrac_frame_anchor_at(PACKET);
    openrac_frame_water_motion(&motion);
}

/* Moby751Draw: the pond. */
void func_L01_002FE498(void) {
    water_surface(1);
    func_L01_002FE498__game();
    water_surface(0);
}

/* update_and_draw_level01_scrolling_layers: the flowing strips. */
void func_L01_002F74D0(RAC1_TYPE_novalis_draw_params) {
    water_surface(2);
    func_L01_002F74D0__game(RAC1_TYPE_novalis_draw_args);
    water_surface(0);
}

/* draw_two_scroll_layers. */
void func_L01_002F7528(RAC1_TYPE_novalis_draw_params) {
    water_surface(3);
    func_L01_002F7528__game(RAC1_TYPE_novalis_draw_args);
    water_surface(0);
}

/* draw_four_scroll_layers. */
void func_L01_002FFF00(RAC1_TYPE_novalis_draw_params) {
    water_surface(4);
    func_L01_002FFF00__game(RAC1_TYPE_novalis_draw_args);
    water_surface(0);
}

/* Restrict shared helpers to the Novalis pool's tiles, including subset calls. */
static int enhanced_pool(gaddr tiles, int count) {
    const gaddr first = POOL_TILES;

    /* The tiles start at one of the pool's 21 tiles of 0x1190 bytes and all lie in the pool, and
     * enhanced water is on. */
    return count > 0 && count <= 21 && tiles >= first && tiles < first + 21u * 0x1190u
           && (tiles - first) % 0x1190u == 0 && (tiles - first) / 0x1190u + (unsigned)count <= 21
           && openrac_game_enhanced_water();
}

/* RippleSimClock. */
void func_L01_002B9198(gaddr tiles, int count) {
    /* Water other than the enhanced pool keeps the game's ripples. */
    if (!enhanced_pool(tiles, count)) {
        func_L01_002B9198__game(tiles, count);
        return;
    }

    /* All three buffers must be flat, including pre-existing waves when toggled on.
     * Keep the tile metadata, UV scrolling and draw callback active. */
    /* Each tile's three height buffers of 0x5C0 bytes start at +0x50 (assumed). */
    for (int i = 0; i < count; ++i) {
        memset(&GREF(unsigned char, tiles + (unsigned)i * 0x1190u + 0x50u), 0, 3u * 0x5C0u);
    }
}

/* RippleDisturb. */
void func_L00_002A5158(
    gaddr tiles, int count, int mode, float x, float y, float radius, float amount
) {
    /* Water other than the enhanced pool keeps the game's ripples. */
    if (!enhanced_pool(tiles, count)) {
        func_L00_002A5158__game(tiles, count, mode, x, y, radius, amount);
    }
}

/* draw_level01_scroll_layers: three overlapping cave pools at different
 * heights. */
void func_L01_0030AFD0(RAC1_TYPE_novalis_draw_params) {
    func_L01_0030AFD0__game(RAC1_TYPE_novalis_draw_args);
    water_surface(0);
}

/* Returns the surface of the scroll layer at `layer`: 5 to 7 for the three cave pools, 1 for a
 * layer of the other Novalis arrays, 0 for any other layer. A layer record is 0x60 bytes
 * (assumed). */
static int water_layer(gaddr layer) {
    const gaddr cave = CAVE_LAYERS;

    /* Each of the three cave pools is a surface of its own. */
    if (layer >= cave && layer < cave + 3u * 0x60u && (layer - cave) % 0x60u == 0) {
        return 5 + (int)((layer - cave) / 0x60u);
    }

    const gaddr bases[] = {SCROLL_LAYERS, BOUNDED_LAYERS, FOUR_LAYERS};
    /* The layers each array holds (assumed). */
    const unsigned counts[] = {8, 2, 4};

    /* A layer of the other arrays is the flowing water's surface. */
    for (unsigned i = 0; i < 3; ++i) {
        /* Only the start of one of the array's records counts. */
        if (layer >= bases[i] && layer < bases[i] + counts[i] * 0x60u
            && (layer - bases[i]) % 0x60u == 0) {
            return 1;
        }
    }

    return 0;
}

/* Packet construction is synchronous, so reusable host scratch can hold the authored vertex count. */
static float* water_vertex_snapshot(unsigned count) {
    /* The scratch and its size in floats: grown, never freed; game thread only. */
    static float* saved;
    static size_t capacity;

    /* A count whose size in bytes does not fit size_t gets no scratch. */
    if ((size_t)count > SIZE_MAX / (2 * sizeof(*saved))) {
        return NULL;
    }

    /* Two floats per vertex: its two heights. */
    const size_t needed = (size_t)count * 2;

    /* The scratch grows to the largest count seen and never shrinks. */
    if (needed > capacity) {
        float* grown = realloc(saved, needed * sizeof(*saved));

        /* Out of memory: the caller falls back to the game's own C. */
        if (grown == NULL) {
            return NULL;
        }

        saved = grown;
        capacity = needed;
    }

    return saved;
}

/* build_overlay_layer_wave_vertices. */
void func_L01_002635C8(gaddr layer) {
    const int surface = water_layer(layer);

    /* A cave pool marks its surface before the game draws it. */
    if (surface >= 5) {
        water_surface((unsigned)surface);
    }

    /* A layer that is not water, or enhanced water off, keeps the game's vertices. */
    if (!surface || !openrac_game_enhanced_water()) {
        func_L01_002635C8__game(layer);
        return;
    }

    /* The layer's vertex array (+0x0) and vertex count (+0xC) (assumed). */
    const gaddr vertices = GREF(gaddr, layer);
    const unsigned count = GREF(unsigned, layer + 0xCu);

    /* Fewer than a triangle's vertices, or an array outside the game's memory, keeps the game's C. */
    if (count < 3 || vertices == 0 || vertices > openrac_guest_ram_size
        || count > (openrac_guest_ram_size - vertices) / 16u) {
        func_L01_002635C8__game(layer);
        return;
    }
    /* Packet building runs synchronously on the game thread; no recursive call uses this scratch. */
    float* saved = water_vertex_snapshot(count);

    /* No scratch: the game's own C builds the layer. */
    if (saved == NULL) {
        func_L01_002635C8__game(layer);
        return;
    }

    /* The game builds the layer with no amplitude and no UV offsets; both go back after it. */
    const float amplitude = GREF(float, layer + 0x18);
    float offsets[4];

    memcpy(offsets, G(layer + 0x40), sizeof(offsets));
    water_motion(layer);
    GREF(float, layer + 0x18) = 0;
    memset(G(layer + 0x40), 0, sizeof(offsets));

    /* Each 16-byte vertex's two heights (+8, +12) are saved and set to their mean (assumed). */
    for (unsigned i = 0; i < count; ++i) {
        const gaddr at = vertices + i * 16u;

        saved[i * 2] = GREF(float, at + 8);
        saved[i * 2 + 1] = GREF(float, at + 12);
        const float rest = (saved[i * 2] + saved[i * 2 + 1]) * .5f;

        GREF(float, at + 8) = GREF(float, at + 12) = rest;
    }
    /* Capture base UVs and static heights. The GPU applies the snapshotted UV motion and
     * enhanced displacement; the original packet layout and colour remain unchanged. */
    func_L01_002635C8__game(layer);
    GREF(float, layer + 0x18) = amplitude;
    memcpy(G(layer + 0x40), offsets, sizeof(offsets));

    /* Each vertex gets its saved heights back. */
    for (unsigned i = 0; i < count; ++i) {
        const gaddr at = vertices + i * 16u;

        GREF(float, at + 8) = saved[i * 2];
        GREF(float, at + 12) = saved[i * 2 + 1];
    }
}
