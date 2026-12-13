/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: the Ship Shack's list for the mods (openrac_api vendor_paint_color_set,
 * vendor_row_add).
 *
 * The vendor's list is the vendor state's 54 rows of 28 bytes at +0x140 (the icon, the price, the
 * mask, the value, one more word, the name's address and its text id), the count at +0x740 and the
 * cursor at +0x80, the menu's state at +0 and its mode at +0x50; shop_build_vendor_list_by_flags
 * fills it with the Ship Shack's parts and paints the ship does not have. A mod's rows go after those, as many as it adds: the list then holds a
 * window of them all, WINDOW rows around the cursor, which UpdateShopMenuInput moves as the cursor
 * nears its ends, and the rows past the window stay free for a mod that writes its own. The game
 * reads the rows as its own (the preview, the purchase, the names, the icons). rac2-decomp's C asks
 * here (games/rac2/decomp-patches, hostgen.json "host_functions"): openrac_rac2_ship_list_built at
 * the end of the build, openrac_rac2_ship_list_step before the cursor moves, and
 * openrac_rac2_ship_row_color for an icon the game's colour table has none for.
 */
#include "ship_shack.h"

#include <stdint.h>
#include <string.h>

#include "openrac/guest.h"

/* The vendor state's list (shop_build_vendor_list_by_flags, UpdateShopMenuInput). */
#define ROWS_AT 0x140u
#define ROW_BYTES 28u
#define COUNT_AT 0x740u
#define CURSOR_AT 0x80u
#define MODE_AT 0x50u
#define SLOTS 54
/* The vendor mode of the Ship Shack. */
#define MODE_SHIP 2
/* The rows of the window: the slots past it stay a mod's own (Showroom Star Explorer's paint). */
#define WINDOW 48
/* The rows the list draws on each side of the cursor (shop_draw_vendor_item_list: -5 to +6), and one
 * more, so the window moves before a row past it would show. */
#define MARGIN 7

/* A row's words, as the game's. */
enum {
    ICON,
    PRICE,
    MASK,
    VALUE,
    EXTRA,
    NAME,
    TEXT,
    WORDS
};

/* The paint's bits of the ship word (the game's mask, and the port's 8 bits). */
#define PAINT_MASK 0x1F0000u
#define PAINT_WIDE 0xFF0000u
#define PAINT_SHIFT 16
#define PAINTS 256
#define NO_COLOR UINT32_MAX

/* The mods' rows, their names in game memory, and their text ids (the game's text lookup answers
 * them: rac2_ship_shack_text). */
#define MOD_ROWS 256
#define NAME_BYTES 96
#define TEXT_FIRST 0x7D00

typedef struct {
    uint32_t mask, value;
    int32_t price, skill_points;
} ModRow;

static ModRow mod_rows[MOD_ROWS];
static int mod_count;
static gaddr names;
static uint32_t colors[PAINTS];
static int colors_set;

/* The list as a whole (the game's rows, then the mods' the ship can buy), and the window. */
static uint32_t rows[SLOTS + MOD_ROWS][WORDS];
static int row_count, base, shown;
static gaddr list_state;

/* The mask the game applies: a paint's is the port's 8 bits (the paint's decomp patch). */
static uint32_t wide(uint32_t mask) {
    return mask == PAINT_MASK ? PAINT_WIDE : mask;
}

int rac2_ship_shack_color_set(int paint, uint32_t color) {
    /* The port's paints are 0-255 (8 bits of the ship word). */
    if (paint < 0 || paint >= PAINTS) {
        return 0;
    }

    /* Every paint starts with no colour of its own (all bits set), so the game's table answers. */
    if (!colors_set) {
        memset(colors, 0xFF, sizeof colors);
        colors_set = 1;
    }

    colors[paint] = color;

    return 1;
}

int rac2_ship_shack_row_add(
    uint32_t mask, uint32_t value, int price, int skill_points, const char* name
) {
    /* A row the game could not use is refused: the list full, no bits to set, a value outside its
     * mask, a negative price, or no name or one too long for its slot in game memory. */
    if (mod_count >= MOD_ROWS || mask == 0 || (value & ~wide(mask)) != 0 || price < 0
        || name == NULL || strlen(name) >= NAME_BYTES) {
        return 0;
    }

    /* The names' block in game memory, made at the first row (the game reads a row's name there). */
    if (names == 0) {
        names = openrac_guest_static(MOD_ROWS * NAME_BYTES);
    }

    memcpy(G(names + (gaddr)mod_count * NAME_BYTES), name, strlen(name) + 1);
    mod_rows[mod_count] = (ModRow){mask, value, price, skill_points};
    ++mod_count;

    return 1;
}

uint32_t rac2_ship_shack_text(int id) {
    /* Only the text ids handed to the mods' rows; any other id is the game's. */
    if (id < TEXT_FIRST || id >= TEXT_FIRST + mod_count) {
        return 0;
    }

    return names + (gaddr)(id - TEXT_FIRST) * NAME_BYTES;
}

static uint32_t* row_at(gaddr state, int slot) {
    return (uint32_t*)G(state + ROWS_AT + (gaddr)slot * ROW_BYTES);
}

/* Puts the window's rows in the slots. */
static void fill(gaddr state) {
    /* Each row of the window, from the whole list at base. */
    for (int i = 0; i < shown; ++i) {
        memcpy(row_at(state, i), rows[base + i], sizeof rows[0]);
    }
}

void game_openrac_rac2_ship_list_built(unsigned state, int progress, unsigned bits) {
    const int game = GREF(int32_t, state + COUNT_AT);
    const int cursor = GREF(int32_t, state + CURSOR_AT);

    /* With no mod's rows the list is the game's. */
    if (mod_count == 0 || game < 0 || game > SLOTS) {
        list_state = 0;
        return;
    }

    /* The row under the cursor, in the whole list; 0 as the Ship Shack opens (the vendor's state,
     * +0, is 0 only while its menu is open: the open sets it after the build). */
    const int opening = GREF(int32_t, state) != 0;
    const int was = list_state == state && !opening && cursor > 0 ? base + cursor : 0;

    row_count = 0;

    /* The game's own rows first, as its build left them. */
    for (int i = 0; i < game; ++i) {
        memcpy(rows[row_count++], row_at(state, i), sizeof rows[0]);
    }

    /* A mod's row, as the game's: left out while the ship has it or the player lacks its skill
     * points. */
    for (int i = 0; i < mod_count; ++i) {
        const ModRow* m = &mod_rows[i];

        /* The same test as the game's rows: the ship already has it, or too few skill points. */
        if ((bits & wide(m->mask)) == m->value || progress < m->skill_points) {
            continue;
        }

        uint32_t* r = rows[row_count++];

        r[ICON] = 0;
        r[PRICE] = (uint32_t)m->price;
        r[MASK] = m->mask;
        r[VALUE] = m->value;
        r[EXTRA] = 0;
        r[NAME] = names + (gaddr)i * NAME_BYTES;
        r[TEXT] = (uint32_t)(TEXT_FIRST + i);
    }

    shown = row_count < WINDOW ? row_count : WINDOW;
    base = was - shown / 2;

    /* The window stays inside the list: not past its end, then not before its start. */
    if (base > row_count - shown) {
        base = row_count - shown;
    }

    /* A list shorter than the window starts at its first row. */
    if (base < 0) {
        base = 0;
    }

    fill(state);
    GREF(int32_t, state + COUNT_AT) = shown;
    GREF(int32_t, state + CURSOR_AT) = was - base;
    list_state = state;
}

void game_openrac_rac2_ship_list_step(unsigned state, int direction) {
    /* Only a list this file filled, and only while the vendor is the Ship Shack. */
    if (state != list_state || GREF(int32_t, state + MODE_AT) != MODE_SHIP) {
        return;
    }

    int32_t* cursor = &GREF(int32_t, state + CURSOR_AT);

    /* A row a mod wrote past the window: the window stays. */
    if (*cursor < 0 || *cursor >= shown) {
        return;
    }

    /* The window moves one row with the cursor near its edge, while the list has rows past it,
     * so the cursor keeps pointing at the same row. */
    if (direction > 0 && *cursor >= shown - MARGIN && base + shown < row_count) {
        ++base;
        --*cursor;
        fill(state);
    } else if (direction < 0 && *cursor < MARGIN && base > 0) {
        --base;
        ++*cursor;
        fill(state);
    }
}

unsigned game_openrac_rac2_ship_row_color(unsigned row) {
    const uint32_t mask = GREF(uint32_t, row + MASK * 4u);

    /* Only a paint row has a mod's colour; for any other row, or with none set, the game's table. */
    if (!colors_set || (mask != PAINT_MASK && mask != PAINT_WIDE)) {
        return NO_COLOR;
    }

    return colors[(GREF(uint32_t, row + VALUE * 4u) >> PAINT_SHIFT) & (PAINTS - 1)];
}
