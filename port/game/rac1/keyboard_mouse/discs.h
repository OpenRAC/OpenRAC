/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What the keyboard and mouse mod reads and calls of the game on each disc it knows, by the names
 * each disc's build of the port gives them (openrac_api.function). The PAL disc's are games/rac1's
 * in OpenRAC, the NTSC-U disc's its rac1/ntsc decompilation's, as in the lock-strafe's discs.h;
 * PAL v1's and NTSC-J's those the release views carry (port/game/rac1-pal1, rac1-jp).
 * Evidence: the per-disc addresses are (documented) by those decompilations; the structure offsets
 * below are (assumed) where a comment gives no other source.
 */

#pragma once

#include <stdint.h>

/* One disc's addresses and function names, as the keyboard and mouse reads them. */
struct KbmDisc {
    const char* version; /* openrac_api.version */
    /* The executable's: used as they are. */
    uint32_t hero;         /* the hero (Hero) */
    uint32_t quick_select; /* the Quick Select's eight slots: item ids, 0 for an empty one */
    uint32_t boot_mode;    /* the boot program's game mode: the title (0), the main menu (3), ... */
    /* The executable's, through relocate_data. */
    uint32_t page_menu; /* the menus' state: +4 the page shown (0 while one changes) */
    uint32_t dialog;    /* the freeze dialog (mode 4): +0 its kind */
    /* DrawMapScreen: the map widget's handler, which reads Circle to travel. Its name, not its
     * address: in a level the menus run from that level's copy of it, at another address. */
    const char* map_screen;
    /* Level 0's program's, through relocate_level_data(0, ...). */
    uint32_t level_mode; /* the game mode: 0 in play, 3 the pause menu, 5 a vendor, ... */
    /* The executable's, through relocate_data. */
    uint32_t pad_sticks;  /* the pad's sticks as floats, -1..1, x right, y down: right x, y, ... */
    uint32_t tilt_invert; /* the options' vertical camera invert word (the follow camera reads the
                           * stick's y negated while it is nonzero) */
    /* Level 0's program's, through relocate_level_data(0, ...). */
    uint32_t cameras; /* the camera block (0x3A0 bytes): +0x180 the current camera, +0x1B0 up */
    /* The game's functions the camera's reset calls. */
    const char* fast_cos;          /* float (float) */
    const char* fast_sin;          /* float (float) */
    const char* camera_look_along; /* void (u32 direction, float, float): look along a heading */
    /* The updates of the two kinds of menu widget the d-pad moves the focus between (a widget's
     * update is at +0): an item grid's (update_menu_grid_selection) and a text list's
     * (update_menu_entry_actions). */
    const char* grid_update;
    const char* list_update;
    /* The executable's, through relocate_data: an item grid icon's width and height (two floats, in
     * the units of the frame the grid is laid out in; draw_menu_item_grid). */
    uint32_t grid_icon_size;
    /* The executable's, through relocate_data: the effect bank's address (a word) and the effect
     * texture table, where the game's fonts are (key_prompts.h). */
    uint32_t font_bank;
    uint32_t font_table;
    /* Level 0's program's, through relocate_level_data(0, ...): the vendor's state (VendorMenu). */
    uint32_t vendor;
    /* The executable's, through relocate_data: the map screen's state (MapState, map_state.h). */
    uint32_t map_state;
};

/* A menu page (page_menu +4): its focused widget, its widgets, the widget it moves to next. */
#define OPENRAC_KBM_PAGE_FOCUS 0x40u
#define OPENRAC_KBM_PAGE_WIDGETS 0x44u /* 14 pointers, 0 for none */
#define OPENRAC_KBM_PAGE_WIDGET_COUNT 14
#define OPENRAC_KBM_PAGE_PENDING 0x80u
/* A widget: its rectangle on the screen, written each frame (x, y, w, h, s32), and a text list's
 * data (flags, items, the selected one). An item is 12 bytes, its s16 text 0 at the list's end. */
#define OPENRAC_KBM_WIDGET_RECT 0x18u
#define OPENRAC_KBM_LIST_FLAGS 0x30u
#define OPENRAC_KBM_LIST_ITEMS 0x34u
#define OPENRAC_KBM_LIST_SELECTED 0x40u
#define OPENRAC_KBM_LIST_ITEM_SIZE 12u
/* The links the d-pad moves the focus along (games/rac1 pause.c, MenuItemGridData and
 * MenuTextListData): an item grid's up, down, left and right; a text list's up and down. 0 for
 * none. */
#define OPENRAC_KBM_GRID_LINKS 0x4Cu
#define OPENRAC_KBM_GRID_LINK_COUNT 4
/* An item grid (MenuItemGridData, draw_menu_item_grid): its flags, margins (two floats), selected
 * cell, rows and columns; and the frame it is laid out in, its menu moby's (+0x14): the moby's
 * +0x78 points at it, whose +0x40 is its width and height (two floats). */
#define OPENRAC_KBM_GRID_FLAGS 0x30u
#define OPENRAC_KBM_GRID_MARGINS 0x34u
#define OPENRAC_KBM_GRID_SELECTED 0x3Cu
#define OPENRAC_KBM_GRID_ROWS 0x40u
#define OPENRAC_KBM_GRID_COLS 0x44u
#define OPENRAC_KBM_WIDGET_MOBY 0x14u
#define OPENRAC_KBM_MENU_MOBY_FRAME 0x78u
#define OPENRAC_KBM_FRAME_SIZE 0x40u
#define OPENRAC_KBM_LIST_UP 0x38u
#define OPENRAC_KBM_LIST_DOWN 0x3Cu

/* The camera block (cameras): the current camera, and the follow camera's up. */
#define OPENRAC_KBM_CAMERAS_CURRENT 0x180u
#define OPENRAC_KBM_CAMERAS_UP 0x1B0u
/* A camera: its rows (+0 the way it looks, in first person), its type's state, its id (0 the
 * follow camera behind Ratchet, 4 the first-person view). */
#define OPENRAC_KBM_CAMERA_STATE 0x70u
#define OPENRAC_KBM_CAMERA_ID 0x86u
#define OPENRAC_KBM_CAMERA_FIRST_PERSON 4
/* The follow camera's state: the eye (where it was put last), the point it orbits, the orbit (from
 * that point to the eye) and its smoothed copy the eye is placed by; the tilt's eased target w and
 * its rate; the turn's and tilt's locks (bit 0: no turning by the stick, bit 1: the tilt held by
 * the game). */
#define OPENRAC_KBM_FOLLOW_EYE 0x00u
#define OPENRAC_KBM_FOLLOW_TARGET 0x90u
#define OPENRAC_KBM_FOLLOW_ORBIT 0x130u
#define OPENRAC_KBM_FOLLOW_ORBIT_SMOOTH 0x140u
#define OPENRAC_KBM_FOLLOW_TILT 0x1B0u
#define OPENRAC_KBM_FOLLOW_TILT_RATE 0x1B4u
#define OPENRAC_KBM_FOLLOW_LOCKS 0x1B8u
/* The first-person view's state: how far it looks down (radians). */
#define OPENRAC_KBM_FIRST_PERSON_TILT 0x10u

/* The vendor's state (VendorMenu, vendor_menu.h): open (1) or not, the strip's slide, the
 * selected row, the purchase under way (0 none) and the rows. */
#define OPENRAC_KBM_VENDOR_STATE 0x00u
#define OPENRAC_KBM_VENDOR_OPEN 1
#define OPENRAC_KBM_VENDOR_SCROLL 0x4Cu
#define OPENRAC_KBM_VENDOR_CURSOR 0x58u
#define OPENRAC_KBM_VENDOR_PURCHASE 0x5Cu
#define OPENRAC_KBM_VENDOR_ROWS 0x210u

/* The map screen's state (MapState): whether a map is there, the loaded map (-1 none), and each
 * map's zoom (0.65..4) and pan (16.15 fixed point, 0..0x10000000; update_map_zoom_and_pan). */
#define OPENRAC_KBM_MAP_READY 0x24u
#define OPENRAC_KBM_MAP_ZOOM 0xB4u
#define OPENRAC_KBM_MAP_PAN_X 0x104u
#define OPENRAC_KBM_MAP_PAN_Y 0x154u
#define OPENRAC_KBM_MAP_LOADED 0x228u
#define OPENRAC_KBM_MAP_COUNT 20

/* In the hero, on both discs. */
#define OPENRAC_KBM_HERO_FACING 0x98u /* f32: the way he faces (rot.z) */
#define OPENRAC_KBM_HERO_ITEM 0x10B8u /* i32: the item in hand (items[0].item_id) */
/* His moby (u32); its +0xE0 is his up (the first person's turn's axis). */
#define OPENRAC_KBM_HERO_MOBY 0x2080u
#define OPENRAC_KBM_HERO_VEHICLE 0x20A4u /* u8: 0 on foot */
/* The item to take next (i32; what the Quick Select writes). */
#define OPENRAC_KBM_HERO_PENDING 0x20B8u

/* One field a line, in KbmDisc's order. */
/* clang-format off */
/* NOLINTNEXTLINE(readability-identifier-naming): test_kbm_discs.py reads the table by this name. */
static const KbmDisc k_kbm_discs[] = {
    {"pal",
     0x0013F450u,
     0x00141FA0u,
     0x0015F6E8u,
     0x001D5F70u,
     0x00193400u,
     "func_0021CE60",
     0x0015F6A8u,
     0x0013CB40u,
     0x0015EEDCu,
     0x00166D80u,
     "func_001F9F90",
     "func_001F9FA8",
     "func_L00_002E9DC8",
     "func_0021C840",
     "func_0021BB90",
     0x00160390u,
     0x0015F560u,
     0x0018D540u,
     0x001CA7C0u,
     0x001A01F0u},
    {"ntsc",
     0x0013F350u,
     0x00141EA0u,
     0x0015F604u,
     0x001D5BF0u,
     0x00193300u,
     "FUN_0021be60",
     0x0015F5C4u,
     0x0013CA40u,
     0x0015EDDCu,
     0x00166C80u,
     "FUN_001f9dc8",
     "FUN_001f9de0",
     "FUN_L00_002e8918",
     "FUN_0021b858",
     "FUN_0021abf8",
     0x00160290u,
     0x0015F460u,
     0x0018D440u,
     0x001CA4C0u,
     0x001A00F0u},
    /* PAL v1 (SCES-50916 v1.00) and NTSC-J (SCPS-15037): the PAL disc's names and addresses as the
     * release views carry them: data from release/release_names.json (names) and
     * release/data_moves.tsv, the dialog's on NTSC-J from host/rac1_version.h (RAC1_ADDR); the
     * functions' release names from release_names.json. Not yet run on these discs. */
    {"pal1",
     0x0013F350u,
     0x00141EA0u,
     0x0015F5E4u,
     0x001D5B70u,
     0x00193280u,
     "func_0021B958",
     0x0015F5A4u,
     0x0013CA40u,
     0x0015EDDCu,
     0x00166C80u,
     "func_001F98F8",
     "func_001F9910",
     "func_L00_002E82C0",
     "func_0021B350",
     "func_0021A6F0",
     0x00160250u,
     0x0015F460u,
     0x0018D3C0u,
     0x001CA440u,
     0x001A0070u},
    {"jp",
     0x0013F450u,
     0x00141FA0u,
     0x0015F6E8u,
     0x001D5D70u,
     0x00193400u,
     "func_0021DCC0",
     0x0015F6A8u,
     0x0013CB40u,
     0x0015EEDCu,
     0x00166D80u,
     "func_001FB0B8",
     "func_001FB0D0",
     "func_L00_002EA988",
     "func_0021D6A0",
     "func_0021CA48",
     0x00160390u,
     0x0015F560u,
     0x0018D540u,
     0x001CABC0u,
     0x0019FFF0u},
};
/* clang-format on */
