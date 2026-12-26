/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The bots' graph on a small map of the test's own: a floor cut by a wall and a lava pit, and a
 * plateau that only a jump pad leads to. A way goes around what is in it, the pad opens the
 * plateau, and a kept graph is there at once in the next match. */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp_bot.h"
#include "mp_bot_nav.h"
#include "mp_log.h"
#include "mp_ping.h"
#include "mp_ray.h"
#include "openrac/game_host.h"
#include "openrac/kept_data.h"

/* The game's memory, where the graph reads how low a hero may fall: 0 here. */
#define MEMORY 0x02000000u
#define MAP 40
#define MATERIAL_ROCK 1
#define MATERIAL_LAVA 11
#define FLOOR 100.0f
#define PLATEAU 130.0f

/* The step of a ray on its way through the map. */
#define RAY_STEP 0.05f
/* More ticks than the small map needs. */
#define TICKS 2000
/* The way ends this near to its goal. */
#define NEAR 3.0f

uint8_t* openrac_guest_base;

/* A part of the map, seen from above. The later ones lie over the earlier ones. */
static const struct {
    float x0, y0, x1, y1, height;
    int material;
} parts[] = {
    {500, 500, 560, 560, FLOOR, MATERIAL_ROCK},      /* the floor */
    {529, 500, 531, 550, FLOOR + 10, MATERIAL_ROCK}, /* the wall, open at its far end */
    {540, 500, 550, 550, FLOOR - 1, MATERIAL_LAVA},  /* the pit */
    {600, 500, 620, 520, PLATEAU, MATERIAL_ROCK},    /* the plateau */
};

static const float left_of_wall[3] = {510, 505, FLOOR};
static const float past_the_pit[3] = {555, 505, FLOOR};
static const float on_plateau[3] = {610, 510, PLATEAU};
static const float pad_place[3] = {505, 555, FLOOR};

static int last_material;
static uint64_t map_mark = 1;
static uint8_t* kept;
static size_t kept_size;

/* Returns the height of the map at a place, 0 for none, and notes its material. */
static float height_at(float x, float y) {
    float height = 0;

    /* The last part that lies there is on top. */
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        /* It covers this place. */
        if (x >= parts[i].x0 && x <= parts[i].x1 && y >= parts[i].y0 && y <= parts[i].y1) {
            height = parts[i].height;
            last_material = parts[i].material;
        }
    }

    return height;
}

int mp_ray_begin(rac3_coll_line_fn line) {
    (void)line;

    return 1;
}

int mp_ray_cast(const float from[3], const float to[3], int skip, float hit[3]) {
    const float x = to[0] - from[0], y = to[1] - from[1], z = to[2] - from[2];
    const int steps = 1 + (int)(sqrtf(x * x + y * y + z * z) / RAY_STEP);

    (void)skip;

    /* Small steps, so that no wall is jumped over. */
    for (int i = 0; i <= steps; i++) {
        const float part = (float)i / (float)steps;
        const float height = height_at(from[0] + part * x, from[1] + part * y);

        /* Under the ground: this is where the ray met it. */
        if (from[2] + part * z <= height) {
            hit[0] = from[0] + part * x;
            hit[1] = from[1] + part * y;
            hit[2] = z != 0 ? height : from[2];

            return 1;
        }
    }

    return 0;
}

int mp_ray_material(void) {
    return last_material;
}

uint64_t mp_ray_map_mark(void) {
    return map_mark;
}

void mp_ray_end(void) {}

rac3_coll_line_fn mp_ping_line(int map) {
    (void)map;

    return NULL;
}

gaddr openrac_relocate_level_data(int level, gaddr address) {
    (void)level;

    return address;
}

int openrac_game_loaded_overlay(void) {
    return MAP;
}

int mp_bot_number(void) {
    return 0;
}

void rac3_mp_log(const char* format, ...) {
    assert(strchr(format, '\n') != NULL);
}

size_t openrac_kept_data_read(const char* name, void* out, size_t most) {
    (void)name;
    assert(kept_size <= most);

    /* Nothing is kept before the first write. */
    if (kept_size != 0) {
        memcpy(out, kept, kept_size);
    }

    return kept_size;
}

int openrac_kept_data_write(const char* name, const void* data, size_t size) {
    (void)name;
    kept = realloc(kept, size);
    assert(kept != NULL);
    memcpy(kept, data, size);
    kept_size = size;

    return 1;
}

/* Returns the distance between two places. */
static float distance(const float a[3], const float b[3]) {
    return hypotf(hypotf(a[0] - b[0], a[1] - b[1]), a[2] - b[2]);
}

/* Grows the graph from the left part of the floor until the whole map is known. */
static void grow(void) {
    int ticks = 0;

    /* Until every place was tried from. */
    do {
        mp_nav_grow(left_of_wall);
        ticks++;
    } while (!mp_nav_grown() && ticks < TICKS);

    assert(mp_nav_grown());
}

/* Checks that a way never enters the lava or the wall and that each step is a short one. */
static void check_way(const struct mp_nav_point* way, int length) {
    const float* before = left_of_wall;

    /* Each point of the way. */
    for (int i = 0; i < length; i++) {
        const float height = height_at(way[i].at[0], way[i].at[1]);

        assert(last_material == MATERIAL_ROCK);
        assert(fabsf(height - way[i].at[2]) < 0.5f);
        assert(way[i].step != MP_NAV_WALK || distance(before, way[i].at) < 2 * NEAR);
        before = way[i].at;
    }
}

/* The way to the other side leads around the wall and the pit. */
static void test_around(void) {
    struct mp_nav_point way[MP_NAV_POINTS];

    grow();

    const int length = mp_nav_way(left_of_wall, past_the_pit, way);

    assert(length > 0);
    check_way(way, length);

    /* A way as long as the list may be cut, and this one goes 50 units up and down again. */
    assert(length == MP_NAV_POINTS || distance(way[length - 1].at, past_the_pit) < NEAR);

    float most = 0;

    /* How far up the way goes. */
    for (int i = 0; i < length; i++) {
        most = fmaxf(most, way[i].at[1]);
    }

    assert(most > 550);
}

/* Without the pad no way ends on the plateau, and with it the way has the leap. */
static void test_pad(void) {
    struct mp_nav_point way[MP_NAV_POINTS];
    int length = mp_nav_way(left_of_wall, on_plateau, way);

    assert(length == 0 || way[length - 1].at[2] < PLATEAU - 1);

    struct mp_nav_link link;

    memset(&link, 0, sizeof link);
    memcpy(link.from, pad_place, sizeof link.from);
    memcpy(link.to, on_plateau, sizeof link.to);
    link.step = MP_NAV_LEAP;
    mp_nav_links(&link, 1);
    grow();
    length = mp_nav_way(left_of_wall, on_plateau, way);
    assert(length > 0 && distance(way[length - 1].at, on_plateau) < NEAR);
    check_way(way, length);

    int leaps = 0;

    /* The pad is used once. */
    for (int i = 0; i < length; i++) {
        /* A leap starts at the pad. */
        if (way[i].step == MP_NAV_LEAP) {
            assert(distance(way[i].pad, pad_place) < NEAR);
            leaps++;
        }
    }

    assert(leaps == 1);
    mp_nav_links(NULL, 0);
}

/* A kept graph is whole after one tick, but not on another map and not when it is damaged. */
static void test_kept(void) {
    assert(kept_size != 0);
    mp_nav_reset();
    mp_nav_grow(left_of_wall);
    assert(mp_nav_grown());

    map_mark = 2;
    mp_nav_reset();
    mp_nav_grow(left_of_wall);
    assert(!mp_nav_grown());

    map_mark = 1;
    kept_size--;
    mp_nav_reset();
    mp_nav_grow(left_of_wall);
    assert(!mp_nav_grown());
}

/* Two tastes do not always choose the same way over an open floor. */
static void test_taste(void) {
    static const float near_corner[3] = {502, 502, FLOOR}, far_corner[3] = {527, 558, FLOOR};

    struct mp_nav_point first[MP_NAV_POINTS], other[MP_NAV_POINTS];
    int differ = 0;

    grow();
    mp_nav_taste(1);

    const int length = mp_nav_way(near_corner, far_corner, first);

    /* A few seeds, as two of them can like the same way. */
    for (uint32_t seed = 2; seed < 10; seed++) {
        mp_nav_taste(seed);
        differ |= mp_nav_way(near_corner, far_corner, other) != length
                  || memcmp(first[length / 2].at, other[length / 2].at, sizeof first[0].at) != 0;
    }

    assert(differ);
}

/* Returns how near a way from corner to corner comes to `place`. */
static float nearest_to(const float place[3]) {
    static const float low[3] = {505, 505, FLOOR}, high[3] = {505, 555, FLOOR};

    struct mp_nav_point way[MP_NAV_POINTS];
    const int length = mp_nav_way(low, high, way);
    float least = INFINITY;

    assert(length > 0);

    /* The nearest point of the way counts. */
    for (int i = 0; i < length; i++) {
        least = fminf(least, hypotf(way[i].at[0] - place[0], way[i].at[1] - place[1]));
    }

    return least;
}

/* A way goes around a turret, and straight on again when the turret is gone. */
static void test_watch(void) {
    const struct mp_nav_watcher turret = {{505, 530, FLOOR}, 9};

    grow();
    mp_nav_taste(1);

    const float before = nearest_to(turret.at);

    mp_nav_watch(&turret, 1);
    assert(nearest_to(turret.at) > before + 4);

    mp_nav_watch(NULL, 0);
    assert(nearest_to(turret.at) == before);
}

int main(void) {
    openrac_guest_base = calloc(1, MEMORY);
    assert(openrac_guest_base != NULL);

    test_around();
    test_pad();
    test_kept();
    test_taste();
    test_watch();

    mp_nav_reset();
    free(kept);
    free(openrac_guest_base);
    puts("rac3 bots' graph passed");

    return 0;
}
