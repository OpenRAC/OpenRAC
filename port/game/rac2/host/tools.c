/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Going Commando's developer tools (docs/port/DEBUGGING.md, Going anywhere): a level started from
 * the command line and from the developer menu, what the hero holds, his health and his place, and
 * what the crash report, the trace and the state dump say of the game. The level is started the way
 * the game leaves one: RequestLevelExit (0x00288CB0) with the level, which its loop acts on at the
 * end of the tick, from the title as from another level (main, 0x00131D98, runs each program's loop
 * in turn and installs what the transition, 0x002EC408, loaded). A new game's save (NewGameInit,
 * 0x00298E08) goes first when the title is what is left, as the menu's New Game does. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hero_attachments.h"
#include "openrac/game_host.h"
#include "openrac/hero_mobys.h"
#include "openrac/host_env.h"
#include "rac2.h"

/* RequestLevelExit: the game leaves for `level` at the end of the tick, faded when `fade`. */
void func_00288CB0(int level, int fade);
/* NewGameInit: writes a new game's save, as the menu's New Game does. */
void func_00298E08(void);
/* The on-screen pad's context (touch.c). */
int rac2_touch(const char** context, const char* hints[OPENRAC_TOUCH_HINTS_MAX]);

/* The levels, by the game's own numbers (games/rac2/decomp/docs/build/levels.md): 21 and 27 to 29
 * have no program on the disc. */
#define LEVELS RAC2_LEVELS
const char* const rac2_level_names[RAC2_LEVELS] = {
    "Aranos (tutorial)",
    "Oozla",
    "Maktar Nebula",
    "Endako",
    "Barlow",
    "Feltzin System",
    "Notak",
    "Siberius",
    "Tabora",
    "Dobbo",
    "Hrugis Cloud",
    "Joba",
    "Todano",
    "Boldan",
    "Aranos Prison",
    "Gorn",
    "Snivelak",
    "Smolg",
    "Damosel",
    "Grelbin",
    "Yeedil",
    NULL,
    "Dobbo Orbit",
    "Damosel Orbit",
    "Ship Shack",
    "Wupash Nebula",
    "Jamming Array",
    NULL,
    NULL,
    NULL,
    "Insomniac Museum",
};

/* The item numbers: the owned table's bytes, up to the next table. */
#define ITEMS 56
/* The quick select ring's slots, and the size of an item's record in the weapon table (assumed). */
#define RING_SLOTS 8
#define ITEM_SIZE 0xE0u
/* The game states this file reads from g_nGameState (assumed). */
#define STATE_PLAY 0
#define STATE_SCENE 2
#define STATE_LOADING 6
#define STATE_CREDITS 9

/* An item's record, of the loaded program. */
#define ITEM(id)                                                                                   \
    (OPENRAC_DATA(RAC2_g_weaponTable)                                                              \
     + ITEM_SIZE * GREF(uint8_t, RAC2_g_itemEquippedSlot + (unsigned)(id)))
#define ITEM_WEAPON(r) GREF(int32_t, (r) + 0x00u) /* set for a weapon, whatever else it is */
#define ITEM_STAGE(r) GREF(uint8_t, (r) + 0x04u)
#define ITEM_NAME(r) GREF(uint16_t, (r) + 0x08u) /* text ID, zero for unused entries */
#define ITEM_KIND(r) GREF(int32_t, (r) + 0x0Cu) /* 1 to 4 a gadget's or an item's group, -1 none */
#define ITEM_CLASS(r) GREF(uint16_t, (r) + 0x3Cu)      /* 0: nothing the ring could show */
#define ITEM_AMMO_PRICE(r) GREF(uint16_t, (r) + 0x88u) /* 0 for an item with no ammunition */
#define ITEM_AMMO_FULL(r) GREF(uint16_t, (r) + 0x8Eu)  /* the most ammunition it holds */

/* Returns whether a level's program is loaded (not the title's or the boot program alone). */
static int in_level(void) {
    const int level = openrac_game_loaded_overlay();

    return level >= 0 && level < LEVELS;
}

/* Returns the game state, g_nGameState (0 play, 2 a scene, 6 a load, 9 the credits). */
static int game_state(void) {
    return GREF(int32_t, OPENRAC_DATA(RAC2_g_nGameState));
}

/* How a program's load is drawn while game state 6 runs (g_exitSceneMode; func_002E9268 updates
 * it): 0 and 3 a scene, which skips on Start itself, 1 the ship leaving a planet, 2 the flight. */
#define EXIT_SCENE_TAKE_OFF 1
#define EXIT_SCENE_FLIGHT 2

/* Returns how the load running now is drawn (g_exitSceneMode), -1 when no load runs. */
static int exit_scene(void) {
    /* The mode only means something while a load runs. */
    return game_state() == STATE_LOADING ? GREF(int16_t, RAC2_g_exitSceneMode) : -1;
}

/* The level a start is taking the game to, or -1. New Game's own path writes the destination too,
 * so one write does not last: the boot program's word is held at the level, tick by tick, until
 * the level's program is in (probes through the interpreter reached levels 1 to 20 and 22 to 26
 * this way; 30 did not run its own code). A level's copy of the word is elsewhere, so this holds
 * in the boot program only; from inside a level RequestLevelExit's argument does it. */
static int held_level = -1;

/* --level N with OPENRAC_DIRECT, the developer menu, and the play calls (play.c). */
void rac2_start_level(int level, int new_game) {
    /* A number with no program on the disc starts nothing. */
    if (level < 0 || level >= LEVELS || rac2_level_names[level] == NULL) {
        return;
    }

    /* The museum is asked for by its archive's number. */
    if (level == 30) {
        level =
            21; /* The museum: 30 is its archive's number, 21 the game's and its disc table's. */
    }

    /* From the title the destination is held each tick until the level's program is in. */
    if (!in_level()) {
        /* A start from the title makes a new game's save first, as New Game does. */
        if (new_game) {
            func_00298E08();
        }

        held_level = level;
        GREF(int32_t, RAC2_g_nLevelExitDestination) = level;
    }

    GREF(int32_t, RAC2_g_playerProgress) = level;
    func_00288CB0(level, 0);
}

/* Writes the held level into the boot program's destination again, until the level is in. */
static void hold_destination(void) {
    /* No start is in progress. */
    if (held_level < 0) {
        return;
    }

    /* The level's program is in, so the hold is over. */
    if (in_level()) {
        held_level = -1;
        return;
    }

    GREF(int32_t, RAC2_g_nLevelExitDestination) = held_level;
}

/* Straight into the level once the front end's state loop runs (func_0026EDE8): before it, the
 * splash screens wait for a press and its set-up clears what a start wrote. g_frameCounter counts
 * the loop's ticks and is 0 until then. */
#define LOOP_TICKS 30

/* Starts the command line's level once, when the front end's loop has run long enough. */
static void direct_start(void) {
    static int done;

    /* The start is tried once per run. */
    if (done) {
        return;
    }

    /* No level asked for, or no direct start asked for: nothing to do, ever. */
    if (openrac_game_start_level < 0
        || (!openrac_game_direct_start && openrac_env_string("OPENRAC_DIRECT") == NULL)) {
        done = 1;
        return;
    }

    /* Too early: the splash screens' set-up would clear the start. */
    if (GREF(int32_t, RAC2_g_frameCounter) < LOOP_TICKS) {
        return;
    }

    done = 1;
    rac2_start_level(openrac_game_start_level, 1);
}

void rac2_options_frame(void);
int rac2_planets_take(void);
/* Keeps a Start press during the flight going: ends each lap early until the approach is done. */
static void flight_skip(void);

/* Writes the game state into `mode` while a level is loaded. 0 outside a level. */
static int game_mode(uint32_t* mode);

#if defined(RAC2_PRIMARY)
/*
 * OPENRAC_MAP_WATCH=1, a catcher for a damaged map run list. A save packs the level map
 * (map_fill_buffer, func_00297670) with func_00283EF0, which walks the run list at the map state's
 * +0x14 (g_map_overlay_state, D_001C4FA0, the level's copy) in byte pairs until the run total is
 * exactly 0x40000; a damaged list walks it off the end of memory. Players hit that after long
 * sessions, never in short ones. The list is walked each frame; a frame it no longer comes to
 * 0x40000 is logged with the bytes that changed since it last did. It only reads, so the game runs
 * as it would without it.
 */
/* v1.01's address, as this block is built for v1.01 alone (RAC2_PRIMARY). */
#define MAP_STATE 0x001C4FA0u
/* The word holding the map's level, the total a whole run list comes to, and the most bytes
 * walked (assumed). */
#define MAP_INDEX RAC2_ADDR(0x001A79F0u)
#define MAP_RUNS 0x40000u
#define MAP_LIST_MAX 0x4000u

/* The list's length in bytes when its runs come to MAP_RUNS, else 0. */
static uint32_t map_list_length(gaddr list) {
    uint32_t total = 0;

    /* Walks the byte pairs, never past the cap or the end of the 32 MB of guest RAM. */
    for (uint32_t at = 0; at + 2 <= MAP_LIST_MAX && list + at + 2 <= 0x02000000u; at += 2) {
        const uint8_t* pair = G(list + at);

        total += pair[0];

        /* The list ends where the total reaches the map's size, as the game's walk ends. */
        if (total == MAP_RUNS) {
            return at + 2;
        }

        total += pair[1];
    }

    return 0;
}

/* Checks the map's run list for frame `frame` and logs when it stops adding up. */
static void map_watch(unsigned frame) {
    static int mode = -1;
    static gaddr list;
    static int list_level = -1;
    static uint32_t length;
    static uint8_t copy[MAP_LIST_MAX];

    /* The variable is read on the first call only. */
    if (mode < 0) {
        const char* value = openrac_env_string("OPENRAC_MAP_WATCH");

        mode = value != NULL && *value != '\0';
    }

    /* The watch is off. */
    if (mode == 0) {
        return;
    }

    const int level = GREF(int32_t, MAP_INDEX);
    const gaddr state = openrac_relocate_data(MAP_STATE);

    /* A zero word at +0x10 means no map is set up (assumed). */
    if (GREF(int32_t, state + 0x10) == 0) {
        return;
    }

    const gaddr now = GREF(uint32_t, state + 0x14);

    /* A list pointer outside the game's part of guest RAM is not a list yet. */
    if (now < 0x00100000u || now >= 0x02000000u) {
        return;
    }

    const uint32_t now_length = map_list_length(now);

    /* A good list: kept as the copy to compare with, logged when it changed. */
    if (now_length != 0) {
        /* A new place, length, level or content is a new good list. */
        if (now != list || now_length != length || level != list_level
            || memcmp(copy, G(now), now_length) != 0) {
            list = now;
            length = now_length;
            list_level = level;
            memcpy(copy, G(now), now_length);
            fprintf(
                stderr,
                "[map watch] frame %u: level %d's map list at %08x, %u bytes\n",
                frame,
                level,
                list,
                length
            );
        }

        return;
    }

    /* A damaged list with no good one before it has nothing to compare with. */
    if (list == 0) {
        return;
    }
    /* Damaged: what changed in the copy the last good frame had. */
    uint32_t first = length, changed = 0;

    /* Only a list at the same place can be compared byte for byte. */
    if (now == list) {
        /* Counts the bytes that differ and finds the first. */
        for (uint32_t i = 0; i < length; ++i) {
            /* This byte changed since the last good frame. */
            if (((const uint8_t*)G(now))[i] != copy[i]) {
                first = i < first ? i : first;
                ++changed;
            }
        }
    }

    uint32_t mode_now = 0;
    const int known = game_mode(&mode_now);

    fprintf(
        stderr,
        "[map watch] frame %u: level %d's map list at %08x no longer comes to %x (list was "
        "%08x, level %d, %u bytes); %u bytes changed from +%x; game mode %d\n",
        frame,
        level,
        now,
        MAP_RUNS,
        list,
        list_level,
        length,
        changed,
        first,
        known ? (int)mode_now : -1
    );

    /* Two rows of 16 bytes from the first change, before and after. */
    if (changed != 0) {
        const uint32_t from = first & ~0xFu;
        const uint32_t to = from + 32u < length ? from + 32u : length;

        fprintf(stderr, "[map watch] +%x was:", from);

        /* The bytes as the last good frame had them. */
        for (uint32_t i = from; i < to; ++i) {
            fprintf(stderr, " %02x", copy[i]);
        }

        fprintf(stderr, "\n[map watch] +%x now:", from);

        /* The bytes as they are now. */
        for (uint32_t i = from; i < to; ++i) {
            fprintf(stderr, " %02x", ((const uint8_t*)G(now))[i]);
        }

        fprintf(stderr, "\n");
    }
    /* Once: the next good list is watched again. */
    list = 0;
}
#endif

/* Runs the port's per-frame game work: watches, options, starts, the held level and skips. */
static void on_frame(unsigned frame) {
    (void)frame;
#if defined(RAC2_PRIMARY)
    map_watch(frame);
#endif
    rac2_options_frame();
    rac2_cutscene_widescreen_frame();
    direct_start();
    /* The developer mode's Planets page (options.c): the level chosen there. */
    const int planet = rac2_planets_take();

    /* A level was chosen there this frame. */
    if (planet >= 0) {
        rac2_start_level(planet, 1);
    }

    hold_destination();
    flight_skip();
    rac2_play_frame();
}

/* Returns the hero's bolts. */
static int bolts(void) {
    return GREF(int32_t, RAC2_g_boltCount);
}

static int game_mode(uint32_t* mode) {
    /* The title and the boot program have no game state of a level. */
    if (!in_level()) {
        return 0;
    }

    *mode = (uint32_t)game_state();

    return 1;
}

/* The flight's lump is the world the game draws while the sky bound is the lump's: func_002EAB18
 * decompresses it at the arena's header place (+0x18) and binds the sky at the lump's data (header
 * +4) plus its +0x48 word. A level's load binds its own sky, elsewhere. */
#define ARENA_HEADER 0x18u
#define LUMP_DATA 0x04u
#define LUMP_SKY 0x48u

/* Returns whether the sky bound now is the flight lump's, so the flight's world is drawn. */
static int flight_bound(void) {
    const uint32_t lump = GREF(uint32_t, OPENRAC_DATA(RAC2_g_memoryArenaTable) + ARENA_HEADER);

    /* No lump is loaded, so no flight world is bound. */
    if (lump == 0) {
        return 0;
    }

    const uint32_t sky = GREF(uint32_t, OPENRAC_DATA(RAC2_g_pSkyData));

    return sky == lump + GREF(uint32_t, lump + LUMP_DATA) + GREF(uint32_t, lump + LUMP_SKY);
}

/* While a program loads, func_002EA8E8 draws by g_exitSceneMode: 2 is the flight (func_002E8BA8),
 * whose sky and mobys are the lump func_002EAB18 loaded, not the level's. A level's exit can play a
 * scene in that world before the next program loads (level 0's ends so: game state 2, then 1, then
 * 6 again), and the scene's draw (func_0027C480's copy) draws the world bound, the lump's.
 * g_exitSceneMode stays 2 into the next level, whose opening scene is its own world: the bound sky
 * tells them apart. */
int rac2_flight(void) {
    /* Not the flight, or a scene after it that draws the next level's own world. */
    if (GREF(int16_t, RAC2_g_exitSceneMode) != EXIT_SCENE_FLIGHT
        || (game_state() != STATE_LOADING && !flight_bound())) {
        return -1;
    }

    return GREF(int16_t, RAC2_g_loadingSceneVariant);
}

/* Copies the hero's position into `xyz`. 0 outside a level. */
static int hero_position(float xyz[3]) {
    /* Outside a level there is no hero. */
    if (!in_level()) {
        return 0;
    }

    memcpy(xyz, G(RAC2_g_heroPos), 12);

    return 1;
}

/* Copies the hero's position, facing and state. 0 outside a level. */
static int hero(float position[3], float rotation[3], int32_t* state) {
    /* Outside a level there is no hero. */
    if (!in_level()) {
        return 0;
    }

    memcpy(position, G(RAC2_g_heroPos), 12);
    memcpy(rotation, G(RAC2_g_heroOrientVec), 12);
    *state = GREF(int32_t, RAC2_g_heroState);

    return 1;
}

/* What the game's own skip of the scene playing now takes, for Start to press too (the window's
 * pad bits) while skip_cutscenes is on. A level's scene ends on Start with the four shoulders, as in
 * Ratchet & Clank. The ship leaving a planet (func_002E9268's mode 1) fades out and ends on
 * Triangle or Cross pressed once its first 120 ticks have played; Start alone does nothing there,
 * so Start presses Cross, as rac1's take-off does. The flight itself has no skip on the console:
 * skip() below.
 *
 * The end credits are game state 9 (entered by func_00278EB0, updated by func_00278FC0, drawn by
 * func_L00_002E2958's copies, left by func_00278F80). The update ends them on R2 pressed (the pad
 * block's +0x1A4 & 2) the way they end on their own: the credits word (0x1B1580) at 1 if it was 0,
 * as the last page leaves it after the ending, then PopGameState (func_002B4B70) back to the state
 * they were asked from. Start presses R2 there, so the game itself takes them down. */
static int skip_buttons(void) {
    /* A level's scene: the four shoulder buttons. */
    if (in_level() && game_state() == STATE_SCENE) {
        return 0x0F00;
    }

    /* The end credits: R2. */
    if (in_level() && game_state() == STATE_CREDITS) {
        return 0x0200;
    }

    /* The ship leaving a planet: Cross. */
    if (exit_scene() == EXIT_SCENE_TAKE_OFF) {
        return 0x4000;
    }

    return 0;
}

/*
 * Start during the flight between planets, a port feature (skip_cutscenes, differences.json): the
 * flight ends and the next planet's own arrival plays. The flight (func_002E8368, game state 6,
 * g_exitSceneMode 2) plays laps of a scene at 0x1B8840 (+0x34 its tick, +0x40 its last): its first
 * lap, a random one of four after it while the next level's archives load, a last random one, then
 * the approach to the planet (lap 4). A lap ends when its tick reaches the last. The phase word
 * (0x152C68) counts the laps since the archives were read (g_levelStagingState's stage 2; before,
 * every lap's end starts another): at 0 a lap's end starts the last random lap, at 1 the approach,
 * at 2 the flight is over.
 *
 * One press is kept until the flight is over (flight_skip): from the press on, once the archives
 * are read, the phase is put at 1, so the lap playing is the last before the approach, and each lap
 * is ended as soon as it may be, after its first two ticks, where it starts its sound. The approach
 * waits for the level's banks (stage 5, which it reaches by its third tick) and is then moved to
 * its second last tick: its last tick before the end runs as it would have, which is the one that
 * asks for the landing (the mode block's +0x2C) and leaves the ship's fade at 0, as an approach
 * played through leaves them. The level then comes in as it would have, with its landing (a scene
 * of game state 6, g_exitSceneMode 0 or 3), which plays: the press is not carried into it, and
 * Start skips it as on the console (func_002E9268 reads the press there).
 */
/* The boot program's scene; a level's copy of it through OPENRAC_DATA, as the fade's. */
#define FLIGHT_SCENE OPENRAC_DATA(RAC2_ADDR(0x001B8840u))
#define FLIGHT_TICK (FLIGHT_SCENE + 0x34u)
#define FLIGHT_LAST (FLIGHT_SCENE + 0x40u)
/* The ticks a lap plays before it may end, where it starts its sound. */
#define FLIGHT_FIRST_TICKS 2
#define FLIGHT_LAP                                                                                 \
    RAC2_ADDR(0x00152C64u) /* the lap playing: 0 to 3 the laps through space, 4 the approach */
#define FLIGHT_PHASE RAC2_ADDR(0x00152C68u) /* laps begun since the archives were read */
/* The approach's lap, the phase of the last lap, and the staging stages of the archives read and
 * the banks loading (assumed). */
#define FLIGHT_APPROACH 4
#define PHASE_LAST_LAP 1
#define ARCHIVES_READ 2
#define BANKS_LOADING 5

/* Set by a Start press during the flight, cleared when the flight is over. */
static int flight_skipping;

static void flight_skip(void) {
    /* Outside the flight a press is not kept. */
    if (exit_scene() != EXIT_SCENE_FLIGHT) {
        flight_skipping = 0;
        return;
    }

    const int32_t stage = GREF(int32_t, RAC2_g_levelStagingState);

    /* No press yet, or the archives are not read, so the laps must play on. */
    if (!flight_skipping || stage < ARCHIVES_READ) {
        return;
    }

    const int approach = GREF(int32_t, FLIGHT_LAP) == FLIGHT_APPROACH;

    /* The lap playing becomes the last before the approach. */
    if (!approach && GREF(int32_t, FLIGHT_PHASE) < PHASE_LAST_LAP) {
        GREF(int32_t, FLIGHT_PHASE) = PHASE_LAST_LAP;
    }

    /* The approach waits for the level's banks. */
    if (approach && stage < BANKS_LOADING) {
        return;
    }

    /* The approach stops at its second last tick so its last tick runs; a lap at its last. */
    const int32_t last = GREF(int16_t, FLIGHT_LAST) - (approach ? 2 : 0);
    const int32_t tick = GREF(int32_t, FLIGHT_TICK);

    /* Past the first ticks, and not yet at the end, the lap is moved to its end. */
    if (tick >= FLIGHT_FIRST_TICKS && tick < last) {
        GREF(int32_t, FLIGHT_TICK) = last;
    }
}

/* Called while Start is held with skip_cutscenes on. */
static void skip(void) {
    /* Only the flight keeps the press; other scenes skip by their buttons. */
    if (exit_scene() == EXIT_SCENE_FLIGHT) {
        flight_skipping = 1;
    }
}

/* Clank on the hero's back. The hero's set-up (func_L00_002A4928) sets this short when the
 * Heli-Pack is not owned, and while it is set the hero's items update (func_L00_002D3068) hides the
 * pack slot's mobys: Clank is away until Endako. Endako's rescue (func_L03_003D20F8) clears it, and
 * so does the hero's next set-up, after a death. The hero block starts 0x80 before his position. */
#define ITEM_HELI_PACK 2 /* the Heli-Pack's item number */
#define HERO_WITHOUT_CLANK (RAC2_g_heroPos - 0x80u + 0x24FCu)

/* An item into the hero's hands as GiveInventoryItem (0x00288308) leaves it: owned, shown as new,
 * full of ammunition, in the weapon lists when it is a weapon, and on the quick select ring's first
 * free slot when it is one the ring takes (0x00288208: kind 0, and a class to show). The game's own
 * routine is in each level at an address of its own; what it writes is here. */
static int give_item(int id) {
    const gaddr record = ITEM(id);
    int changed = 0;

    /* A new item is owned and marked new; one owned already only gets its ammunition. */
    if (GREF(uint8_t, RAC2_g_inventoryOwned + (unsigned)id) == 0) {
        GREF(uint8_t, RAC2_g_inventoryOwned + (unsigned)id) = 1;
        GREF(uint8_t, RAC2_g_inventoryNewFlag + (unsigned)id) = 1;
        changed = 1;

        /* Clank comes back to the hero's back with the Heli-Pack. */
        if (id == ITEM_HELI_PACK) {
            GREF(int16_t, HERO_WITHOUT_CLANK) = 0;
        }
    }

    /* An item that has ammunition is filled up. */
    if (ITEM_AMMO_PRICE(record) != 0) {
        GREF(int32_t, RAC2_g_weaponAmmo + 4u * (unsigned)id) = ITEM_AMMO_FULL(record);
    }

    /* Weapons go into the weapon list and, when the ring takes them, onto the ring. */
    if (ITEM_WEAPON(record) != 0) {
        /* The list's 32 slots (assumed), searched for the item or the first free one. */
        for (unsigned i = 0; i < 32; ++i) {
            const uint8_t slot = GREF(uint8_t, RAC2_g_inventoryOrder + i);

            /* The low 6 bits are the item number: it is listed already. */
            if ((slot & 0x3F) == id) {
                break;
            }

            /* 0xFF is a free slot; the item goes there with the new mark 0x40 (assumed). */
            if (slot == 0xFF) {
                GREF(uint8_t, RAC2_g_inventoryOrder + i) = (uint8_t)(id | 0x40);
                break;
            }
        }

        /* The ring's first free slot, or its own, takes it when the ring can show it. */
        for (unsigned i = 0; ITEM_KIND(record) == 0 && ITEM_CLASS(record) != 0 && i < RING_SLOTS;
             ++i) {
            const gaddr slot = RAC2_g_equippedItemSlots + 4u * i;

            /* An empty slot or the item's own slot ends the search. */
            if (GREF(int32_t, slot) == 0 || GREF(int32_t, slot) == id) {
                GREF(int32_t, slot) = id;
                break;
            }
        }
    }

    return changed;
}

/* Gives every weapon when `weapons` and every gadget when `gadgets`. Returns how many were new. */
static int give_kind(int weapons, int gadgets) {
    int changed = 0;

    /* Item 0 is no item, so the walk starts at 1. */
    for (int id = 1; id < ITEMS; ++id) {
        const gaddr record = ITEM(id);
        const int weapon = ITEM_WEAPON(record) != 0;
        const int gadget = !weapon && (ITEM_NAME(record) != 0 || ITEM_KIND(record) > 0);

        /* Only the kinds asked for are given. */
        if ((weapon && weapons) || (gadget && gadgets)) {
            changed += give_item(id);
        }
    }

    return changed;
}

/* The game's texture routines in each release. The wrench packet routine is from level 0
 * and has a copy in each playable level. */
typedef struct {
    const char* release;
    gaddr armor_pack;
    gaddr wrench_texture;
    gaddr wrench_packet;
    gaddr relocate_pack;
    gaddr class_banks;
} GearTextures;

static const GearTextures gear_textures[] = {
    {"rac2-ntsc", 0x002923C0u, 0x00292408u, 0x002FE268u, 0x002934B8u, 0x001D9F00u},
    {"rac2-ntsc2", 0x00292C70u, 0x00292CB8u, 0x002FEEF0u, 0x00293D68u, 0x001D9E80u},
    {"rac2-pal", 0x00292CD0u, 0x00292D18u, 0x002FFE00u, 0x00293DC8u, 0x001D9F40u},
};

/* These fields of the save block have the same offsets from XP on all three releases. */
#define CHALLENGE_MODE (RAC2_g_nanotech - 2u)
#define OWNED_ARMOR (RAC2_g_nanotech + 0x0Cu)
#define NANOTECH_BOOSTS (RAC2_g_nanotech + 0x1Cu)
#define ITEM_WRENCH 10
#define ARMOR_ELECTROSTEEL 3
#define BOOST_COUNT 10
/* The 66 XP upgrades require 80555 XP. The game stores XP multiplied by 32. */
#define MAX_NANOTECH_XP (80555 * 32)
#define MAX_NANOTECH (4 + 66 + BOOST_COUNT)

/* Reload the wrench's texture and mesh in the order the retail wrench pickup uses. */
static void reload_wrench(const GearTextures* textures) {
    const uint8_t pack = ITEM_STAGE(ITEM(ITEM_WRENCH));
    const gaddr banks = OPENRAC_LDATA(0, textures->class_banks);
    const uint8_t wrench_bank = GREF(uint8_t, RAC2_g_levelStagingState + 0x44u);
    const gaddr context = OPENRAC_LDATA(0, RAC2_LADDR(00, 0x001BF140u));
    const uint64_t args[8] = {
        GREF(gaddr, banks + 4u * wrench_bank),
        GREF(gaddr, context + 0x74u),
    };
    const float floats[8] = {0};
    float result;

    openrac_guest_call_a0(OPENRAC_CODE(textures->wrench_texture), pack);
    openrac_guest_call_a0(OPENRAC_LCODE(0, textures->wrench_packet), pack);
    (void)openrac_guest_call_regs(OPENRAC_CODE(textures->relocate_pack), args, floats, &result, 0);
}

static int give_everything(void) {
    if (!in_level() || game_state() != STATE_PLAY || GREF(int32_t, RAC2_g_health) <= 0) {
        return 0;
    }

    int changed = give_kind(1, 1);
    const int armor_upgrade = GREF(int16_t, OWNED_ARMOR) < ARMOR_ELECTROSTEEL;
    const int wrench_stage = GREF(uint8_t, CHALLENGE_MODE) ? 5 : 2;
    const gaddr wrench_slot = RAC2_g_itemEquippedSlot + ITEM_WRENCH;
    const gaddr table = OPENRAC_DATA(RAC2_g_weaponTable);
    /* Follow the game's upgrade links from the current wrench to the final form. */
    const int old_wrench = GREF(uint8_t, wrench_slot);
    int wrench = old_wrench;
    for (int step = 0; step < 5 && ITEM_STAGE(table + ITEM_SIZE * (unsigned)wrench) < wrench_stage;
         ++step) {
        const int next = GREF(int16_t, table + ITEM_SIZE * (unsigned)wrench + 0x4Au);
        if (next <= 0 || next > UINT8_MAX) {
            break;
        }
        wrench = next;
    }

    if (armor_upgrade) {
        GREF(int16_t, OWNED_ARMOR) = ARMOR_ELECTROSTEEL;
        ++changed;
    }
    const int wrench_upgrade = wrench != old_wrench;
    if (wrench_upgrade) {
        GREF(uint8_t, wrench_slot) = (uint8_t)wrench;
        ++changed;
    }
    for (size_t i = 0; i < sizeof(gear_textures) / sizeof(*gear_textures); ++i) {
        const GearTextures* textures = &gear_textures[i];
        if (strcmp(openrac_game.id, textures->release) != 0) {
            continue;
        }
        if (armor_upgrade) {
            openrac_guest_call_a0(OPENRAC_CODE(textures->armor_pack), ARMOR_ELECTROSTEEL);
        }
        if (wrench_upgrade) {
            reload_wrench(textures);
        }
        break;
    }

    if (GREF(int32_t, RAC2_g_nanotech) < MAX_NANOTECH_XP) {
        GREF(int32_t, RAC2_g_nanotech) = MAX_NANOTECH_XP;
        ++changed;
    }
    for (unsigned i = 0; i < BOOST_COUNT; ++i) {
        GREF(uint8_t, NANOTECH_BOOSTS + i) = 1;
    }
    GREF(int32_t, RAC2_g_health) = MAX_NANOTECH;
    return changed;
}

/* Gives the requested items or debug loadout. Returns how many grants were new (1 for bolts),
 * or -1 for a name it does not know. */
static int give(const char* what) {
    if (strcmp(what, "everything") == 0) {
        return give_everything();
    }

    /* Every weapon and gadget. */
    if (strcmp(what, "all") == 0) {
        return give_kind(1, 1);
    }

    /* The weapons only. */
    if (strcmp(what, "weapons") == 0) {
        return give_kind(1, 0);
    }

    /* The gadgets only. */
    if (strcmp(what, "gadgets") == 0) {
        return give_kind(0, 1);
    }

    /* "bolts:N" sets the bolt count to N. */
    if (strncmp(what, "bolts:", 6) == 0) {
        GREF(int32_t, RAC2_g_boltCount) = atoi(what + 6);
        return 1;
    }

    char* end = NULL;
    const long id = strtol(what, &end, 0);

    /* Anything else must be a whole item number in range. */
    if (end == what || *end != '\0' || id <= 0 || id >= ITEMS) {
        return -1;
    }

    return give_item((int)id);
}

/* g_health counts down from what the level's start gave him: the most it has been is full. */
static void heal(void) {
    static int32_t full;
    const int32_t health = GREF(int32_t, RAC2_g_health);

    /* A new level sets its own full health, so the most seen starts again. */
    if (!in_level()) {
        full = 0;
        return;
    }

    /* More health than seen before is the new full. */
    if (health > full) {
        full = health;
    }

    /* A dead hero is left dead, so the game's death runs. */
    if (health > 0 && health < full) {
        GREF(int32_t, RAC2_g_health) = full;
    }
}

#if defined(RAC2_PRIMARY)
/* The game's loader swaps terrain, collision, sound and object visibility together.
 * Check the three disc ranges in the level header before calling load_scene_chunk. */
static int load_review_scene_chunk(int chunk) {
    if (!in_level() || game_state() != STATE_PLAY || chunk < 0 || chunk >= 3) {
        return 0;
    }

    const gaddr range = 0x0014B540u + 0x52C8u + 8u * (unsigned)chunk;

    if (GREF(int32_t, range) <= 0 || GREF(int32_t, range + 4u) <= 0) {
        return 0;
    }

    const uint64_t ints[8] = {(unsigned)chunk};
    const float floats[8] = {0};
    float result;

    (void)openrac_guest_call_regs(OPENRAC_LCODE(0, 0x00303530u), ints, floats, &result, 0);

    return GREF(int32_t, OPENRAC_LDATA(0, 0x001C9340u)) == chunk;
}
#endif

/* Puts the hero at `xyz`. 0 outside a level. */
static int teleport(const float xyz[3]) {
    /* Outside a level there is no hero to move. */
    if (!in_level()) {
        return 0;
    }

    memcpy(G(RAC2_g_heroPos), xyz, 12);

    return 1;
}

/*
 * OPENRAC_SKIP_SCENES, the test variable (a player's Start leaves the arrival to play): the scene
 * ends as soon as it can. A level's own scene is ended by the pad (skip_buttons); the arrival after
 * a flight (g_exitSceneMode 0 or 3) by its skip word, the mode block's +0x26 that func_002E9268
 * reads with the press, once the scene takes a press: from its 13th tick, faded in (D_001B15A0 0),
 * and before its last 30.
 */
#define SCENE_SKIP RAC2_ADDR(0x00152C26u) /* a short: the scene ends at the next tick */
#define SCENE_FADE                                                                                 \
    OPENRAC_DATA(RAC2_ADDR(0x001B15A0u)) /* a float: the fade, 0 when the picture is in */
/* The scene takes a press from its 13th tick and before its last 30 (seen in game code:
 * func_002E9268). */
#define SCENE_FIRST_TICKS 13
#define SCENE_LAST_TICKS 30

/* Ends the arrival scene when it can take a skip. Returns whether a level's own scene plays, which
 * the pad ends. */
static int end_scene(void) {
    const int mode = exit_scene();

    /* The arrival after a flight is a scene of modes 0 and 3. */
    if (mode == 0 || mode == 3) {
        const int32_t tick = GREF(int32_t, FLIGHT_TICK);

        /* The skip word is only read inside the window the game takes a press in. */
        if (tick >= SCENE_FIRST_TICKS && GREF(float, SCENE_FADE) == 0.0f
            && tick < GREF(int16_t, FLIGHT_LAST) - SCENE_LAST_TICKS) {
            GREF(int16_t, SCENE_SKIP) = 1;
        }
    }

    return in_level() && game_state() == STATE_SCENE;
}

/* Writes the game's state as JSON members into `out` (`size` bytes): bolts, health, game state,
 * progress, the items owned and their ammunition. Returns the length written. */
static int state_json(char* out, int size) {
    int at = snprintf(
        out,
        (size_t)size,
        "\"bolts\":%d,\"health\":%d,\"game_state\":%d,\"progress_level\":%d,\"owned\":[",
        (int)GREF(int32_t, RAC2_g_boltCount),
        (int)GREF(int32_t, RAC2_g_health),
        game_state(),
        (int)GREF(int32_t, RAC2_g_playerProgress)
    );
    int first = 1;

    /* The owned items' numbers, while room is left for one more and the close. */
    for (int id = 1; id < ITEMS && at < size - 16; ++id) {
        /* Items not owned are left out. */
        if (GREF(uint8_t, RAC2_g_inventoryOwned + (unsigned)id) != 0) {
            at += snprintf(out + at, (size_t)(size - at), "%s%d", first ? "" : ",", id);
            first = 0;
        }
    }

    at += snprintf(out + at, (size_t)(size - at), "],\"ammo\":{");
    first = 1;

    /* Each item with ammunition, while room is left for one more and the close. */
    for (int id = 1; id < ITEMS && at < size - 24; ++id) {
        const int ammo = GREF(int32_t, RAC2_g_weaponAmmo + 4u * (unsigned)id);

        /* Items with no ammunition are left out. */
        if (ammo != 0) {
            at +=
                snprintf(out + at, (size_t)(size - at), "%s\"%d\":%d", first ? "" : ",", id, ammo);
            first = 0;
        }
    }

    at += snprintf(out + at, (size_t)(size - at), "}");

    return at;
}

/* The developer tools the port calls: give, heal, teleport, end a scene, the state dump. */
static const openrac_game_tools tools = {
    .give = give,
    .heal = heal,
    .teleport = teleport,
    .end_scene = end_scene,
#if defined(RAC2_PRIMARY)
    .load_scene_chunk = load_review_scene_chunk,
#endif
    .state_json = state_json,
};

/* Starts `level` from the developer menu, with a new game's save when from the title. */
static void front_end_start_level(int level) {
    rac2_start_level(level, 1);
}

/* Reads the resident hero state for the shared shadow rig; position is at +0x80 (play.c). */
static unsigned hero_shadow_casters(gaddr* addresses, unsigned capacity) {
    return rac2_hero_attachments(
        openrac_guest_base, openrac_guest_ram_size, RAC2_g_heroPos - 0x80u, addresses, capacity
    );
}

/* Where the hero's record keeps his mobys (rac2_hero_attachments), and the ones made for Clank:
 * his antenna's lamp (attachment code, L00_002AFBC0) and his rotor (L00_002A5368.c). */
static const openrac_hero_layout hero_layout = {
    .body = 0x2290u,
    .slots = 0x1220u,
    .slot_bytes = 0x50u,
    .slot_count = 7,
    .parts = {0, 4, 8},
    .paired_slots = 0x1Au, /* slots 1, 3 and 4: the armour, the pack and the accessories */
    .oclass = 0xAAu,
    .extras = {{0x131Cu, 0x4B4}, {0x1860u, 0x47A}},
};

/* Every moby of the hero, for photo mode's Ratchet: Hidden. */
static unsigned hero_mobys(gaddr* addresses, unsigned capacity) {
    return openrac_hero_mobys(
        openrac_guest_base,
        openrac_guest_ram_size,
        RAC2_g_heroPos - 0x80u,
        &hero_layout,
        addresses,
        capacity
    );
}

/* What the port's front end and renderer need of the game: levels, the pad, addresses it reads. */
static const openrac_front_end front_end = {
    .levels = LEVELS,
    .level_names = rac2_level_names,
    .start_level = front_end_start_level,
    .pad = RAC2_ADDR(0x00138180u),
    /* D_001C2740: the 16 directional light sets MobyProc lights each moby with, filled from the
     * gameplay file and changed at run time (set 13 is the bolts' gold, 1.0 0.8 0.0). */
    .light_bank = RAC2_ADDR(0x001C2740u),
    /* D_001BADC0: the frame's occlusion mask (0x80 bytes). The terrain's, the ties' and MobyProc's
     * culls copy it to the scratchpad and leave out what the camera's cell cannot see: a tfrag
     * whose bit (+0x3A) is clear in byte +0x3B, a tie (+0x10, byte +0x11), a moby (+0x36, +0x37). */
    .occlusion = RAC2_ADDR(0x001BADC0u),
    .start_level_anywhere = 1,
    .hero_shadow_casters = hero_shadow_casters,
    .hero_mobys = hero_mobys,
    /* His ship: the hull (3412), its parts (4305 to 4325) and the two undrawn mobys that fly it
     * and draw its flames (4000, 4031). */
    .ship_classes = {{3412, 3412}, {4305, 4325}, {4000, 4000}, {4031, 4031}},
    /* D_001A7BB4: the language, a byte the menus' action type 9 sets (0 English, 2 French, 3 German,
     * 4 Spanish, 5 Italian: the values of the language list's items), read as a word as the text
     * lookup reads it (func_002D5E98); the port's rows on the Video pages follow it. */
    .language = RAC2_ADDR(0x001A7BB4u),
};

/* From crt0 (entry.c), not a constructor: the game is a static library, and nothing else names this
 * file, so a constructor here is dropped with it at the link. */
void rac2_install_tools(void) {
    openrac_game_on_frame = on_frame;
    openrac_game_bolts = bolts;
    openrac_game_mode = game_mode;
    openrac_game_flight = rac2_flight;
    openrac_game_hero_position = hero_position;
    openrac_game_hero = hero;
    openrac_game_skip_buttons = skip_buttons;
    openrac_game_skip = skip;
    openrac_game_touch = rac2_touch;
    openrac_game_front_end = &front_end;
    openrac_game_tools_host = &tools;
    rac2_install_play();
    rac2_install_mod_pages();
}
