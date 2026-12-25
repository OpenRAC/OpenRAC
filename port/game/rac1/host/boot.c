/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank: around the game's own start-up code (libraries.tsv, port = wrap). */
#include <stdlib.h>
#include <string.h>

#include "../../common/lib/ui_textures.h"
#include "openrac/host_env.h"
#include "rac1.h"

/* The level being played, or -1 (docs/port/RAC1_PAL_SURVEY.md). */
#define CURRENT_LEVEL RAC1_ADDR(0x0015EE84u)
#define LEVELS 19

/* The level whose program is loaded, or OPENRAC_OVERLAY_EXE; the game's thread only. */
static int loaded_level = OPENRAC_OVERLAY_EXE;

/* The programs ParseBin loaded since the start (play.c: a figure lives in one). */
static uint32_t program_loads;
/* Counts each change of the live mobys (a program load, a rebuild), so a moby kept across one is
 * known stale. */
static uint32_t moby_generation;

/* Frames left in which the flight between planets counts as playing: set by its update. */
static int flight_frames;

/* The game mode (D_L00_0015F6A8, level data: relocated from level 0's address to the loaded
 * level's): 2 a cutscene, 6 the ship's landing or take-off (the level's loop then runs
 * SpaceFlightUpdate each tick). */
#define LEVEL_MODE OPENRAC_LDATA(0, RAC1_LADDR(00, 0x0015F6A8u))

/* The ship's sequence playing (D_0013E130's word +0x20, the state SpaceFlightUpdate switches on):
 * EnterShipMode's argument in a level, 0 the take-off and 8 the landing (Ship_BeginMapFlight);
 * the flight between planets has its own states (ShipTravelTo's 3, and those after it). */
#define SHIP_STATE RAC1_ADDR(0x0013E150u)
#define SHIP_TAKE_OFF 0
#define SHIP_FLIGHT 4
#define SHIP_LANDING 8

/* Returns nonzero while a level's program is loaded. */
static int in_level(void) {
    return loaded_level >= 0 && loaded_level < LEVELS;
}

/* The tools' give: hands the hero the weapons, gadgets or both (`what`) he lacks. Returns how
 * many were given, or -1 when it cannot run now. */
static int give_inventory(const char* what) {
    const int weapons = strcmp(what, "weapons") == 0 || strcmp(what, "all") == 0;
    const int gadgets = strcmp(what, "gadgets") == 0 || strcmp(what, "all") == 0;

    /* An unknown group, no level, or a mode other than play gives nothing. */
    if ((!weapons && !gadgets) || !in_level() || GREF(int, LEVEL_MODE) != 0) {
        return -1;
    }

    typedef void (*GiveItem)(int, int);
    const GiveItem give = GFN(GiveItem, OPENRAC_LCODE(0, RAC1_LADDR(00, 0x002618D8u)));

    /* A level with no item giver at that address cannot give. */
    if (give == NULL) {
        return -1;
    }

    // Item IDs are shared by the RAC1 discs. Wrench and Clank are starting equipment.
    static const uint8_t weapon_ids[] =
        {0x09, 0x0a, 0x0b, 0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x17, 0x18, 0x19};
    static const uint8_t gadget_ids[] =
        {0x02,
         0x03,
         0x04,
         0x05,
         0x06,
         0x07,
         0x0c,
         0x16,
         0x1a,
         0x1b,
         0x1c,
         0x1d,
         0x1e,
         0x1f,
         0x20,
         0x21,
         0x22,
         0x23};
    int changed = 0;

    /* Group 0 is the weapons, group 1 the gadgets. */
    for (unsigned group = 0; group < 2; ++group) {
        /* A group the caller did not ask for is skipped. */
        if (!(group == 0 ? weapons : gadgets)) {
            continue;
        }

        const uint8_t* ids = group == 0 ? weapon_ids : gadget_ids;
        const unsigned count = group == 0 ? sizeof(weapon_ids) : sizeof(gadget_ids);

        /* Each item of the group the hero has not got yet. */
        for (unsigned i = 0; i < count; ++i) {
            const unsigned id = ids[i];

            /* The hero's item flags start at 0x0013D5C8, one byte an item id (assumed). */
            if (!GREF(uint8_t, RAC1_ADDR(0x0013D5C8u) + id)) {
                give(id, 0);
                ++changed;
            }
        }
    }

    return changed;
}

/* The developer tools this game answers. */
static const openrac_game_tools rac1_tools = {.give = give_inventory};

/* Whether a level's landing or take-off plays: the level in game mode 6, the ship in one of those
 * two states. */
static int ship_scene(void) {
    const int state = GREF(int, SHIP_STATE);

    return in_level() && GREF(int, LEVEL_MODE) == 6
           && (state == SHIP_TAKE_OFF || state == SHIP_LANDING);
}

int rac1_landing(int level) {
    return level == loaded_level && ship_scene() && GREF(int, SHIP_STATE) == SHIP_LANDING;
}

/* ParseBin: copies the next level's program over the executable's main
 * segment and returns its entry. From then on a code address in that range
 * means the loaded level's function (the overlay the runtime looks in). */
RAC1_TYPE_func_0012DA38_result func_0012DA38(void) {
    static int relocation_set;

    /* Before the first level is copied in: the executable's code as the
     * pattern its level copies are paired against (guest.h, per-level
     * relocation). The executable's code and data are 0x100000-0x240000;
     * what a level's program moves is its data from core.lit on (0x15F000;
     * resident below) and the end-of-program address InitMemSlots plans
     * memory from (0x24272F: the end rounded up, which a level's copy has as
     * its own); $gp is 0x166D00 in every program. The code's bounds are
     * the same in every version. */
    if (!relocation_set) {
        relocation_set = 1;
        openrac_guest_set_relocation(
            RAC1_ADDR(0x0015F000u),
            0x250000u,
            RAC1_ADDR(0x00166D00u),
            (const uint8_t*)G(0x100000u),
            0x100000u,
            0x140000u
        );
    }

    const RAC1_TYPE_func_0012DA38_result entry = func_0012DA38__game();

    loaded_level = GREF(int, CURRENT_LEVEL);
    rac1_foreign_classes_load(openrac_game_loaded_overlay());
    ++program_loads;
    ++moby_generation;

    /* No level: Quit Game, whose level's loader read the boot program back from the disc
     * (func_00204BE8). That copy is another build of the executable's program: the same
     * sections at the same addresses, the data the same but for its code pointers, and code
     * laid out differently (PAL: .text 0x858 bytes shorter, the menus' functions 0x2E8 to 0x858
     * lower). Its menu tables then point into the middle of the executable's functions
     * (0x00208BB8, 0x0021B338 and 0x0021B958 on PAL, and no labels on the main menu). The port
     * runs the executable's C, so the executable's own program goes back in its place, as it
     * was loaded: every pointer of its data at its own functions again. */
    if (openrac_game_loaded_overlay() == OPENRAC_OVERLAY_EXE) {
        openrac_guest_restore_executable(RAC1_ADDR(0x0015F000u), 0x250000u);
    }

    return entry;
}

uint32_t rac1_program_loads(void) {
    return program_loads;
}

uint32_t rac1_moby_generation(void) {
    return moby_generation;
}

void rac1_mobys_rebuilt(void) {
    ++moby_generation;
}

/* hostgen.json: "overlay_hook": true. */
int openrac_game_loaded_overlay(void) {
    return loaded_level >= 0 && loaded_level < LEVELS ? loaded_level : OPENRAC_OVERLAY_EXE;
}

/* A warm save-state restores CURRENT_LEVEL and the runtime's overlay together. */
void openrac_game_restore_overlay(int overlay) {
    loaded_level = overlay >= 0 && overlay < LEVELS ? overlay : OPENRAC_OVERLAY_EXE;
}

/* The list cursor (g_render_packet_cursor), and the game's texture list: its count and entries. */
#define LIST_CURSOR OPENRAC_DATA(RAC1_ADDR(0x00161000u))
#define TEXTURE_COUNT OPENRAC_DATA(RAC1_ADDR(0x0015F558u))
#define TEXTURE_ENTRIES OPENRAC_DATA(RAC1_ADDR(0x0018D140u))

/* SetupGifPaging, every frame before the texture paging: the textures named so far go to the 2D
 * layer (ui_textures.h), and the list starts again. The four words at 0x18A3D0 are flags the
 * draw code tests (shrubs at +0, mobys at +8, the effect-texture uploads at +0xC: without that one
 * the font and the title's logo are never uploaded). Retail has all four set to 1 by its first
 * frame; no code in the game stores them by name, so they are set here, once for each program
 * (the executable, then each level, whose copies are elsewhere: OPENRAC_DATA). */
void func_001F4630(int arg0) {
    static int set_for = -2;

    /* Once for each program loaded, since a level's copies of the flags are its own. */
    if (set_for != loaded_level) {
        set_for = loaded_level;

        /* The four flag words, one for each kind of draw the comment above names. */
        for (unsigned i = 0; i < 4; ++i) {
            GREF(int, OPENRAC_DATA(RAC1_ADDR(0x0018A3D0u) + i * 4)) = 1;
        }
    }

    openrac_ui_textures_record(LIST_CURSOR);
    func_001F4630__game(arg0);
    openrac_ui_textures_start(TEXTURE_COUNT, TEXTURE_ENTRIES);
}

/* The startup loop only displays a notice when this check returns nonzero.
 * Bypass that loop without changing the memory card service used by saves. */
int func_00209BB8(void) {
    /* OPENRAC_DIRECT skips the notice; the check runs as it is otherwise. */
    if (openrac_env_string("OPENRAC_DIRECT") != NULL) {
        return 0;
    }

    return func_00209BB8__game();
}

/* NewGameInit: a new game's state is a fresh save restored from the disc, with the level set to 0
 * (Veldin); the level's files are read right after. With --level N the new game starts in level N
 * instead, the way the behaviour checker reaches a level with its level write. The mods' hook point
 * (rac1.save.new_game) sits under this, as func_00209DC0__hooked. */
void func_00209DC0(void) {
    func_00209DC0__hooked();

    /* A new game (also the one that keeps the progress): the mods' data starts empty (interface
     * 1.16), before the save the game writes right after it into the slot the player chose. */
    /* A host with no mods leaves the hook empty. */
    if (openrac_game_new_game != NULL) {
        openrac_game_new_game();
    }

    /* A start level in range replaces Veldin for the new game. */
    if (openrac_game_start_level >= 0 && openrac_game_start_level < LEVELS) {
        GREF(int, CURRENT_LEVEL) = openrac_game_start_level;
    }
}

/* A new game straight in `level`, from the title: NewGameInit (whose wrapper above puts the level
 * in the level word), the menus closed and the flag that starts the loaded new game set (0x13E15A),
 * as the save page's "continue without saving" starts one. */
void rac1_start_level(int level) {
    const int kept = openrac_game_start_level;

    openrac_game_start_level = level;
    func_00209DC0();
    openrac_game_start_level = kept; /* later new games start where they would have */
    func_0022F4A0(0);
    GREF(short, RAC1_ADDR(0x0013E15Au)) = 1;
}

/*
 * OPENRAC_DIRECT with --level N: straight into the level from the title (rac1_start_level), so a
 * test skips the title's wait and the menus.
 */
static void direct_start(unsigned frame) {
    static int done = 0;
    static unsigned title_from = 0;

    (void)frame;

    /* The start is made once a session. */
    if (done) {
        return;
    }

    /* No level asked for, or no direct start of any kind: nothing to do, ever. */
    if (openrac_game_start_level < 0
        || (openrac_game_map == NULL && !openrac_game_direct_start
            && openrac_env_string("OPENRAC_DIRECT") == NULL)) {
        done = 1;
        return;
    }

    /* The title world is up once the boot program's camera has a forward row (0x187390). */
    if (GREF(float, RAC1_ADDR(0x00187390u)) == 0.0f
        && GREF(float, RAC1_ADDR(0x00187394u)) == 0.0f) {
        return;
    }

    /* The title's wait counts from the first frame the title world is up. */
    if (title_from == 0) {
        title_from = frame;
    }

    /* The title plays 60 frames first, as a player would see it come up (assumed). */
    if (frame < title_from + 60) {
        return;
    }

    done = 1;
    rac1_start_level(openrac_game_start_level);
}

/* Once a frame (openrac_game_on_frame): the flight's frames counted down (skip), the options the
 * port remembers (options.c), the font the flights' captions are drawn in (flight_pictures.c), then
 * the start straight into a level. */
static void on_frame(unsigned frame) {
    /* The flight's frames run out a frame at a time. */
    if (flight_frames > 0) {
        --flight_frames;
    }

    rac1_options_frame();
    rac1_flight_font_capture();
    direct_start(frame);
}

/* gBolts (include/names.h). */
static int bolts(void) {
    return GREF(int, RAC1_ADDR(0x0015EE98u));
}

/* An in-game cutscene plays while the game mode is 2. */
static int in_cutscene(void) {
    return in_level() && GREF(int, LEVEL_MODE) == 2;
}

/* What the game's own skip of the scene playing reads, for Start to press too (the window's pad
 * bits). A cutscene (CutsceneModeUpdate) ends on Start pressed with L1, L2, R1 and R2 held. The
 * landing and the take-off (SpaceFlightUpdate's states 8 and 0, game mode 6) skip on Triangle,
 * Circle or Cross pressed (its pressed word & 0x70) once 30 ticks have played and the fade-in is
 * done: the landing jumps to its end frame and ends there (the ship's flags back, D_0015F6FC set,
 * game mode 0, control), the take-off jumps to its end. Start alone does nothing there. */
static int skip_buttons(void) {
    /* Start then is Start with L1, L2, R1 and R2 held, the game's cutscene skip. */
    if (in_cutscene()) {
        return 0x0F00;
    }

    /* In a landing or take-off, Start is Cross, the game's own skip there. */
    if (ship_scene()) {
        return 0x4000;
    }

    return 0;
}

/* For a crash report: the game mode word (D_L00_0015F6A8, the level's copy) while a level is
 * loaded, and the hero's position (gHeroPos: RAC1_HERO_POS, where rac1_version.h has it). */
static int game_mode(uint32_t* mode) {
    /* Outside a level there is no game mode word to report. */
    if (!in_level()) {
        return 0;
    }

    *mode = (uint32_t)GREF(int, LEVEL_MODE);

    return 1;
}

/* For a crash report: the hero's position, while a level is loaded. */
static int hero_position(float xyz[3]) {
#ifdef RAC1_HERO_POS
    /* Outside a level the hero's block holds nothing of his. */
    if (loaded_level < 0 || loaded_level >= LEVELS) {
        return 0;
    }

    /* x, y and z of the position. */
    for (int i = 0; i < 3; ++i) {
        xyz[i] = GREF(float, RAC1_HERO_POS + 4u * (unsigned)i);
    }

    return 1;
#else
    (void)xyz;
    return 0;
#endif
}

/* For OPENRAC_TRACE: the hero (D_0013F450, include/structs/hero.h: the motion's position at +0x80 and
 * rotation at +0x90, the state id at +0x2084), at this version's address (rac1_version.h). */
#define HERO RAC1_ADDR(0x0013F450u)

/* For OPENRAC_TRACE: the hero's position, rotation and state, while a level is loaded. */
static int hero(float position[3], float rotation[3], int32_t* state) {
    /* Outside a level the hero's block holds nothing of his. */
    if (loaded_level < 0 || loaded_level >= LEVELS) {
        return 0;
    }

    /* x, y and z of each vector. */
    for (int i = 0; i < 3; ++i) {
        position[i] = GREF(float, HERO + 0x80u + 4u * (unsigned)i);
        rotation[i] = GREF(float, HERO + 0x90u + 4u * (unsigned)i);
    }

    *state = GREF(int, HERO + 0x2084u);

    return 1;
}

/*
 * ShipTravelTo's first frame (state 3, timer 0) makes the two escort ships with CreateMoby when the
 * flight has a path, and moves and updates them at once with no null check. With a full pool (a
 * mod's extra enemies) one comes back 0 and the update reads a garbage moby. A documented
 * divergence: without room for both, this flight drops its path, as a flight without one does.
 */
#define SHIP_TIMER (RAC1_ADDR(0x0013E130u) + 0x24u)
#define SHIP_PATH (RAC1_ADDR(0x0013E130u) + 0x30u)
#define SHIP_TRAVEL 3
#define SHIP_ESCORTS 2

/* Drops the flight's path on ShipTravelTo's first frame when the pool has no room for both
 * escorts. */
static void escorts_need_room(void) {
    /* Only on the travel's first frame with a path, and only when the pool is short. */
    if (GREF(int, SHIP_STATE) != SHIP_TRAVEL || GREF(short, SHIP_TIMER) != 0
        || GREF(int, SHIP_PATH) < 0 || rac1_moby_pool_room(SHIP_ESCORTS)) {
        return;
    }

    GREF(int, SHIP_PATH) = -1;
    openrac_game_warn("ship escorts skipped: moby pool full (the flight plays without its path)");
}

/* The flight's update (func_00230A90), once a frame of the transition's flight loop (space.c). */
void func_00230A90(void) {
    flight_frames = 2;
    escorts_need_room();
    /* Hide missing scene actors so the update does not use a null moby (scene_actors.c). */
    rac1_scene_actors_pack();
    func_00230A90__game();
    rac1_scene_actors_unpack();
}

/*
 * Start during the flight between planets: the flight is done. The transition (space.c, after
 * func_0012F4A8) loops on the flight until D_0015F6FC is set (the flight sets it at its end), then
 * waits for the next level's load as it would have. Only while the flight's update runs: the same
 * word starts a new game from the menus. Not in a level's landing or take-off, which the same
 * update plays: there these writes skipped nothing (the screen went black and the landing played
 * on), and Start presses Cross instead (skip_buttons), the game's own skip.
 */
static void skip(void) {
    /* Only the flight through space (state 4): the same update runs while the ship leaves a planet
     * (states 3 and 7), where the write ended nothing and only stopped the frame's draw (the
     * level's dispatch draws nothing while D_0015F6FC is set): with Start held the world was gone,
     * and pressed again and again it flickered. */
    if (flight_frames > 0 && !ship_scene() && GREF(int, SHIP_STATE) == SHIP_FLIGHT) {
        /* The flight's own end: its playing flag cleared (the loader waits on it before it unloads
         * the old banks: ReRAC's 0x15ee4a, PAL D_0015EF4A, set to 1 before the loop) and done. */
        GREF(short, RAC1_ADDR(0x0015EF4Au)) = 0;
        GREF(int, OPENRAC_DATA(RAC1_ADDR(0x0015F6FCu))) = 1;
    }
}

/* Hands the port this game's answers to the shared host's callbacks, before main. */
__attribute__((constructor)) static void install_direct_start(void) {
#ifdef RAC1_MC_COMMAND
    /* Where libmc keeps the command sceMcSync reports and its result (rac1_version.h), for the
     * port's library to keep them there too (lib/mc.c). */
    openrac_game_mc_state(RAC1_MC_COMMAND, RAC1_MC_RESULT);
#endif
    openrac_game_on_frame = on_frame;
    openrac_game_bolts = bolts;
    openrac_game_skip_buttons = skip_buttons;
    openrac_game_skip = skip;
    openrac_game_mode = game_mode;
    openrac_game_hero_position = hero_position;
    openrac_game_hero = hero;
    openrac_game_touch = rac1_touch;
    openrac_game_front_end = &rac1_front_end;
    openrac_game_play_host = &rac1_play;
    openrac_game_tools_host = &rac1_tools;
}
