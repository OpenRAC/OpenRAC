/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The memory card page's "MODS" badges, as Ratchet & Clank's and Going Commando's
 * (rac1/host/save_marks.c, rac2/host/save_marks.c): a slot whose save has mods in it says so, so a
 * player telling two saves apart does not have to open the launcher.
 *
 * The mark is a small file beside the save, `save<N>.bin.mods`, which the port's libmc writes and
 * removes as the game saves, and which openrac_game_save_modded reads (port/game/common/lib/mc.c).
 * The save file itself is never changed.
 *
 * The Load, Save and New Game pages are one page of the game's GUI, which func_003B6B90 builds
 * (frontbin; the boot program's func_003B6F48, and each level's copy for the pause menu): four
 * slots, each a picture of its save's planet (the element 0x4C0008 + slot) beside a panel of texts
 * that func_003B7390 fills each frame. The GUI draws its screens' elements once a frame
 * (func_003B3158 and its copies), so a badge is drawn after that draw, over the top right corner
 * of its slot's picture, in the game's font: the boot program's draw (func_003B3510) and
 * frontbin's (func_003B3158__frontbin) are wrapped here, the levels' (func_L01_00478B10) in hud.c,
 * which calls rac3_save_marks_draw_level. The elements are looked up as the GUI looks them up, on
 * the screen it drew, so a badge shows only while its picture does. While a question or the card's
 * work is on the page, its box goes over the slots, so the badges wait for the card's state to say
 * the page waits for a choice again.
 */
#include "save_marks.h"

#include <stdint.h>
#include <string.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/ui.h"
#include "rac3_version.h"

/* The GUI's manager and the marker its tables put in place of a removed element: the boot program
 * and frontbin keep them at one address (seen in game code: func_003B3510, func_003B3158,
 * func_003E66A0), a level at its own (Veldin's, relocated to the level loaded: func_L01_00478B10,
 * func_L01_00515668). */
#define FRONT_GUI RAC3_ADDR(0x001DA938u)
#define FRONT_REMOVED RAC3_ADDR(0x001DAA08u)
#define LEVEL_GUI OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001E15E0u))
#define LEVEL_REMOVED OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001E2448u))

/* The manager's table of screens at +4: its words are the screens, its word +0x14 the one in use,
 * one of the first five (seen in game code: func_003E6C08, func_003E6DE8). */
#define GUI_SCREENS 0x4u
#define SCREENS_CURRENT 0x14u
#define SCREENS_MAX 5

/* A screen's elements by id (seen in game code: func_003E6378, func_003E66A0): the screen's first
 * word points at a block whose table at +0x1C4 is two words, then 0x400 entries of {id, element}.
 * An id starts at its low ten bits and steps by its remainder by 0x3FF, plus one, each probe; an
 * entry with no element ends the search. */
#define SCREEN_TABLE 0x1C4u
#define TABLE_HEAD 0x8u
#define TABLE_SIZE 0x400u
#define TABLE_MASK 0x3FFu
#define ENTRY_BYTES 8u
#define ENTRY_ELEMENT 4u

/* The card page's elements (seen in game code: func_003B6B90, func_003B7C00): the container of the
 * four slots and a slot's picture, the first slot's id. */
#define PAGE_SLOTS 0x4C003Cu
#define SLOT_PICTURE 0x4C0008u

/* The memory card's state, the step its page's code is on. The page waits for a choice in two
 * states, 18 and 1 (after a save), the ones in which the front end shows the slots; any other is a
 * question or the card's work, whose box goes over the slots (seen in game code: func_003B7C00,
 * func_0039ADE0; measured on a level's Save page: 33 while it asks to overwrite, 25 while it
 * saves). */
#define CARD_STATE RAC3_ADDR(0x001D4CE8u)
#define CARD_WAITING 18
#define CARD_SAVED 1

/* An element's flags, bit 0 while it is shown, and its centre and size as fractions of the screen
 * (seen in game code: func_003EDAD0, func_L01_00516470, func_L01_00517538, func_003E9138). */
#define ELEMENT_FLAGS 0xCu
#define ELEMENT_SHOWN 0x1u
#define ELEMENT_X 0x10u
#define ELEMENT_Y 0x14u
#define ELEMENT_WIDTH 0x18u
#define ELEMENT_HEIGHT 0x1Cu

/* The first card's four slot summaries, 28 bytes each, at +0x30 of the memory card state: a
 * first word of 0 or less is an empty slot (seen in game code: func_0039E8E0, func_003B7390). */
#define CARD_ROWS (RAC3_ADDR(0x00142430u) + 0x30u)
#define CARD_ROW_BYTES 28u
#define SLOTS 4

/* The badge: in the font the GUI's draw leaves selected, the page's own (measured: font 0 in the
 * boot program, frontbin and a level), smaller, in the slots' colour (A, B, G, R), with a black
 * drop shadow a pixel down and right, as the slots' texts have. Its right edge and top sit inside
 * the picture's corner by a few pixels of the game's screen. The print's alignment 2 puts its
 * right edge at x (seen in game code: func_0038EBC8). */
#define BADGE_SCALE 0.75f
#define BADGE_COLOUR 0x8066CCFFull
#define BADGE_SHADOW 1
#define BADGE_SHADOW_COLOUR 0x80000000ull
#define BADGE_SHADOW_OFFSET 1.0f
#define BADGE_INSET_X 6.0f
#define BADGE_INSET_Y 4.0f
#define PRINT_RIGHT 2
/* About the room the badge takes, in the game's screen, and the picture the mods' boxes are in. */
#define BADGE_WIDTH 40.0f
#define BADGE_HEIGHT 12.0f
#define PICTURE_WIDTH 512.0f
#define PICTURE_HEIGHT 448.0f

/* One program's copy of the card page's draw: its GUI's manager and removed-element marker, and
 * its own copy of the font's print. */
typedef struct SavePageCopy {
    /* The address of its GUI's manager. */
    gaddr (*gui)(void);
    /* The address of the marker its GUI's tables hold for a removed element. */
    gaddr (*removed)(void);
    /* Prints `text` with its right edge at `x` and its top at `y`, in the badge's look. */
    void (*print)(float x, float y, gaddr text);
} SavePageCopy;

/* The badge's text, copied into guest memory once for the game's print. */
static const char kBadge[] = "MODS";

static gaddr badge_text;       /* The badge's text in guest memory, made on first use. */
static int marks_known[SLOTS]; /* 1 for each slot whose save has mods in it. */
/* Draws of the page left until the next look for marks; draw_badges sets it to 0 when the page
 * waits for a choice again after the card's work, so a save just written is looked at at once. */
static int marks_until_look;

/* The screen the GUI of manager `gui` drew last, 0 before it has one. */
static gaddr current_screen(gaddr gui) {
    const gaddr screens = GREF(uint32_t, gui + GUI_SCREENS);

    /* The manager is set up on the GUI's first use. */
    if (screens == 0) {
        return 0;
    }

    const int32_t current = GREF(int32_t, screens + SCREENS_CURRENT);

    /* An index outside the table names no screen. */
    if (current < 0 || current >= SCREENS_MAX) {
        return 0;
    }

    return GREF(uint32_t, screens + 4u * (gaddr)current);
}

/* The element of `id` on `screen`, as the GUI's own lookup finds it, skipping the entries that
 * hold `removed`; 0 for none. */
static gaddr find_element(gaddr screen, gaddr removed, uint32_t id) {
    const gaddr block = GREF(uint32_t, screen);

    /* A screen with no block has no elements. */
    if (block == 0) {
        return 0;
    }

    const gaddr entries = block + SCREEN_TABLE + TABLE_HEAD;

    /* Each probe of the id's sequence, until an empty entry ends it. */
    for (uint32_t n = 0; n < TABLE_SIZE; ++n) {
        const uint32_t index = ((id & TABLE_MASK) + (id % TABLE_MASK) * n + n) & TABLE_MASK;
        const gaddr entry = entries + index * ENTRY_BYTES;
        const gaddr element = GREF(uint32_t, entry + ENTRY_ELEMENT);

        /* An entry that never held an element: the id is not in the table. */
        if (element == 0) {
            return 0;
        }

        /* The id's own entry, unless its element was removed. */
        if (GREF(uint32_t, entry) == id && element != removed) {
            return element;
        }
    }

    return 0;
}

/* The element of `id` on `screen` while the GUI shows it, else 0. */
static gaddr shown_element(const SavePageCopy* copy, gaddr screen, uint32_t id) {
    const gaddr element = find_element(screen, copy->removed(), id);

    /* A screen without the card page has no such element; a hidden one is not drawn. */
    if (element == 0 || (GREF(uint32_t, element + ELEMENT_FLAGS) & ELEMENT_SHOWN) == 0) {
        return 0;
    }

    return element;
}

/* Draws the badge of each marked slot that holds a save over its picture, on the screen the GUI
 * of `copy` drew last, while the card page waits for a choice. */
static void draw_badges(const SavePageCopy* copy) {
    const int32_t state = GREF(int32_t, CARD_STATE);

    /* No choice waited for: the card's work may write a save, so its end looks for marks again. */
    if (state != CARD_WAITING && state != CARD_SAVED) {
        marks_until_look = 0;
        return;
    }

    const gaddr screen = current_screen(copy->gui());

    /* No screen drawn, or not the card page. */
    if (screen == 0 || shown_element(copy, screen, PAGE_SLOTS) == 0) {
        return;
    }

    openrac_game_save_marks_follow(marks_known, SLOTS, &marks_until_look);

    /* The badge's text goes into guest memory once. */
    if (badge_text == 0) {
        badge_text = openrac_guest_static(sizeof kBadge);
        memcpy(G(badge_text), kBadge, sizeof kBadge);
    }

    float screen_width = 0.0f;
    float screen_height = 0.0f;

    openrac_ui_screen(&screen_width, &screen_height);
    int marks[SLOTS] = {0};
    float rights[SLOTS] = {0.0f};
    float tops[SLOTS] = {0.0f};
    openrac_menu_row_box boxes[SLOTS] = {{0.0f, 0.0f, 0.0f, 0.0f}};

    /* A badge on each shown picture of a slot with a save and a mark. */
    for (int s = 0; s < SLOTS; ++s) {
        const gaddr picture = shown_element(copy, screen, SLOT_PICTURE + (uint32_t)s);
        const gaddr row = CARD_ROWS + CARD_ROW_BYTES * (gaddr)s;

        /* An empty slot, an unmarked one or one not drawn gets no badge. */
        if (picture == 0 || !marks_known[s] || GREF(int32_t, row) <= 0) {
            continue;
        }

        const float half_width = GREF(float, picture + ELEMENT_WIDTH) * 0.5f;
        const float half_height = GREF(float, picture + ELEMENT_HEIGHT) * 0.5f;
        const float right = (GREF(float, picture + ELEMENT_X) + half_width) * screen_width;
        const float top = (GREF(float, picture + ELEMENT_Y) - half_height) * screen_height;

        marks[s] = 1;
        rights[s] = right - BADGE_INSET_X;
        tops[s] = top + BADGE_INSET_Y;
        /* The mods' boxes are in the 512 x 448 picture. */
        boxes[s].width = BADGE_WIDTH * PICTURE_WIDTH / screen_width;
        boxes[s].height = BADGE_HEIGHT * PICTURE_HEIGHT / screen_height;
        boxes[s].x = rights[s] * PICTURE_WIDTH / screen_width - boxes[s].width;
        boxes[s].y = tops[s] * PICTURE_HEIGHT / screen_height;
    }

    /* A mod may draw the badges in this page's place. */
    if (openrac_menu_rows_save_marks(marks, SLOTS, boxes)) {
        return;
    }

    /* The badge of each marked slot. */
    for (int s = 0; s < SLOTS; ++s) {
        /* The others have none. */
        if (marks[s]) {
            copy->print(rights[s], tops[s], badge_text);
        }
    }
}

/* ---- The boot program's and frontbin's copies ---- */

/* The front end's GUI manager, the boot program's and frontbin's. */
static gaddr front_gui(void) {
    return FRONT_GUI;
}

/* The front end's removed-element marker. */
static gaddr front_removed(void) {
    return FRONT_REMOVED;
}

/* The boot program's print, in the badge's look. */
static void boot_print(float x, float y, gaddr text) {
    func_0038EBC8(
        x,
        y,
        BADGE_SCALE,
        BADGE_SCALE,
        BADGE_COLOUR,
        text,
        -1,
        PRINT_RIGHT,
        BADGE_SHADOW,
        BADGE_SHADOW_COLOUR,
        BADGE_SHADOW_OFFSET,
        BADGE_SHADOW_OFFSET
    );
}

/* The boot program's copy of the card page's draw. */
static const SavePageCopy kBoot = {front_gui, front_removed, boot_print};

/* The boot program's GUI draw: the game's screens, then the card page's badges. */
void func_003B3510(int context) {
    func_003B3510__game(context);
    draw_badges(&kBoot);
}

/* Frontbin's print, in the badge's look. */
static void frontbin_print(float x, float y, gaddr text) {
    func_0038E7E8__frontbin(
        x,
        y,
        BADGE_SCALE,
        BADGE_SCALE,
        BADGE_COLOUR,
        text,
        -1,
        PRINT_RIGHT,
        BADGE_SHADOW,
        BADGE_SHADOW_COLOUR,
        BADGE_SHADOW_OFFSET,
        BADGE_SHADOW_OFFSET
    );
}

/* Frontbin's copy of the card page's draw. */
static const SavePageCopy kFrontbin = {front_gui, front_removed, frontbin_print};

/* Frontbin's GUI draw: the game's screens, then the card page's badges. */
void func_003B3158__frontbin(int context) {
    func_003B3158__frontbin__game(context);
    draw_badges(&kFrontbin);
}

/* ---- A level's copy ---- */

/* The loaded level's GUI manager. */
static gaddr level_gui(void) {
    return LEVEL_GUI;
}

/* The loaded level's removed-element marker. */
static gaddr level_removed(void) {
    return LEVEL_REMOVED;
}

/* The level's print, in the badge's look. */
static void level_print(float x, float y, gaddr text) {
    func_L01_00410208(
        x,
        y,
        BADGE_SCALE,
        BADGE_SCALE,
        (int)BADGE_COLOUR,
        (int)text,
        -1,
        PRINT_RIGHT,
        BADGE_SHADOW,
        BADGE_SHADOW_COLOUR,
        BADGE_SHADOW_OFFSET,
        BADGE_SHADOW_OFFSET
    );
}

/* A level's copy of the card page's draw (the pause menu's Save and Load pages). */
static const SavePageCopy kLevel = {level_gui, level_removed, level_print};

void rac3_save_marks_draw_level(void) {
    draw_badges(&kLevel);
}
