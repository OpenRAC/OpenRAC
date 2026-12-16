/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal: the on-screen pad's context and hints (game_host.h, openrac_game_touch), read
 * from the game's memory once a frame, as Going Commando's (rac2/host/touch.c). It only reads.
 *
 * Story levels (1 to 36), by the level's mode word (tools.c, rac3_level_mode; main_loop's switch):
 * 0 and 14 play; 3 the pause menu ("menu", or "map" on its map page); 4 the overlays: quick select
 * keeps play's context, the free camera is "look_around", the rest "dialog"; 5 a vendor; 7 a
 * moby's own screen, the Hacker's puzzle ("hacker"); 6 the ship's planet list, 8 a weapon's
 * upgrade and 18 the save screens ("dialog"); anything else a movie, a scene or a load
 * ("cutscene"). The buttons were checked in the PAL disc's code.
 *
 * In play by the hero (hero.h): a vehicle (state 0x31; its moby's class: the Turboslider, the
 * Hovership, the turret), swimming (hint "hydro" while Clank is on his back, which the fast
 * swim needs), grinding, dying ("default"), then by body: Clank, Giant Clank, the
 * Tyhrra-Guise ("disguise", the force fields' button codes), Qwark (body 5, the Vid-comics:
 * "vidcomic", hint "blaster" with a gun), else Ratchet: "foot", or "foot_strafe" when the camera is in lock-strafe or first
 * person, where R1's crouch moves to R2 and L1's look to L2.
 *
 * The multiplayer maps (40 on), by the local player mp_fixes.c follows: none (the match's end) is
 * "dialog", its pause menu "menu", a seat in a vehicle the driver's or "gunner" (hint "seats":
 * R2 swaps seats), dead "default", else on foot as above with the player's own camera mode. The
 * multiplayer menu (39) and everything else outside a level is "front_end".
 * Installed with the tools (tools.c, rac3_install_tools).
 */
#include <stdint.h>

#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac3_version.h"

/* The hero (D_001A4BE0, the same place on NTSC-U): his state, health and body. */
#define HERO_STATE RAC3_ADDR(0x001A71A4u)
#define HERO_HEALTH RAC3_ADDR(0x001A7430u)
/* The body the hero plays (hero.h body_kind, +0x20 from his state): 0 Ratchet, 1 Clank, 2 Giant
 * Clank, 3 the Tyhrra-Guise, 5 Qwark. */
#define HERO_BODY (HERO_STATE + 0x20u)
/* The vehicle he rides in state 0x31 (hero +0x19E0, func_L01_005143C0's). */
#define HERO_VEHICLE RAC3_ADDR(0x001A65C0u)
/* A short, nonzero while Clank's backpack is held off (hero +0x2884): no Hydro-Pack, so no fast
 * swim (R1). */
#define HERO_CLANK_AWAY RAC3_ADDR(0x001A7464u)
/* Qwark's gun (hero +0x1B04, a word: 0 none) and its ammo (+0x1B08): a Vid-comic pickup (class
 * 0x1677) gives both; Circle fires while there is ammo (func_L30_004E58F8). */
#define HERO_QWARK_GUN RAC3_ADDR(0x001A66E4u)
#define HERO_QWARK_AMMO RAC3_ADDR(0x001A66E8u)
/* The camera mode: 0 third person, 1 lock-strafe, 2 first person (camera_latch.c). */
#define CAMERA_SETTING RAC3_ADDR(0x001439F4u)

#define BODY_RATCHET 0
#define BODY_CLANK 1
#define BODY_GIANT_CLANK 2
#define BODY_DISGUISE 3
#define BODY_QWARK 5 /* the Vid-comics' hero */
#define STATE_VEHICLE 0x31
#define MOBY_CLASS 0xAAu /* a moby's class (a short) */
/* The vehicles the disc places (each level's moby instances and class table). */
#define CLASS_TURBOSLIDER 0x107C       /* the Insomniac Museum's and multiplayer's */
#define CLASS_TURBOSLIDER_STORY 0x1A17 /* Tyhrranosis, Aridia, level 20 */
#define CLASS_HOVERSHIP 0x107E
#define CLASS_TURRET 0x1AD5 /* Marcadia, the Kerwan Ranger missions */

/* The Vid-comics (levels 30 to 36), where Qwark is played. */
#define FIRST_VIDCOMIC 30
#define STORY_LEVELS 37 /* 1 to 36 (vid-comics included); 39 on: the multiplayer menu and maps */
#define FIRST_MP_MAP 40

/* The overlays' state (Veldin's 0x001EA6C0, +0x40: the overlay asked for) and the pause menu's
 * page (Veldin's 0x002E9F98, +0: 1 the main page, 2 the map), the loaded level's through
 * OPENRAC_LDATA. */
#define OVERLAYS RAC3_LADDR(1, 0x001EA6C0u)
#define OVERLAY_ASKED 0x40u
#define PAUSE_MENU RAC3_LADDR(1, 0x002E9F98u)
#define OVERLAY_LOOK 6
#define OVERLAY_QUICK 7
#define PAUSE_MAP 2

/* A multiplayer player (Horizon's libuya Player, read for reference only): whether its pause menu
 * is open, its vehicle, its slot. A vehicle: its moby and its driver. */
#define PLAYER_PAUSE_ON 0x2518u
#define PLAYER_VEHICLE 0x2528u
#define PLAYER_SLOT 0x2544u
#define VEHICLE_MOBY 0x2D0u
#define VEHICLE_DRIVER 0x2D8u
/* Each player slot's camera mode byte (the profile struct 0x001A5810, +0xA4). */
#define MP_CAMERA_MODES RAC3_MADDR(0x001A58B4u)
#define MP_SLOTS 8

int rac3_level_mode(uint32_t* mode);   /* tools.c */
gaddr rac3_mp_touch_player(void);      /* mp_fixes.c */
int rac3_mp_player_dead(gaddr player); /* mp_fixes.c */
/* Sets `context` to the on-screen pad's context this frame and fills `hints`. Returns how many. */
int rac3_touch(const char** context, const char* hints[OPENRAC_TOUCH_HINTS_MAX]);

/* Returns whether hero state `state` is one of the swimming states. */
static int swimming(int state) {
    return state == 0x12 || (state >= 0x32 && state <= 0x35);
}

/* Returns whether hero state `state` is one of the grinding states. */
static int grinding(int state) {
    return (state >= 0x27 && state <= 0x2A) || state == 0x3E;
}

/* Returns the context of a vehicle whose moby is `moby`, for its driver when `driver`. */
static const char* vehicle_context(gaddr moby, int driver) {
    const int kind = moby != 0 ? GREF(int16_t, moby + MOBY_CLASS) : 0;

    /* A seat other than the driver's only fires. */
    if (!driver) {
        return "gunner";
    }

    /* Each vehicle has its own set; the disc places no other. */
    switch (kind) {
        case CLASS_TURBOSLIDER:
        case CLASS_TURBOSLIDER_STORY:
            return "turboslider";
        case CLASS_HOVERSHIP:
            return "hovership";
        case CLASS_TURRET:
            return "turret";
        default:
            return "default";
    }
}

/* Returns Ratchet's on-foot context for camera mode `camera`: lock-strafe and first person move
 * R1's and L1's jobs to R2 and L2. */
static const char* foot_context(int camera) {
    return camera != 0 ? "foot_strafe" : "foot";
}

/* Returns the context in play on level `level`, and sets `*hint` to the hint shown with it. */
static const char* play_context(int level, const char** hint) {
    const int state = GREF(int32_t, HERO_STATE);

    *hint = NULL;

    /* A vehicle has its own buttons, by what it is. */
    if (state == STATE_VEHICLE) {
        const gaddr vehicle = GREF(gaddr, HERO_VEHICLE);

        return vehicle_context(vehicle, 1);
    }

    /* Swimming has its own buttons; the fast swim needs Clank's Hydro-Pack on his back. */
    if (swimming(state)) {
        *hint = GREF(int16_t, HERO_CLANK_AWAY) == 0 ? "hydro" : NULL;
        return "swim";
    }

    /* Grinding has its own buttons. */
    if (grinding(state)) {
        return "grind";
    }

    /* A hero with no health is dying. */
    if (GREF(int32_t, HERO_HEALTH) <= 0) {
        return "default"; /* dying: no strafe or throw, so a toggle lets go */
    }

    const int body = GREF(uint8_t, HERO_BODY);

    /* Qwark in the Vid-comics has his own buttons; Circle fires once he has a gun with ammo. */
    if (body == BODY_QWARK || level >= FIRST_VIDCOMIC) {
        const int armed = GREF(int32_t, HERO_QWARK_GUN) != 0 && GREF(int32_t, HERO_QWARK_AMMO) > 0;

        *hint = armed ? "blaster" : NULL;
        return "vidcomic";
    }

    /* Each body has its own buttons. */
    switch (body) {
        case BODY_RATCHET:
            return foot_context(GREF(uint8_t, CAMERA_SETTING));
        case BODY_CLANK:
            return "clank";
        case BODY_GIANT_CLANK:
            return "giant_clank";
        case BODY_DISGUISE:
            return "disguise";
        default:
            return "default";
    }
}

/* Returns the overlay asked for (4's argument: 6 the free camera, 7 quick select). */
static int overlay_asked(void) {
    return GREF(int32_t, OPENRAC_LDATA(1, (gaddr)OVERLAYS) + OVERLAY_ASKED);
}

/* Returns the pause menu's page (1 the main page, 2 the map). */
static int pause_page(void) {
    return GREF(int32_t, OPENRAC_LDATA(1, (gaddr)PAUSE_MENU));
}

/* Sets the context of a multiplayer map and its hint. */
static const char* mp_context(const char** hint) {
    const gaddr player = rac3_mp_touch_player();

    *hint = NULL;

    /* No local player in play: the match's start or end screens. */
    if (player == 0) {
        return "dialog";
    }

    /* The player's pause menu runs over the match. */
    if (GREF(uint8_t, player + PLAYER_PAUSE_ON) != 0) {
        return "menu";
    }

    const gaddr vehicle = GREF(gaddr, player + PLAYER_VEHICLE);

    /* A seat in a vehicle: the driver's or the gunner's; R2 swaps them. */
    if (vehicle != 0) {
        *hint = "seats";
        return vehicle_context(
            GREF(gaddr, vehicle + VEHICLE_MOBY), GREF(gaddr, vehicle + VEHICLE_DRIVER) == player
        );
    }

    /* A player's state is hidden from plain reads in a match; its hit points are the net's. */
    if (rac3_mp_player_dead(player)) {
        return "default";
    }

    const int slot = GREF(int32_t, player + PLAYER_SLOT);

    const int camera = MP_CAMERA_MODES != 0 && slot >= 0 && slot < MP_SLOTS
                           ? GREF(uint8_t, MP_CAMERA_MODES + (gaddr)slot)
                           : 1; /* the port's new profiles are in lock-strafe (mp_fixes.c) */

    return foot_context(camera);
}

int rac3_touch(const char** context, const char* hints[OPENRAC_TOUCH_HINTS_MAX]) {
    const int level = openrac_game_loaded_overlay();
    const char* hint = NULL;
    uint32_t mode = 0;

    /* A multiplayer map follows its local player. */
    if (level >= FIRST_MP_MAP) {
        *context = mp_context(&hint);
        hints[0] = hint;
        return hint != NULL ? 1 : 0;
    }

    /* Outside a story level, or with no mode to read, the pad shows the menus. */
    if (level <= 0 || level >= STORY_LEVELS || !rac3_level_mode(&mode)) {
        *context = "front_end";
        return 0;
    }

    /* The level's mode word picks the context; any mode not listed is a movie or a scene. */
    switch (mode) {
        case 0:  /* play */
        case 14: /* play, as main_loop's gameplay_update */
            *context = play_context(level, &hint);
            break;
        case 3: /* the pause menu */
            *context = pause_page() == PAUSE_MAP ? "map" : "menu";
            break;
        case 4: /* the overlays */

            /* Quick select keeps play's context; the free camera and a dialog have their own. */
            if (overlay_asked() == OVERLAY_QUICK) {
                *context = play_context(level, &hint);
            } else {
                *context = overlay_asked() == OVERLAY_LOOK ? "look_around" : "dialog";
            }

            break;
        case 5: /* a vendor */
            *context = "vendor";
            break;
        case 7: /* a moby's own screen: the Hacker's puzzle (class 0x1AE0) */
            *context = "hacker";
            break;
        case 6:  /* the ship's planet list */
        case 8:  /* a weapon's upgrade */
        case 18: /* the save screens */
            *context = "dialog";
            break;
        default:
            *context = "cutscene";
            break;
    }

    hints[0] = hint;

    return hint != NULL ? 1 : 0;
}
