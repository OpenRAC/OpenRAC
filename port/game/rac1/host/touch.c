/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank: the touch pad's context and hints (game_host.h, openrac_game_touch), read
 * from game memory once a frame. Addresses are games/rac1's (PAL), mapped per disc by
 * rac1_version.h; data the game keeps per level goes through OPENRAC_DATA, as hostgen's C does.
 *
 * Outside a level: "front_end", or "cutscene" while a level loads. In a level, by game mode: 0
 * play, 3 pause ("menu", or "map" on the map page), 4 "dialog", 5 "vendor", else "cutscene". In
 * play, by the hero: Clank, Giant Clank, swimming, grinding, hoverboard, seated on a gun or in a
 * jet. Hints: a "press triangle" prompt (prompt()), the Hydro-Pack under water, the map's planet
 * with an infobot, the Quick Select page. Only reads. boot.c installs it (a constructor here would
 * be dropped at the link).
 */
#include "openrac/host_env.h"
#include "rac1.h"

/* The levels' count; a loaded overlay past it is the boot program. */
#define LEVELS 19
/* The boot program's game mode (6: the flight between planets) and the title loop's exit (a level
 * is on its way), as play.c reads them. */
#define BOOT_MODE RAC1_ADDR(0x0015F6E8u)
#define TITLE_EXIT RAC1_ADDR(0x0015F690u)
#define LEVEL_MODE OPENRAC_LDATA(0, RAC1_LADDR(00, 0x0015F6A8u))

/* The pause menu's page now (current_menu_page) and its map page (map_menu_page). The port moves
 * the game's data (OPENRAC_DATA), as the generated code reads it. */
#define MENU_PAGE OPENRAC_DATA(RAC1_ADDR(0x001D5F74u))
#define MAP_PAGE OPENRAC_DATA(RAC1_ADDR(0x001CF798u))
/* The Quick Select page, where L1 and R1 step through the slots (update_menu_item_slots). */
#define QUICK_PAGE OPENRAC_DATA(RAC1_ADDR(0x001CF538u))
/* The planet picked on the map (level_map_selection.level, map_state.h): O plays its infobot when
 * it is not 0 (draw_map_screen). */
#define MAP_LEVEL (OPENRAC_DATA(RAC1_ADDR(0x001A01F0u)) + 0x224u)

/* The items the hero has (item_available); 4 the Hydro-Pack, which R1 speeds up under water. */
#define ITEM_AVAILABLE RAC1_ADDR(0x0013D5C8u)
#define HYDRO_PACK 4u

/* The hero's block, his moby, state and vehicle mode (include/structs/hero.h). */
#define HERO RAC1_ADDR(0x0013F450u)
#define HERO_MOBY (HERO + 0x2080u)
#define HERO_STATE (HERO + 0x2084u)
#define HERO_VEHICLE_MODE (HERO + 0x20A4u)

/* The help prompt up now (try_set_help_message, force_help_message): its owner (0 none; 6 a vehicle
 * or a guided shot hiding the prompts), its frames left and its message. */
#define HELP_KEEPALIVE OPENRAC_DATA(RAC1_ADDR(0x0015F6B0u))
#define HELP_OWNER OPENRAC_DATA(RAC1_ADDR(0x0015F6B4u))
#define HELP_ID OPENRAC_DATA(RAC1_ADDR(0x00161388u))

/* The hero's states by what the pad shows for them (HeroStateId). */
static int swimming(int state) {
    return state >= 0x33 && state <= 0x37; /* swim, swim idle, dive, water surface move, entry */
}

/* Grinding a rail (states 0x28 to 0x2B, and 0x42) (assumed). */
static int grinding(int state) {
    return (state >= 0x28 && state <= 0x2B) || state == 0x42;
}

/* On the hoverboard (state 0x3E, and 0x6B to 0x6F) (assumed). */
static int on_hoverboard(int state) {
    return state == 0x3E || (state >= 0x6B && state <= 0x6F);
}

/* Seated (state 0x32, set only by these mobys): on a gun on Batalia, Gaspar and Hoven, in a jet on
 * Pokitaru, Gemlik and Drek's fleet. By the level: the hero's ship_moby is not cleared after a
 * jet. */
static const char* seated(int level) {
    return level == 11 || level == 13 || level == 17 ? "jet" : "turret";
}

/* Returns what the hero is doing in play, for the touch pad's layout. */
static const char* play_context(int level) {
    const int vehicle = GREF(unsigned char, HERO_VEHICLE_MODE);
    const int state = GREF(int, HERO_STATE);

    /* Vehicle mode 1 is Clank on his own (assumed). */
    if (vehicle == 1) {
        return "clank";
    }

    /* Vehicle mode 2 is Giant Clank (assumed). */
    if (vehicle == 2) {
        return "giant_clank";
    }

    /* Under water the pad shows the swim controls. */
    if (swimming(state)) {
        return "swim";
    }

    /* On a rail the pad shows the grind controls. */
    if (grinding(state)) {
        return "grind";
    }

    /* On the hoverboard the pad shows its controls. */
    if (on_hoverboard(state)) {
        return "hoverboard";
    }

    /* Seated on a gun or in a jet, by the level. */
    if (state == 0x32) {
        return seated(level);
    }

    return "foot";
}

/* A "press triangle" prompt's hint: the ship or a jet to board ("board"), a vendor ("buy"), or a
 * lift, a taxi, a teleporter, a giant Clank pad ("use"). Every prompt the game raises with a
 * message reads triangle (the mobys that call try_set_help_message), but for 0x53F1, a note on
 * Orxon. */
static const char* prompt(void) {
    const int owner = GREF(int, HELP_OWNER);
    const int id = GREF(int, HELP_ID);

    /* No prompt up, a prompt hidden by a vehicle, or Orxon's note: no hint. */
    if (owner == 0 || owner == 6 || id <= 0 || id == 0x53F1 || GREF(int, HELP_KEEPALIVE) <= 0) {
        return NULL;
    }

    /* The ship's prompt, or an owner of 7 (a jet), boards (assumed). */
    if (id == 0x53E4 || owner == 7) {
        return "board";
    }

    /* The vendor's prompts buy (assumed). */
    if (id == 0x53E3 || (id >= 0x271E && id <= 0x2721)) {
        return "buy";
    }

    return "use";
}

int rac1_touch(const char** context, const char* hints[OPENRAC_TOUCH_HINTS_MAX]) {
    const int level = openrac_game_loaded_overlay();

    /* Outside a running level the pad shows the title's menus or a level on its way. */
    if (level < 0 || level >= LEVELS || !rac1_level_running()) {
        /* The title's menus; a level on its way (the flight between planets, a load). */
        const int on_way = (level >= 0 && level < LEVELS) || GREF(short, TITLE_EXIT) != 0
                           || GREF(int, BOOT_MODE) == 6;
        *context = on_way ? "cutscene" : "front_end";
        return 0;
    }

    /* The level's game mode decides the layout. */
    switch (GREF(int, LEVEL_MODE)) {
        case 0: /* play */

            /* No hero moby in play: a scene holds the screen. */
            if (GREF(gaddr, HERO_MOBY) == 0) {
                *context = "cutscene";
                return 0;
            }

            *context = play_context(level);

            /* Under water the hint is the Hydro-Pack, if the hero has it; otherwise the prompt
             * up. */
            if (swimming(GREF(int, HERO_STATE))) {
                hints[0] = GREF(unsigned char, ITEM_AVAILABLE + HYDRO_PACK) != 0 ? "hydro" : NULL;
            } else {
                hints[0] = prompt();
            }

            return hints[0] != NULL ? 1 : 0;
        case 3: /* pause */

            /* The pause menu's pages other than the map; the Quick Select page hints its slots. */
            if (GREF(gaddr, MENU_PAGE) != MAP_PAGE) {
                *context = "menu";
                hints[0] = GREF(gaddr, MENU_PAGE) == QUICK_PAGE ? "slots" : NULL;
                return hints[0] != NULL ? 1 : 0;
            }

            *context = "map";

            /* A planet with an infobot picked: O plays it. */
            if (GREF(int, MAP_LEVEL) != 0) {
                hints[0] = "infobot";
                return 1;
            }

            return 0;
        case 4: /* dialog */
            *context = "dialog";
            return 0;
        case 5: /* vendor */
            *context = "vendor";
            return 0;
        default: /* a scene */
            *context = "cutscene";
            return 0;
    }
}
