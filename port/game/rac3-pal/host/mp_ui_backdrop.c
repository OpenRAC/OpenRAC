/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The backdrop of level 39's menus across a wide window, offline and behind the online front end,
 * and where the menus' own shapes are in memory. The elements it moves are the game's: they are
 * back in their places when it has drawn. */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "mp/game_protos.h"
#include "mp_front.h"
#include "mp_ui_parts.h"
#include "ui2d.h"

/* The menus' picture group (D_L39_0024CD50), whose page holds every element they draw, and the ids
 * of the elements in the frame they share (D_L39_003D2880). */
#ifdef RAC3_PAL
#define PICTURE_GROUP 0x0024CD50u
#define FRAME_IDS 0x003D2880u
#else
#define PICTURE_GROUP 0x0024CE50u
#define FRAME_IDS 0x003D2980u
#endif

/* The GUI's page (func_003E6DE8): what it draws is in 35 slots (func_003E60C8), and its elements
 * are in a table by id, 0x400 entries of an id and an address (func_003E66A0). An element keeps
 * its flags at +0xC (bit 0: it is drawn, gui_element_draw_if_visible) and its place, in shares of
 * the screen, at +0x10. */
#define GUI_PAGES 0x4u
#define GUI_PAGE_NUMBER 0x14u
#define GUI_SLOTS 0x50u
#define GUI_SLOT_COUNT 0x23
#define GUI_TABLE 0x1CCu
#define GUI_TABLE_COUNT 0x400u
#define ELEMENT_FLAGS 0xCu
#define ELEMENT_VISIBLE 1u
#define ELEMENT_X 0x10u
#define ELEMENT_WIDTH 0x18u
/* A shape's element keeps the archive its shape is in; the frame's title plate is one. */
#define ELEMENT_SHAPES 0x44u
#define TITLE_PLATE_ID (FRAME_IDS + 4u * 6u)
/* The menus' backdrop: two strips of one picture, each two screens wide, side by side
 * (mp_menu_frame_elements_create, func_L39_006888B8). */
#define BACKDROP_IDS (FRAME_IDS + 0x10u)
#define BACKDROP_STRIP 2.0f
/* How far the backdrop moves in a frame at most, in screens. */
#define BACKDROP_SPEED (1.0f / 3600.0f)

/* Returns the address of the GUI's page, 0 for none. */
static gaddr gui_page(void) {
    const gaddr pages = GREF(gaddr, PICTURE_GROUP + GUI_PAGES);
    const gaddr number = pages ? GREF(gaddr, pages + GUI_PAGE_NUMBER) : 0;
    const gaddr holder = pages && number < 5u ? GREF(gaddr, pages + 4u * number) : 0;

    return holder ? GREF(gaddr, holder) : 0;
}

/* Returns the address of element `id` of `page`, 0 for none. */
static gaddr gui_element(gaddr page, uint32_t id) {
    for (uint32_t n = 0; n < GUI_TABLE_COUNT; n++) {
        const uint32_t place = (id % 0x400u + (id % 0x3FFu) * n + n) % GUI_TABLE_COUNT;
        const gaddr entry = page + GUI_TABLE + 8u * place;
        const gaddr element = GREF(gaddr, entry + 4u);

        if (element == 0 || element >= GUEST_RAM_SIZE) {
            return 0;
        }
        if (GREF(uint32_t, entry) == id) {
            return element;
        }
    }

    return 0;
}

gaddr rac3_mp_ui_shapes(void) {
    const gaddr page = gui_page();
    const gaddr plate = page ? gui_element(page, GREF(uint32_t, TITLE_PLATE_ID)) : 0;

    return plate ? GREF(gaddr, plate + ELEMENT_SHAPES) : 0;
}

/* The backdrop's two strips while the port draws one of them, and what the game had there. */
typedef struct backdrop_strips {
    gaddr drawn;
    gaddr spare;
    float x;
    float width;
    uint32_t spare_flags;
} backdrop_strips;

/* Moves the menus' backdrop on by a frame and places it over the whole window. The game slides its
 * two strips past a 4:3 picture: a wider one shows black at a side and a line where they meet, dark
 * where a pixel is missing between them and bright where they overlap, as they are half see-through.
 * One strip is enough for the port, which pans it to its ends and back; the other is not drawn. It
 * cannot wait outside the window: a 2D place is 16 bits, so one more than three screens to the left
 * comes back in at the right, over the first. Returns 0 when the GUI has no strips. */
static int place_backdrop(gaddr page, backdrop_strips* strips) {
    static float turn;
    const float window = openrac_game_picture_wider();
    /* Past twice the game's picture the strip is stretched rather than left short. */
    const float width = fmaxf(BACKDROP_STRIP, window * 1.01f);
    /* What the strip has to spare on each side, less a pixel or two. */
    const float spare = fmaxf((width - window) * 0.5f - 0.004f, 0.0f);

    strips->drawn = page ? gui_element(page, GREF(uint32_t, BACKDROP_IDS)) : 0;
    strips->spare = page ? gui_element(page, GREF(uint32_t, BACKDROP_IDS + 4u)) : 0;
    if (!strips->drawn || !strips->spare) {
        return 0;
    }

    /* It slows down towards each end. */
    turn = fmodf(turn + BACKDROP_SPEED / fmaxf(spare, 0.05f), 6.2831853f);

    strips->x = GREF(float, strips->drawn + ELEMENT_X);
    strips->width = GREF(float, strips->drawn + ELEMENT_WIDTH);
    strips->spare_flags = GREF(uint32_t, strips->spare + ELEMENT_FLAGS);

    const float middle = 0.5f + spare * sinf(turn);

    GREF(float, strips->drawn + ELEMENT_X) = middle;
    GREF(float, strips->drawn + ELEMENT_WIDTH) = width;
    GREF(uint32_t, strips->spare + ELEMENT_FLAGS) = strips->spare_flags & ~ELEMENT_VISIBLE;
    /* It moves by less than a pixel a frame. */
    rac3_ui2d_slide((middle - width * 0.5f) * PICTURE_W, width * PICTURE_W);

    return 1;
}

/* Puts the strips back as the game had them. */
static void restore_backdrop(const backdrop_strips* strips) {
    rac3_ui2d_slide(0.0f, 0.0f);
    GREF(float, strips->drawn + ELEMENT_X) = strips->x;
    GREF(float, strips->drawn + ELEMENT_WIDTH) = strips->width;
    GREF(uint32_t, strips->spare + ELEMENT_FLAGS) = strips->spare_flags;
}

int mp_ui_draw_backdrop(int a0) {
    const gaddr page = gui_page();
    backdrop_strips strips;

    if (!place_backdrop(page, &strips)) {
        return mp_func_L39_005D69C0__game(a0);
    }

    const gaddr slots = page + GUI_SLOTS;
    gaddr kept[GUI_SLOT_COUNT];

    memcpy(kept, G(slots), sizeof kept);
    memset(G(slots), 0, sizeof kept);
    GREF(gaddr, slots) = strips.drawn;
    rac3_front_spread(1);

    const int result = mp_func_L39_005D69C0__game(a0);

    rac3_front_spread(0);
    memcpy(G(slots), kept, sizeof kept);
    restore_backdrop(&strips);

    return result;
}

int mp_ui_draw_elements(int a0) {
    backdrop_strips strips;
    const int placed = place_backdrop(gui_page(), &strips);
    const int result = mp_func_L39_005D69C0__game(a0);

    if (placed) {
        restore_backdrop(&strips);
    }

    return result;
}
