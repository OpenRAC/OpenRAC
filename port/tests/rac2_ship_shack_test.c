/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Going Commando's Ship Shack list for the mods (ship_shack.c): the mods' rows after the game's, the
 * window the list holds and moves with the cursor, the names and the paints' icon colours. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game/rac2/host/ship_shack.c"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* Game memory of the test's own: the vendor state at STATE, the statics after it. */
#define MEMORY 0x10000u
#define STATE 0x1000u
static uint8_t memory[MEMORY];
uint8_t* openrac_guest_base = memory;
static gaddr statics = 0x4000u;

gaddr openrac_guest_static(uint32_t size) {
    const gaddr at = statics;

    statics += (size + 15u) & ~15u;
    return at;
}

static int32_t* word(gaddr at) {
    return (int32_t*)(memory + at);
}

/* The game's build: `count` rows, each its index in the price, the menu open (+0 = 0) or opening
 * (+0 = 2), the Ship Shack's mode. */
static void game_build(int count, int opening) {
    *word(STATE) = opening ? 2 : 0;
    *word(STATE + MODE_AT) = MODE_SHIP;

    /* Each of the game's rows: a wing's mask, and a price that tells it apart. */
    for (int i = 0; i < count; ++i) {
        uint32_t* r = row_at(STATE, i);

        memset(r, 0, ROW_BYTES);
        r[PRICE] = (uint32_t)(1000 + i);
        r[MASK] = 0xCu;
    }

    *word(STATE + COUNT_AT) = count;
}

static int price_at(int slot) {
    return (int)row_at(STATE, slot)[PRICE];
}

int main(void) {
    /* No mod's rows: the list is the game's. */
    game_build(20, 1);
    *word(STATE + CURSOR_AT) = 3;
    game_openrac_rac2_ship_list_built(STATE, 0, 0);
    CHECK(*word(STATE + COUNT_AT) == 20 && *word(STATE + CURSOR_AT) == 3 && price_at(0) == 1000);
    game_openrac_rac2_ship_list_step(STATE, 1);
    CHECK(*word(STATE + CURSOR_AT) == 3);

    /* Bad rows are refused. */
    CHECK(!rac2_ship_shack_row_add(0, 0, 5, 0, "None"));
    CHECK(!rac2_ship_shack_row_add(PAINT_MASK, 1u, 5, 0, "Outside the mask"));
    CHECK(!rac2_ship_shack_row_add(PAINT_MASK, 18u << 16, -1, 0, "Below zero"));
    CHECK(!rac2_ship_shack_row_add(PAINT_MASK, 18u << 16, 5, 0, NULL));

    /* Paints 18 to 117 (paint 200 still a row the ship has, so left out; 117 needs skill points). */
    for (int paint = 18; paint < 118; ++paint) {
        char name[32];

        snprintf(name, sizeof name, "Paint %d", paint);
        CHECK(rac2_ship_shack_row_add(
            PAINT_MASK, (uint32_t)paint << 16, 5, paint == 117 ? 9 : 0, name
        ));
    }

    CHECK(rac2_ship_shack_row_add(PAINT_MASK, 200u << 16, 5, 0, "Worn"));
    CHECK(rac2_ship_shack_text(TEXT_FIRST) != 0);
    CHECK(strcmp((const char*)G(rac2_ship_shack_text(TEXT_FIRST + 1)), "Paint 19") == 0);
    CHECK(
        rac2_ship_shack_text(TEXT_FIRST + 100) != 0 && rac2_ship_shack_text(TEXT_FIRST + 101) == 0
    );
    CHECK(rac2_ship_shack_text(0x3000) == 0);

    /* Opening, the ship wearing paint 200 (its 8 bits) and 0 skill points: 20 + 99 rows, the window's
     * 48 from the first. */
    game_build(20, 1);
    *word(STATE + CURSOR_AT) = 30;
    game_openrac_rac2_ship_list_built(STATE, 0, 200u << 16);
    CHECK(row_count == 119 && shown == WINDOW && base == 0);
    CHECK(*word(STATE + COUNT_AT) == WINDOW && *word(STATE + CURSOR_AT) == 0);
    CHECK(price_at(0) == 1000 && price_at(20) == 5);
    {
        const uint32_t* r = row_at(STATE, 20);
        CHECK(
            r[MASK] == PAINT_MASK && r[VALUE] == 18u << 16 && r[TEXT] == TEXT_FIRST
            && r[NAME] == rac2_ship_shack_text(TEXT_FIRST)
        );
    }

    *word(STATE) = 0;

    /* The cursor walks to the end (118 rows): the window follows it, MARGIN rows ahead. */
    for (int step = 0; step < 118; ++step) {
        game_openrac_rac2_ship_list_step(STATE, 1);
        int32_t* cursor = word(STATE + CURSOR_AT);

        /* The game's cursor move: down one, but not past the last row shown. */
        if (*cursor < *word(STATE + COUNT_AT) - 1) {
            ++*cursor;
        }

        CHECK(base + *cursor == step + 1);
        CHECK(*cursor <= WINDOW - MARGIN || base + shown == row_count);
    }

    CHECK(base == row_count - WINDOW && *word(STATE + CURSOR_AT) == WINDOW - 1);
    CHECK(price_at(WINDOW - 1) == 5 && row_at(STATE, WINDOW - 1)[VALUE] == 116u << 16);

    /* And back to the start, as the game moves the cursor before the step. */
    for (int step = 0; step < 118; ++step) {
        game_openrac_rac2_ship_list_step(STATE, -1);
        int32_t* cursor = word(STATE + CURSOR_AT);

        /* The game's cursor move: up one, but not above the first row. */
        if (*cursor > 0) {
            --*cursor;
        }

        CHECK(*cursor >= MARGIN - 1 || base == 0);
    }

    CHECK(base == 0 && *word(STATE + CURSOR_AT) == 0 && price_at(0) == 1000);

    /* A purchase rebuilds the list with the menu open: the cursor stays on its row in the whole list
     * (here 60, with the skill points for paint 117 now: 120 rows). */
    for (int step = 0; step < 60; ++step) {
        game_openrac_rac2_ship_list_step(STATE, 1);
        ++*word(STATE + CURSOR_AT);
    }

    CHECK(base + *word(STATE + CURSOR_AT) == 60);
    game_build(20, 0);
    game_openrac_rac2_ship_list_built(STATE, 9, 200u << 16);
    CHECK(row_count == 120 && base + *word(STATE + CURSOR_AT) == 60);

    /* Another vendor's state, or another mode, is not the Ship Shack's list. */
    {
        const int was = base;
        game_openrac_rac2_ship_list_step(STATE + 0x800u, 1);
        *word(STATE + MODE_AT) = 0;
        *word(STATE + CURSOR_AT) = WINDOW - 2;
        game_openrac_rac2_ship_list_step(STATE, 1);
        CHECK(base == was);
        *word(STATE + MODE_AT) = MODE_SHIP;
    }

    /* Icon colours: none set but for a paint a mod set; a part's row never has one. */
    CHECK(game_openrac_rac2_ship_row_color(STATE + ROWS_AT) == NO_COLOR);
    CHECK(!rac2_ship_shack_color_set(256, 0x00FF00u) && !rac2_ship_shack_color_set(-1, 0));
    CHECK(rac2_ship_shack_color_set(18, 0x0000FFu));
    game_build(1, 1);
    *word(STATE + ROWS_AT + MASK * 4) = (int32_t)PAINT_MASK;
    *word(STATE + ROWS_AT + VALUE * 4) = 18 << 16;
    CHECK(game_openrac_rac2_ship_row_color(STATE + ROWS_AT) == 0x0000FFu);
    *word(STATE + ROWS_AT + VALUE * 4) = 19 << 16;
    CHECK(game_openrac_rac2_ship_row_color(STATE + ROWS_AT) == NO_COLOR);
    *word(STATE + ROWS_AT + MASK * 4) = 0xC;
    *word(STATE + ROWS_AT + VALUE * 4) = 18 << 16;
    CHECK(game_openrac_rac2_ship_row_color(STATE + ROWS_AT) == NO_COLOR);
    CHECK(rac2_ship_shack_color_set(18, NO_COLOR));
    *word(STATE + ROWS_AT + MASK * 4) = (int32_t)PAINT_MASK;
    CHECK(game_openrac_rac2_ship_row_color(STATE + ROWS_AT) == NO_COLOR);

    puts("rac2_ship_shack: ok");

    return 0;
}
