/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The RAC1 host's expanded moby grid (moby_grid.c): colliding keys, removal and slot reuse, the
 * game's off-grid position, and a table past 65,536 entries. The cells and ids are picked here. */
#include <stdio.h>
#include <stdlib.h>

#include "../game/rac1/host/moby_grid.c"

/* The guest memory, allocated by main at the expanded size. */
OPENRAC_GUEST_GLOBAL uint8_t* openrac_guest_base;
/* The size of the guest memory in bytes. */
OPENRAC_GUEST_GLOBAL uint32_t openrac_guest_ram_size;

/* Reports one program load, so the grid counts as set up. */
uint32_t rac1_program_loads(void) {
    return 1;
}

/* Fails the test: no check here makes the game crash. */
void openrac_game_crash(const char* reason) {
    fprintf(stderr, "unexpected game crash: %s\n", reason);
    abort();
}

/* Fails the test: the expanded grid never fills here. */
void game_rac1_warn_moby_grid_full(void) {
    fprintf(stderr, "unexpected expanded moby grid exhaustion\n");
    abort();
}

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "%d: %s\n", __LINE__, #condition);                                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

/* Returns whether cell (x, y) holds exactly one moby, `id`. */
static int cell_has(unsigned x, unsigned y, uint16_t id) {
    int count = 0;
    const gaddr entries = rac1_expanded_grid_cell(x, y, &count);

    return count == 1 && GREF(uint16_t, entries) == id;
}

/* Runs the checks of the file comment in order. */
int main(void) {
    openrac_guest_base = calloc(1, GUEST_RAM_EXPANDED_SIZE);
    CHECK(openrac_guest_base != NULL);
    openrac_guest_ram_size = GUEST_RAM_EXPANDED_SIZE;
    const gaddr base = rac1_expanded_grid_base();

    /* These three keys differ by one hash-table length, so they start at the same slot. */
    CHECK(grid_add(base, 64, 64, 41));
    CHECK(grid_add(base, 64, 96, 42));
    const gaddr first = grid_cell_address(base, 64, 64, 0);

    CHECK(first != 0);
    CHECK(cell_has(64, 64, 41));
    CHECK(cell_has(64, 96, 42));

    /* Removing the first cell leaves a tombstone before the still-live second key. */
    CHECK(grid_remove(base, 64, 64, 41));
    CHECK(grid_cell_address(base, 64, 64, 0) == 0);
    CHECK(cell_has(64, 96, 42));

    /* A new colliding key reuses the tombstone without hiding the key after it. */
    CHECK(grid_add(base, 64, 128, 43));
    CHECK(grid_cell_address(base, 64, 128, 0) == first);
    CHECK(cell_has(64, 128, 43));
    CHECK(cell_has(64, 96, 42));
    CHECK(!cell_has(64, 64, 41));

    /* DeleteMoby's 0x807F7F7F takes a moby off the grid, as in retail. */
    const gaddr moby = 0x100000;

    GREF(float, moby) = 5.5f * 16384.0f;
    GREF(float, moby + 4u) = 6.5f * 16384.0f;
    GREF(float, moby + 0xCu) = 100.0f;
    GREF(uint32_t, moby + 0xACu) = 7;
    game_rac1_update_expanded_moby_grid(moby, 0x06050605u);
    CHECK(cell_has(5, 6, 7));
    game_rac1_update_expanded_moby_grid(moby, 0x807F7F7Fu);
    CHECK(!cell_has(5, 6, 7));

    /* The table holds more than 65,536 entries; one past that still lands in its cell. */
    for (uint32_t i = 0; i < 65537; ++i) {
        /* Rows of 8128 cells, starting at cell (64, 64). */
        const unsigned x = 64u + i % 8128u;
        const unsigned y = 64u + i / 8128u;

        CHECK(grid_add(base, x, y, (uint16_t)i));
    }

    CHECK(cell_has(64u + 65536u % 8128u, 64u + 65536u / 8128u, (uint16_t)65536u));

    free(openrac_guest_base);

    return 0;
}
