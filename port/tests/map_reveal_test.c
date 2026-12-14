/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The map's fog reveal (rac1-pal/hand/level_map_reveal.c, PAL 00248EF8): the zone flags that need a
 * hero state, the height band, the zone's predicate callbacks and their order, the brush painted
 * round the hero over every zone of the tiles, and projections off the map. The game's projection,
 * tile cache and predicates are stand-ins here; the expected fog is worked out by hand from the
 * brush, the tiles and the zones the test sets.
 */
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The hand file keeps the game's one table of predicates, whose four height entries take no gy:
 * it casts them to the table's type and back before each call, as the console's code does. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
#include "../game/rac1-pal/hand/level_map_reveal.c"
#pragma GCC diagnostic pop
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
/* The records keep the EE's layout only where pointers are 4 bytes. */
#if __SIZEOF_POINTER__ == 4
_Static_assert(sizeof(MapRevealZone) == 16, "EE zone");
_Static_assert(offsetof(MapRevealHero, active) == 0x308, "EE active");
_Static_assert(offsetof(MapRevealHero, water) == 0x12E4, "EE water");
_Static_assert(offsetof(MapRevealHero, moby) == 0x2080, "EE moby");
_Static_assert(offsetof(MapRevealHero, mode) == 0x208C, "EE mode");
_Static_assert(offsetof(MapRevealState, fog) == 0xC, "EE fog");
_Static_assert(offsetof(MapRevealState, tile) == 0x38, "EE cache head");
_Static_assert(offsetof(MapRevealState, brush) == 0x1A4, "EE brush");
_Static_assert(sizeof(MapRevealPredicate[8]) == 32, "EE callbacks");
#endif
/* The game's data the routine reads, at the names the hand file gives their addresses: the zones
 * and predicates of each level, and the map's state. */
int mr_ready, mr_alternate, mr_level, mr_switches[16];
unsigned char mr_hero[0x5000];
MapRevealZone mr_zones[19][16];
MapRevealPredicate mr_predicates[20][8];
MapRevealState mr_map;
static MapRevealHero* hero; /* The hero's state, at the routine's offset into mr_hero. */
static MapRevealMoby moby;  /* The hero's moby. */
/* The 512 x 512 fog bits with 16 guard bytes each side, and the zone tiles of 256 cells, 32 x 32
 * nibbles each. */
static unsigned char fog_storage[32768 + 32], tiles[256][512];
/* The point the routine is given, and the map position the projection answers. */
static float point[3] = {12.5f, -23.25f, 42.0f}, projection[2];
/* Calls to the stand-ins, the level projected, the predicates' order, and the one that refuses. */
static int projects, projected_level, loads, callback_count, callback_order[8], reject;
static int center_x, center_y; /* The fog pixel the projection lands on. */

/* The map projection: gives the position the test set, and notes the level. */
void mr_project(float x, float y, float* ox, float* oy, int level) {
    CHECK(x == point[0] && y == point[1]);
    ++projects;
    projected_level = level;
    *ox = projection[0];
    *oy = projection[1];
}

/* The tile cache: points the map at the cell's tile, counted. */
int mr_load_tile(int cell) {
    CHECK(cell >= 0 && cell < 256);
    ++loads;
    mr_map.tile = tiles[cell];
    return 0; /* A cache hit still supplies the tile; zero is not failure. */
}

/* Checks a predicate's arguments, notes it in order, and allows the reveal unless it is the one to
 * refuse. */
static int predicate_result(int n, float x, float y, float z, int gx, int gy) {
    CHECK(x == point[0] && y == point[1] && z == point[2]);
    CHECK(gx == center_x && gy == center_y && callback_count < 8);
    callback_order[callback_count++] = n;
    return n != reject;
}

/* Eight zone predicates, cb0 to cb7, each noting its number. */
#define PREDICATE(n)                                                                               \
    static int cb##n(int gx, int gy, float x, float y, float z) {                                  \
        return predicate_result(n, x, y, z, gx, gy);                                               \
    }
PREDICATE(0) PREDICATE(1) PREDICATE(2) PREDICATE(3)
PREDICATE(4) PREDICATE(5) PREDICATE(6) PREDICATE(7)
static MapRevealPredicate callbacks[8] = {cb0,cb1,cb2,cb3,cb4,cb5,cb6,cb7};

/* Four height predicates, which take no y, numbered 0 to 3. */
int mr_height_a(int gx, float x, float y, float z) {
    return predicate_result(0, x, y, z, gx, center_y);
}

int mr_height_b(int gx, float x, float y, float z) {
    return predicate_result(1, x, y, z, gx, center_y);
}

int mr_height_c(int gx, float x, float y, float z) {
    return predicate_result(2, x, y, z, gx, center_y);
}

int mr_height_d(int gx, float x, float y, float z) {
    return predicate_result(3, x, y, z, gx, center_y);
}

/* Hides the whole map, fills every tile with `zone`, and points the projection at pixel (gx, gy) on
 * level 2. */
static void reset(int gx, int gy, int zone) {
    memset(mr_hero, 0, sizeof(mr_hero));
    memset(&mr_map, 0, sizeof(mr_map));
    memset(mr_zones, 0, sizeof(mr_zones));
    memset(mr_predicates, 0, sizeof(mr_predicates));
    memset(mr_switches, 0, sizeof(mr_switches));
    memset(&moby, 0, sizeof(moby));
    memset(fog_storage, 0xFF, sizeof(fog_storage));
    memset(tiles, zone * 17, sizeof(tiles));
    hero = (MapRevealHero*)(mr_hero + 0xE1D);
    hero->moby = &moby;
    mr_map.fog = fog_storage + 16;
    mr_map.tile = NULL;
    mr_ready = 1;
    mr_level = 2;
    mr_alternate = 0;
    projects = loads = callback_count = 0;
    reject = -1;
    center_x = gx;
    center_y = gy;
    projection[0] = (float)(gx - 1) / 512.0f;
    projection[1] = (float)(gy - 1) / 512.0f;
}

/* Returns whether fog pixel (x, y) is still hidden: one bit a pixel, 64 bytes a row. */
static int hidden(int x, int y) {
    return !!(mr_map.fog[y * 64 + x / 8] & (1 << (x & 7)));
}

/* Checks no write went past either end of the fog. */
static void check_guards(void) {
    /* The 16 guard bytes each side. */
    for (int i = 0; i < 16; ++i) {
        CHECK(fog_storage[i] == 255 && fog_storage[32784 + i] == 255);
    }
}

/* Sets a brush of one pixel, at the brush's centre (16, 16). */
static void single_pixel(void) {
    memset(mr_map.brush, 255, sizeof(mr_map.brush));
    mr_map.brush[16 * 4 + 2] &= (unsigned char)~1u;
}

/* Reveals with the one-pixel brush; checks the centre pixel is revealed or not, after one load. */
static void run_expect(int reveal) {
    single_pixel();
    func_L00_00248EF8(point);
    CHECK(hidden(center_x, center_y) == !reveal);
    CHECK(loads == 1);
    check_guards();
}

/* Checks the zone flags: each of the low 8 needs a hero state or a switch, or its absence; then the
 * water flags, the height band, a hero with no moby, and levels out of the zones' range. */
static void filters(void) {
    static const unsigned int bits[] = {1, 2, 4, 8, 16, 32, 64, 128};

    /* Each flag on its own. */
    for (int i = 0; i < 8; ++i) {
        /* Without its state, then with it. */
        for (int state = 0; state < 2; ++state) {
            reset(32, 32, 1);
            mr_zones[2][1].flags = bits[i];

            /* Flags 1 and 2: hero mode 0x11. */
            if (i < 2) {
                hero->mode = state ? 0x11 : 0;
            }

            /* Flags 4 and 8: hero mode 0x10. */
            if (i == 2 || i == 3) {
                hero->mode = state ? 0x10 : 0;
            }

            /* Flags 16 and 32: hero mode 0xF. */
            if (i == 4 || i == 5) {
                hero->mode = state ? 0xF : 0;
            }

            /* Flag 64: the hero active. */
            if (i == 6) {
                hero->active = state ? -1 : 0;
            }

            /* Flag 128: the zone's switch on. */
            if (i == 7) {
                mr_zones[2][1].switch_index = 5;
                mr_switches[5] = state;
            }

            /* The odd flags of the first six want the state absent. */
            run_expect((i == 1 || i == 3 || i == 5) ? !state : state);
        }
    }

    /* Mode 0x12 and water 1 count as mode 0x11; water 2 does not. */
    reset(32, 32, 1);
    mr_zones[2][1].flags = 1;
    hero->mode = 0x12;
    run_expect(1);
    reset(32, 32, 1);
    mr_zones[2][1].flags = 1;
    hero->water = 1;
    run_expect(1);
    reset(32, 32, 1);
    mr_zones[2][1].flags = 1;
    hero->water = 2;
    run_expect(0);
    reset(32, 32, 1);
    mr_zones[2][1].flags = 3;
    hero->water = 1;
    run_expect(0);

    /* The moby's height must lie in the zone's band, ends included; the point's z is not used. */
    for (int h = 9; h <= 21; ++h) {
        reset(32, 32, 1);
        mr_zones[2][1].low = 10;
        mr_zones[2][1].high = 20;
        moby.height = (float)h;
        point[2] = 500;
        run_expect(h >= 10 && h <= 20);
    }

    /* Without a moby the band and the flags do not apply. */
    point[2] = 42;
    reset(32, 32, 1);
    mr_zones[2][1].low = mr_zones[2][1].high = 100;
    hero->moby = NULL;
    run_expect(1);
    reset(32, 32, 0);
    mr_zones[2][0].flags = 0xFFFF;
    hero->moby = NULL;
    run_expect(1);
    /* Only descriptors are clamped; projection receives the real level. */
    reset(32, 32, 1);
    mr_level = -1;
    mr_zones[0][1].flags = 1;
    run_expect(0);
    CHECK(projected_level == -1);
    reset(32, 32, 1);
    mr_level = 19;
    mr_zones[0][1].flags = 1;
    run_expect(0);
    CHECK(projected_level == 19);
}

/* Checks the zone's predicates: the height ones, each of the eight on its own, all eight in order
 * up to the first refusal, none set, the last level's, and the band checked before them. */
static void predicates(void) {
    MapRevealPredicate height_callbacks[4] =
        {(MapRevealPredicate)(void (*)(void))mr_height_a,
         (MapRevealPredicate)(void (*)(void))mr_height_b,
         (MapRevealPredicate)(void (*)(void))mr_height_c,
         (MapRevealPredicate)(void (*)(void))mr_height_d};

    /* Each height predicate, allowing and refusing. */
    for (int i = 0; i < 4; ++i) {
        /* Allowing, then refusing. */
        for (int deny = 0; deny < 2; ++deny) {
            reset(32, 33, 1);
            mr_zones[2][1].flags = 0x100;
            mr_predicates[2][0] = height_callbacks[i];
            reject = deny ? i : -1;
            run_expect(!deny);
            CHECK(callback_count == 1 && callback_order[0] == i);
        }
    }

    /* Each predicate on its own flag (0x100 up), allowing and refusing. */
    for (int i = 0; i < 8; ++i) {
        /* Allowing, then refusing. */
        for (int deny = 0; deny < 2; ++deny) {
            reset(32, 32, 1);
            mr_zones[2][1].flags = 0x100u << i;
            mr_predicates[2][i] = callbacks[i];
            reject = deny ? i : -1;
            run_expect(!deny);
            CHECK(callback_count == 1 && callback_order[0] == i);
        }
    }

    /* All eight, none refusing or each in turn: they run in order and stop at the refusal. */
    for (int stop = -1; stop < 8; ++stop) {
        reset(32, 32, 1);
        mr_zones[2][1].flags = 0xFF00;
        memcpy(mr_predicates[2], callbacks, sizeof(callbacks));
        reject = stop;
        run_expect(stop < 0);
        CHECK(callback_count == (stop < 0 ? 8 : stop + 1));

        /* In order from the first. */
        for (int i = 0; i < callback_count; ++i) {
            CHECK(callback_order[i] == i);
        }
    }

    /* Flags with no predicates set reveal. */
    reset(32, 32, 1);
    mr_zones[2][1].flags = 0xFF00;
    run_expect(1);
    CHECK(!callback_count);
    reset(32, 32, 1);
    mr_level = 19;
    mr_zones[0][1].flags = 0x100;
    mr_predicates[19][0] = cb0;
    reject = 0;
    run_expect(0);
    CHECK(callback_count == 1);
    reset(32, 32, 1);
    mr_zones[2][1].flags = 0x100;
    mr_zones[2][1].low = 5;
    mr_zones[2][1].high = 6;
    mr_predicates[2][0] = cb0;
    run_expect(0);
    CHECK(!callback_count);
}

/* Checks a round brush at centres in the corners, the middle and the edges: every pixel it covers
 * is revealed by its own zone's flags, with one tile load each, and none past row or column 510. */
static void geometry(void) {
    static const int centers[][2] = {
        {0, 0}, {1, 1}, {16, 16}, {31, 32}, {32, 31}, {256, 256}, {495, 495}, {510, 510}, {511, 511}
    };

    /* Each centre. */
    for (unsigned int c = 0; c < sizeof(centers) / sizeof(centers[0]); ++c) {
        int gx = centers[c][0], gy = centers[c][1], expected_loads = 0;

        reset(gx, gy, 0);

        /* Every zone and both packed nibbles occur, with different tile data. */
        for (int cell = 0; cell < 256; ++cell) {
            /* Each row of the cell. */
            for (int y = 0; y < 32; ++y) {
                /* Two pixels a byte, the first low. */
                for (int x = 0; x < 32; x += 2) {
                    int a = (x + 3 * y + cell) % 16, b = (x + 1 + 3 * y + cell) % 16;

                    tiles[cell][y * 16 + x / 2] = (unsigned char)(a | b << 4);
                }
            }
        }

        /* Zones not a multiple of 3 need hero mode 0x11, which the hero is not in. */
        for (int z = 1; z < 16; ++z) {
            mr_zones[2][z].flags = (z % 3) ? 1 : 0;
        }

        /* A disc of radius about 14 round (15, 15); bits outside are set, which paints nothing. */
        for (int y = 0; y < 32; ++y) {
            /* Each pixel of the row. */
            for (int x = 0; x < 32; ++x) {
                /* Outside the disc. */
                if ((x - 15) * (x - 15) + (y - 15) * (y - 15) > 200) {
                    mr_map.brush[y * 4 + x / 8] |= (unsigned char)(1 << (x & 7));
                }
            }
        }
        /* An already revealed bit must neither be reset nor load a tile. */
        mr_map.fog[gy * 64 + gx / 8] &= (unsigned char)~(1u << (gx & 7));
        func_L00_00248EF8(point);

        /* Every pixel of the map against the brush placed with (16, 16) on the centre. */
        for (int y = 0; y < 512; ++y) {
            /* Each pixel of the row. */
            for (int x = 0; x < 512; ++x) {
                int bx = x - gx + 16, by = y - gy + 16, reveal = (x == gx && y == gy);

                /* Under the disc and not the centre: a load, and revealed when its zone allows. */
                if (x < 511 && y < 511 && bx >= 0 && bx < 32 && by >= 0 && by < 32
                    && (bx - 15) * (bx - 15) + (by - 15) * (by - 15) <= 200 && !reveal) {
                    int cell = x / 32 + (y / 32) * 16, zone = (x % 32 + 3 * (y % 32) + cell) % 16;

                    ++expected_loads;
                    reveal = (zone % 3 == 0);
                }

                CHECK(hidden(x, y) == !reveal);
            }
        }

        CHECK(loads == expected_loads);
        check_guards();
    }
}

/* Checks that nothing runs before the map is ready, that a projection off the map loads nothing,
 * and the alternate level and the map's last row and column. */
static void projection_bounds(void) {
    static const float invalid[] = {-2.0f, 511.0f, -10000.0f, 10000.0f, INFINITY, -INFINITY, NAN};

    reset(32, 32, 0);
    mr_ready = 0;
    func_L00_00248EF8(NULL);
    CHECK(!projects && !loads);

    /* Each bad value on each axis. */
    for (unsigned int i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        /* x, then y. */
        for (int axis = 0; axis < 2; ++axis) {
            reset(32, 32, 0);
            projection[axis] = invalid[i] / 512;
            func_L00_00248EF8(point);
            CHECK(projects == 1 && !loads);
            check_guards();
        }
    }

    /* A little off the top-left corner, with the alternate flag, which projects on level 102. */
    reset(0, 0, 0);
    projection[0] = -1.75f / 512;
    projection[1] = -1.25f / 512;
    mr_alternate = 0x10000;
    func_L00_00248EF8(point);
    CHECK(projected_level == 102 && loads == 256);
    reset(511, 511, 0);
    projection[0] = 510.75f / 512;
    projection[1] = 510.5f / 512;
    func_L00_00248EF8(point);
    CHECK(loads == 256 && hidden(511, 510) && hidden(510, 511));
}

/* Runs each check. */
int main(void) {
    filters();
    predicates();
    geometry();
    projection_bounds();
    puts("map reveal: OK");

    return 0;
}
