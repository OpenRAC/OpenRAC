/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal: where the items of single player's picture menus are (menu_grids.h). A pause
 * menu page is up while its screen record runs. The places are the game's own, in parts of the
 * screen, the same in every level. Sources: weapon_menu_update (func_L01_004863D8),
 * gadget_page_update (func_L01_00487930), quick_select_menu_build and quick_select_cursor_move
 * (func_L01_00489C68), collection_screen_update (func_L01_0048D588), vendor_draw_weapon_strip
 * (func_L01_004BED50), vendor_ship_list_draw (func_L01_004C48D0), vendor_icon_list_draw
 * (func_L01_004C3EB8).
 */
#include "menu_grids.h"

#include <math.h>
#include <stdint.h>

#include "exec.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac3_version.h"
#include "ui_adapter.h"

/* A level's program: single player's levels, below the multiplayer menus. */
#define FIRST_LEVEL 1
#define MP_MENUS 39
/* A word of the loaded level, by its address `a` on Veldin. */
#define LEVEL_WORD(a) GREF(int32_t, OPENRAC_LDATA(1, (gaddr)(a)))

/* The pages' screen records: their first word is 1 while the page runs. */
#define WEAPONS_RECORD LEVEL_WORD(RAC3_LADDR(1, 0x001E07B0u))
#define GADGETS_RECORD LEVEL_WORD(RAC3_LADDR(1, 0x001E0830u))
#define QUICK_RECORD LEVEL_WORD(RAC3_LADDR(1, 0x001E0850u))
#define ITEMS_RECORD LEVEL_WORD(RAC3_LADDR(1, 0x001E08E0u))
#define RUNNING 1

/* The pages' cursors. */
#define WEAPONS_COLUMN LEVEL_WORD(RAC3_LADDR(1, 0x001D855Cu))
#define WEAPONS_ROW LEVEL_WORD(RAC3_LADDR(1, 0x001D8560u))
#define GADGETS_COLUMN LEVEL_WORD(RAC3_LADDR(1, 0x001D86E8u))
#define GADGETS_ROW LEVEL_WORD(RAC3_LADDR(1, 0x001D86ECu))
#define QUICK_COLUMN LEVEL_WORD(RAC3_LADDR(1, 0x001D8838u))
#define QUICK_ROW LEVEL_WORD(RAC3_LADDR(1, 0x001D883Cu))
#define QUICK_SLOT LEVEL_WORD(RAC3_LADDR(1, 0x001D8844u))
#define QUICK_GRID LEVEL_WORD(RAC3_LADDR(1, 0x001D8848u))
#define ITEMS_CURSOR LEVEL_WORD(RAC3_LADDR(1, 0x001D8BE0u))
#define QUICK_WEAPONS 20
#define RING_SLOTS 8

/* The vendor's record: its stage (1: open), its mode, how far its strip still scrolls, the item
 * selected, whether it asks to buy, and its items. */
#define VENDOR OPENRAC_LDATA(1, (gaddr)RAC3_LADDR(1, 0x002446C0u))
#define VENDOR_WORD(at) GREF(int32_t, VENDOR + (at))
#define VENDOR_STAGE VENDOR_WORD(0u)
#define VENDOR_MODE VENDOR_WORD(0x50u)
#define VENDOR_SCROLL VENDOR_WORD(0x6Cu)
#define VENDOR_SELECTED VENDOR_WORD(0x80u)
#define VENDOR_ASKS VENDOR_WORD(0x84u)
#define VENDOR_COUNT VENDOR_WORD(0x740u)
#define VENDOR_OPEN 1
#define MODE_WEAPONS 0
#define MODE_SHIP 2
#define MODE_ARMOR 3
#define MODE_SKINS 5

/* The strip, in pixels of a 512 x 416 screen: the selected item's box, how far apart the items are,
 * and the sides they are cut at. The game takes a step only within one item's scroll. */
#define STRIP_X 229.0f
#define STRIP_SIZE 56.0f
#define STRIP_LEFT 58.0f
#define STRIP_RIGHT 456.0f
#define STRIP_HEIGHT 416.0f

/* The skins' rows, in parts of the screen: their sides, the top of the row over the selected one,
 * the selected one's top and bottom, the bottom of the row under it. */
#define SKINS_LEFT 0.12f
#define SKINS_RIGHT 0.88f
static const float kSkinRows[4] = {0.69f, 0.7306f, 0.799f, 0.85f};

/* Boxes on the screen in parts of it: the first's middle, the step to the next, the size. */
typedef struct layout {
    float x, y;
    float step_x, step_y;
    float width, height;
} layout;

static const layout kWeapons = {0.124142f, 0.675796f, 0.0832f, 0.125787f, 0.0832f, 0.12f};
static const layout kGadgets = {0.13339f, 0.670686f, 0.09926f, 0.134671f, 0.09926f, 0.13f};
static const layout kQuickWeapons = {0.123885f, 0.427829f, 0.084309f, 0.124121f, 0.084f, 0.12f};
static const layout kQuickGadgets = {0.616063f, 0.705387f, 0.085946f, 0.106339f, 0.0859f, 0.106f};
static const layout kItems = {0.126141f, 0.702808f, 0.082965f, 0.113f, 0.082965f, 0.113f};

/* The Quick Select ring: its middle, its reach across and down, and a slot's size. */
#define RING_X 0.712999f
#define RING_Y 0.387995f
#define RING_REACH_X 0.140375f
#define RING_REACH_Y 0.162631f
#define RING_WIDTH 0.075f
#define RING_HEIGHT 0.09f
#define SLOT_ANGLE 0.785398f /* an eighth of a turn */

/* The box of `width` by `height` parts of the screen (`screen_w`, `screen_h`) about (x, y). */
static openrac_rac3_grid_cell box_at(
    float x, float y, float width, float height, const float screen[2]
) {
    return (openrac_rac3_grid_cell){(x - width * 0.5f) * screen[0],
                                    (y - height * 0.5f) * screen[1],
                                    (x + width * 0.5f) * screen[0],
                                    (y + height * 0.5f) * screen[1]};
}

/* Adds a row of `count` boxes of `at` to `out`: row `row`, moved `shift` steps to the right. */
static void add_row(
    openrac_rac3_menu_grid* out,
    const layout* at,
    int row,
    int count,
    float shift,
    const float screen[2]
) {
    /* Each item of the row. */
    for (int column = 0; column < count; ++column) {
        out->cells[out->count++] = box_at(
            at->x + ((float)column + shift) * at->step_x,
            at->y + (float)row * at->step_y,
            at->width,
            at->height,
            screen
        );
    }
}

/* The weapons page into `out`. */
static void weapons_page(openrac_rac3_menu_grid* out, const float screen[2]) {
    out->kind = OPENRAC_RAC3_GRID_WEAPONS;
    out->selected = WEAPONS_ROW * 10 + WEAPONS_COLUMN;
    add_row(out, &kWeapons, 0, 10, 0.0f, screen);
    add_row(out, &kWeapons, 1, 10, 0.0f, screen);
}

/* The gadgets page into `out`: its second row stands half a step in. */
static void gadgets_page(openrac_rac3_menu_grid* out, const float screen[2]) {
    out->kind = OPENRAC_RAC3_GRID_GADGETS;
    out->selected = GADGETS_ROW * 5 + GADGETS_COLUMN;
    add_row(out, &kGadgets, 0, 5, 0.0f, screen);
    add_row(out, &kGadgets, 1, 4, 0.5f, screen);
}

/* The items page into `out`. */
static void items_page(openrac_rac3_menu_grid* out, const float screen[2]) {
    out->kind = OPENRAC_RAC3_GRID_ITEMS;
    out->selected = ITEMS_CURSOR;
    add_row(out, &kItems, 0, 5, 0.0f, screen);
    add_row(out, &kItems, 1, 5, 0.0f, screen);
}

/* The Quick Select page's items into `out`: the weapons' four rows, then the gadgets' two. */
static void quick_page(openrac_rac3_menu_grid* out, const float screen[2]) {
    out->kind = OPENRAC_RAC3_GRID_QUICK;
    out->selected = QUICK_GRID == 0 ? QUICK_ROW * 5 + QUICK_COLUMN
                                    : QUICK_WEAPONS + QUICK_ROW * 4 + QUICK_COLUMN;

    /* The weapons. */
    for (int row = 0; row < 4; ++row) {
        add_row(out, &kQuickWeapons, row, 5, 0.0f, screen);
    }

    add_row(out, &kQuickGadgets, 0, 4, 0.0f, screen);
    add_row(out, &kQuickGadgets, 1, 4, 0.0f, screen);
}

/* The Quick Select page's ring into `out`: slot 0 at the top, the rest clockwise. */
static void quick_ring(openrac_rac3_menu_grid* out, const float screen[2]) {
    out->kind = OPENRAC_RAC3_GRID_RING;
    out->selected = QUICK_SLOT;
    out->count = RING_SLOTS;

    /* Each slot. */
    for (int i = 0; i < RING_SLOTS; ++i) {
        const float angle = (float)i * SLOT_ANGLE;

        out->cells[i] = box_at(
            RING_X + RING_REACH_X * sinf(angle),
            RING_Y - RING_REACH_Y * cosf(angle),
            RING_WIDTH,
            RING_HEIGHT,
            screen
        );
    }
}

/* The vendor's skins into `out`: the selected row and the ones over and under it are in sight. */
static void vendor_skins(openrac_rac3_menu_grid* out, const float screen[2]) {
    out->kind = OPENRAC_RAC3_GRID_SKINS;
    out->count = VENDOR_COUNT;
    out->selected = VENDOR_SELECTED;

    /* Each row in sight, from the one over the selected one down. */
    for (int row = 0; row < 3; ++row) {
        const int i = out->selected - 1 + row;

        /* The list has ends. */
        if (i >= 0 && i < out->count) {
            out->cells[i] = (openrac_rac3_grid_cell){SKINS_LEFT * screen[0],
                                                     kSkinRows[row] * screen[1],
                                                     SKINS_RIGHT * screen[0],
                                                     kSkinRows[row + 1] * screen[1]};
        }
    }
}

/* A vendor's list into `out`. Returns 1, or 0 while none takes the pad. */
static int vendor_list(openrac_rac3_menu_grid* out, const float screen[2]) {
    const int mode = VENDOR_MODE;
    const int count = VENDOR_COUNT;
    const int scroll = VENDOR_SCROLL;

    /* No vendor, or it asks whether to buy. */
    if (VENDOR_STAGE != VENDOR_OPEN || VENDOR_ASKS != 0 || count <= 0
        || count > OPENRAC_RAC3_GRID_CELLS_MAX) {
        return 0;
    }

    /* The skins are a list of texts. */
    if (mode == MODE_SKINS) {
        vendor_skins(out, screen);
        return 1;
    }

    /* The other modes have no list. */
    if (mode != MODE_WEAPONS && mode != MODE_SHIP && mode != MODE_ARMOR) {
        return 0;
    }

    const float scale = screen[1] / STRIP_HEIGHT;
    const float top = mode == MODE_WEAPONS ? 304.0f : mode == MODE_SHIP ? 297.0f : 299.0f;

    out->kind = OPENRAC_RAC3_GRID_STRIP;
    out->count = count;
    out->selected = VENDOR_SELECTED;
    out->ready = scroll >= -(int)STRIP_SIZE && scroll <= (int)STRIP_SIZE;

    /* Each item, cut at the strip's sides. */
    for (int i = 0; i < count; ++i) {
        const float x = STRIP_X + (float)scroll + (float)(i - out->selected) * STRIP_SIZE;
        const float left = fmaxf(x, STRIP_LEFT);
        const float right = fminf(x + STRIP_SIZE, STRIP_RIGHT);

        /* In sight. */
        if (left < right) {
            out->cells[i] =
                (openrac_rac3_grid_cell){left, top * scale, right, (top + STRIP_SIZE) * scale};
        }
    }

    return 1;
}

int openrac_rac3_menu_grids(openrac_rac3_menu_grid* out) {
    const int level = openrac_game_loaded_overlay();
    float screen[2];

    /* Only single player's levels have them. */
    if (rac3_exec_program() == RAC3_EXEC_MULTIPLAYER || level < FIRST_LEVEL || level >= MP_MENUS) {
        return 0;
    }

    rac3_ui_screen(&screen[0], &screen[1]);

    /* Each grid starts empty and ready. */
    for (int i = 0; i < OPENRAC_RAC3_GRIDS_MAX; ++i) {
        out[i] = (openrac_rac3_menu_grid){.ready = 1};
    }

    /* The page that runs; pages never run together. */
    if (WEAPONS_RECORD == RUNNING) {
        weapons_page(&out[0], screen);
    } else if (GADGETS_RECORD == RUNNING) {
        gadgets_page(&out[0], screen);
    } else if (ITEMS_RECORD == RUNNING) {
        items_page(&out[0], screen);
    } else if (QUICK_RECORD == RUNNING) {
        quick_page(&out[0], screen);
        quick_ring(&out[1], screen);
        return 2;
    } else {
        return vendor_list(&out[0], screen);
    }

    return 1;
}
