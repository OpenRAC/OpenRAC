/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Render the real host wrapper into a draw recorder, without a game or assets. The expected
 * pieces are worked out by hand from the panel sizes the test sets up. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rac1.h"
/* Stops the test with the failed line and condition when `c` is false. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* The guest's memory, 2 MB, which GREF reads and writes. */
static uint32_t memory[0x200000 / 4];
/* The fix's on or off byte, which openrac_game_fix hands out. */
static unsigned char enabled;
/* Calls into the original, the capacity it saw, and the draws recorded. */
static int original_calls, original_cap, count;
/* The panel element the wrapper is called with. */
static const gaddr element = 0x1000;

/* One recorded sprite draw: its texture frame, place, size, alpha, mirror and texture window. */
struct Draw {
    int frame, x, y, w, h, alpha, flipped, u, v, uw, vh;
};
/* The draws of one call: three for the centre and three for each side. */
static struct Draw draws[9];

/* Returns the host pointer for guest `address`, which must lie in `memory`. */
void* test_memory(gaddr address) {
    CHECK(address < sizeof(memory));
    return (unsigned char*)memory + address;
}

/* Returns where level 0's datum sits, moved by 0x10000 so a wrong level read shows. */
gaddr test_level_data(int level, gaddr address) {
    CHECK(level == 0);
    return address + 0x10000; /* Deliberately not the source level's address. */
}

/* Returns the nanotech panel fix's byte, the only fix the wrapper asks for. */
const unsigned char* openrac_game_fix(const char* key) {
    CHECK(strcmp(key, "fix_nanotech_hud_panel") == 0);
    return &enabled;
}

/* Stands in for the frame lookup: frame `frame` of group 0x7580 is `frame` itself. */
int game_FUN_001ff960(int group, int frame) {
    CHECK(group == 0x7580);
    return frame;
}

/* Stands in for the texture lookup: a texture word whose low bit is the frame. */
unsigned long long game_FUN_001ffa10(int frame) {
    CHECK(frame == 0 || frame == 1);
    return (5ull << 26) | (5ull << 30) | (unsigned)frame;
}

/* Records one sprite draw in `draws`. */
void game_FUN_001f5450(
    int x, int y, int w, int h, int u, int v, int uw, int vh, long long colour, long long texture
) {
    CHECK(count < 9);
    draws[count++] = (struct Draw){
        (int)(texture & 1), x, y, w, h, (int)((colour >> 24) & 255), uw < 0, u, v, uw, vh
    };
}

/* Stands in for the original panel update: counts the call and records the capacity it reads. */
int game_FUN_L00_00239810__game(gaddr at) {
    CHECK(at == element);
    ++original_calls;
    original_cap = GREF(int, OPENRAC_LDATA(0, 0x15F81C));
    return 73;
}

/* Clears memory and lays out a panel element, a capacity of `capacity` and the panel's level data. */
static void setup(int capacity) {
    memset(memory, 0, sizeof(memory));
    count = original_calls = 0;
    GREF(int, element + 0x50) = 256;
    GREF(unsigned char, element + 0x70) = 8;
    GREF(int, 0x15EDA0) = capacity;
    GREF(int, 0x1415F8) = 3; /* Missing health must not shrink the capacity's panel. */
    GREF(int, OPENRAC_LDATA(0, 0x15F7F0)) = 8;
    GREF(int, OPENRAC_LDATA(0, 0x15F808)) = 14;
    GREF(int, OPENRAC_LDATA(0, 0x15F810)) = -16;
    GREF(int, OPENRAC_LDATA(0, 0x15F81C)) = 32;
    GREF(int, OPENRAC_LDATA(0, 0x15F820)) = 20;
}

/* Checks that the original ran once and the capacity and health it reads are left as set. */
static void preserved(void) {
    CHECK(original_calls == 1);
    CHECK(GREF(int, OPENRAC_LDATA(0, 0x15F81C)) == 32);
    CHECK(GREF(int, 0x1415F8) == 3);
}

/* Checks the panel's nine pieces at each capacity it is drawn for, then the cases that draw none. */
int main(void) {
    /* Capacities 4 to 8; the panel has a shape of its own at 4, 5 and 8. */
    for (int capacity = 4; capacity <= 8; ++capacity) {
        /* Capacities 6 and 7 have no shape of their own; 7 is checked further down. */
        if (capacity != 4 && capacity != 5 && capacity != 8) {
            continue;
        }

        setup(capacity);
        enabled = 0;
        CHECK(game_FUN_L00_00239810(element) == 73);
        CHECK(count == 0 && original_cap == 32);
        preserved();
        setup(capacity);
        enabled = 1;
        CHECK(game_FUN_L00_00239810(element) == 73);
        CHECK(count == 9 && original_cap == 0);
        preserved();
        const int half = capacity == 5 ? 32 : 48;
        const int height = (capacity == 4 ? 32 : 64) + 8;

        CHECK(draws[0].frame == 0 && draws[0].x == 256 - half);
        CHECK(draws[0].w == 2 * half && draws[0].h == 16);
        CHECK(draws[0].y == 12 && draws[0].v == 0 && draws[0].vh == 16);
        CHECK(draws[1].y == 28 && draws[1].h == height - 32);
        CHECK(draws[1].v == 16 && draws[1].vh == 1);
        CHECK(draws[2].y == 12 + height - 16 && draws[2].h == 16);
        CHECK(draws[2].v == 16 && draws[2].vh == 16);
        int area = 0;

        /* The centre column: three pieces of one frame, as wide as the panel. */
        for (int i = 0; i < 3; ++i) {
            CHECK(draws[i].frame == 0 && draws[i].x == 256 - half && draws[i].w == 2 * half);
            area += draws[i].w * draws[i].h;
        }

        /* The left side, then the right, which is the left mirrored. */
        for (int right = 0; right < 2; ++right) {
            const int at = 3 + 3 * right;
            const int edge = right ? 256 + half : 256 - half - 32;

            CHECK(draws[at].y == 12 && draws[at].h == 16);
            CHECK(draws[at].v == 0 && draws[at].vh == 16);
            CHECK(draws[at + 1].y == 28 && draws[at + 1].h == height - 32);
            CHECK(draws[at + 1].v == 16 && draws[at + 1].vh == 1);
            CHECK(draws[at + 2].y == 12 + height - 16 && draws[at + 2].h == 16);
            CHECK(draws[at + 2].v == 16 && draws[at + 2].vh == 16);

            /* The side's three pieces: frame 1, 32 wide, at the side's edge. */
            for (int i = at; i < at + 3; ++i) {
                CHECK(draws[i].frame == 1 && draws[i].x == edge && draws[i].w == 32);
                CHECK(draws[i].flipped == right && draws[i].alpha == 20);
                CHECK(draws[i].u == (right ? 32 : 0));
                CHECK(draws[i].uw == (right ? -32 : 32));
                area += draws[i].w * draws[i].h;
            }
        }
        /* The nine non-overlapping pieces fill one padded rectangle. */
        CHECK(area == (2 * half + 64) * height);
    }

    /* A panel halfway open is drawn narrower and fainter. */
    setup(5);
    enabled = 1;
    GREF(unsigned char, element + 0x70) = 4;
    CHECK(game_FUN_L00_00239810(element) == 73);
    CHECK(count == 9 && draws[0].w == 32 && draws[0].alpha == 10);
    preserved();
    /* A panel not shown at all is left to the original, which keeps its capacity. */
    setup(5);
    GREF(unsigned char, element + 0x70) = 0;
    CHECK(game_FUN_L00_00239810(element) == 73 && count == 0 && original_cap == 32);
    /* A capacity the fix has no shape for is left to the original. */
    setup(7);
    CHECK(game_FUN_L00_00239810(element) == 73 && count == 0);
    /* With the hero in vehicle 2 the wrapper leaves the panel to the original. */
    setup(8);
    GREF(unsigned char, 0x13F350 + 0x20A4) = 2;
    CHECK(game_FUN_L00_00239810(element) == 73 && count == 0);
    /* With the fix off the original's panel stays. */
    setup(5);
    enabled = 0;
    CHECK(game_FUN_L00_00239810(element) == 73 && count == 0 && original_cap == 32);

    return 0;
}

/* The shared host C, with the NTSC names above (tests/hud_panels_stub/rac1.h). */
#include "../game/rac1/host/hud_panels.c"
