/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's loading screen held as long as the console shows its stars. Between levels the
 * boot program flies Ratchet's ship through space (the loop in 0x003BD870, mode 6): each pass runs
 * the flight's update, 0x003BCE00(loaded), where `loaded` says the next level's files are read
 * (0x001D4B48 >= 2). The flight plays laps of its scene (0x00225700: +0x34 the tick, +0x40 the
 * lap's last), random laps while the files load, then, once they are read, the approach to the
 * planet: the flight's state at 0x002D2008 has +0x51 set, the planet's draw callback (0x003C1660)
 * draws its globe and 0x003C1890 prints the level's name, fading in over the lap's last 75 ticks.
 * When the approach's lap ends with the files read, 0x003BCE00 returns 1 and the level starts.
 *
 * On the console the files take long to read, and the flight plays random laps of its scene
 * meanwhile (retail footage of a New Game's first load: three laps, then the approach). The port
 * reads them in a moment, so the files count as read here only once LOAD_SECONDS of the game's
 * passes (a pass is a tick, 60 a second: 0x003BDFB0 adds one to the scene's +0x34 a pass) have
 * gone by. The game's own code then plays its laps, ends the one playing, and plays the approach
 * (a lap of 122 ticks) at its normal speed; nothing is stretched or forced.
 * OPENRAC_RAC3_LOAD_SECONDS sets the duration (0 loads at once: the approach follows the first
 * lap).
 *
 * Start skips the flight while Skip cutscenes is on, as Going Commando's port skips its flights
 * (rac2/host/tools.c flight_skip): the hold is dropped, and once the level's files are read the lap
 * playing ends there (its tick at its last), and so does the approach that follows it, so the level
 * starts at once. Skipping only the hold left the lap playing and the whole approach to run: some
 * 5 s more of the flight, and Start looked as if it did nothing.
 *
 * Leaving a planet, the flight is the level's own copy (tools.c, rac3_level_flight), whose update
 * (Veldin's 0x004D7070) is wrapped and held the same way, LEVEL_LOAD_SECONDS long: the skip there ends the laps of the
 * level's copy of the flight's scene from the frame hook, found in the level's copy of the lap
 * (0x003BDFB0's, Veldin's 0x004D8220) by the address its first instructions form.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"
#include "rac3_version.h"

#define FLIGHT_SCENE RAC3_ADDR(0x00225700u)
#define FLIGHT_TICK (FLIGHT_SCENE + 0x34u)
#define FLIGHT_LAST (FLIGHT_SCENE + 0x40u)
#define FLIGHT_STATE RAC3_ADDR(0x002D2008u)
#define FLIGHT_APPROACH 0x51u
/* The level loader's state (0x0039A5C0): 2 and above once the level's files are read. */
#define LOADER_STATE RAC3_ADDR(0x001D4B48u)
#define LOADER_READ 2

/* How long the console takes to read a level's files, in seconds of the game's 60 passes a second.
 * Calibrated on retail's New Game load: three random laps (about 240 to 300 ticks each) play
 * before the approach, so the files are read after the second lap ends and before the third's. */
#define LOAD_SECONDS 10.0
/* The same for a planet's own flight to another, measured in PCSX2 with the disc's own speed
 * (Tyhrranosis to Daxx, two runs: read 8.3 s after leaving, landing after 13.0 and 14.1 s). */
#define LEVEL_LOAD_SECONDS 8.0
#define PASSES_PER_SECOND 60

/* The passes the files take to read: OPENRAC_RAC3_LOAD_SECONDS, else `seconds`. */
static int load_passes(double seconds) {
    const char* v = openrac_env_string("OPENRAC_RAC3_LOAD_SECONDS");

    /* An empty setting keeps the default. */
    if (v != NULL && *v != 0) {
        seconds = atof(v);
    }

    return seconds > 0.0 ? (int)(seconds * PASSES_PER_SECOND) : 0;
}

/* The game's own flight update, translated, which func_003BCE00 wraps. */
int func_003BCE00__game(int loaded);
int rac3_level_flight(void); /* tools.c */

/* Veldin's places of the levels' copies of the lap (0x003BDFB0) and of the lap's end (0x003C1510),
 * whose first instructions form the flight's scene (0x00225700) and its state (0x002D2008). */
#define LEVEL_LAP RAC3_LADDR(1, 0x004D8220u)
#define LEVEL_LAP_END RAC3_LADDR(1, 0x004DB780u)

static int s_passes;
static int s_was_loaded = 1;
static int s_skipping;
/* Whether the flight is playing: from its first pass to the one that ends it. */
static int s_active;

/* OPENRAC_RAC3_FLIGHT_LOG: one line a pass of the boot program's flight, on stderr: the pass, the
 * files' state, the scene playing (0x0016C580 +0x64) and its tick against its last, the approach,
 * the scene pack's parts (0x001D8CD4) and the flight's way (0x001D8CE8 to 0x001D8CEC). */
static void flight_log(int loaded, int over) {
    static int on = -1;

    /* The first call reads the setting; later calls reuse it. */
    if (on < 0) {
        const char* v = openrac_env_string("OPENRAC_RAC3_FLIGHT_LOG");

        on = v != NULL && *v != 0 && *v != '0';
    }

    /* With the log off there is nothing to print. */
    if (!on) {
        return;
    }

    fprintf(
        stderr,
        "flight pass %d loaded %d loader %d scene %d tick %d/%d approach %d parts %#x "
        "from %d to %d over %d\n",
        s_passes,
        loaded,
        GREF(int32_t, LOADER_STATE),
        GREF(int32_t, RAC3_ADDR(0x0016C580u) + 0x64u),
        GREF(int32_t, FLIGHT_TICK),
        GREF(int16_t, FLIGHT_LAST),
        GREF(uint8_t, FLIGHT_STATE + FLIGHT_APPROACH),
        GREF(uint32_t, RAC3_ADDR(0x001D8CD4u)),
        GREF(int32_t, RAC3_ADDR(0x001D8CE8u)),
        GREF(int32_t, RAC3_ADDR(0x001D8CECu)),
        over
    );
}

/* One pass of the game's flight; the last one (it returns 1) ends it. `loaded` is whether the files
 * count as read: while they do not, the flight's own look at the loader (0x003BE2D0: state 2 and
 * above) sees them unread too. That look, at the end of each lap, frees the sound banks of the
 * scenes it no longer needs (0x003BBD20: all but the approach's) and lets the loader go on; the
 * next lap is the approach only when `loaded` says so. With the two disagreeing, the port's held
 * stars went on with a random scene whose sound bank had been freed: its sound did not play,
 * and the loading screen was silent from about 5 s in until the approach. */
static int flight_pass(int loaded, int (*pass)(int loaded)) {
    const int32_t state = GREF(int32_t, LOADER_STATE);
    const int hide = !loaded && state >= LOADER_READ;

    /* While the files count as unread, the loader's state is held below read so the flight
     * agrees. */
    if (hide) {
        GREF(int32_t, LOADER_STATE) = LOADER_READ - 1;
    }

    const int over = pass(loaded);

    /* The state goes back unless the game moved the loader on itself during the pass. */
    if (hide && GREF(int32_t, LOADER_STATE) == LOADER_READ - 1) {
        GREF(int32_t, LOADER_STATE) = state;
    }

    return over;
}

/* One pass of the boot program's flight. */
static int boot_pass(int loaded) {
    const int over = flight_pass(loaded, func_003BCE00__game);

    flight_log(loaded, over);

    /* The flight's last pass ends the flight. */
    if (over) {
        s_active = 0;
    }

    return over;
}

/* The lap playing ends now: the next pass's lap is over (0x003BDFB0: past its last). */
static void end_lap(gaddr scene) {
    GREF(int32_t, scene + 0x34u) = GREF(int16_t, scene + 0x40u);
}

/* Runs one pass of the boot program's flight, the files held unread for the first LOAD_SECONDS.
 * Returns 1 on its last pass. */
int func_003BCE00(int loaded) {
    /* A pass with the files unread after one with them read is the start of a new load. */
    if (!loaded && s_was_loaded) {
        /* A new load: the files are not read yet. */
        s_passes = 0;
        s_skipping = 0;
    }

    s_was_loaded = loaded;
    s_active = 1;
    ++s_passes;

    /* A skip ends the lap playing once the files are read, so the approach comes at once. */
    if (s_skipping && loaded) {
        end_lap(FLIGHT_SCENE);
    }

    /* Skipping, or once the approach has begun, the hold is over and the files' real state goes
     * on. */
    if (s_skipping || GREF(uint8_t, FLIGHT_STATE + FLIGHT_APPROACH) != 0) {
        return boot_pass(loaded);
    }

    return boot_pass(loaded && s_passes >= load_passes(LOAD_SECONDS));
}

/* The address the first lui and the first addiu from its register form in the loaded level's copy
 * of a function at Veldin's place, 0 when its code has no such pair there. */
static gaddr level_formed(gaddr veldin_place) {
    /* A release with no paired place has no code to read. */
    if (veldin_place == 0) {
        return 0; /* a release whose levels' copy is not paired (NTSC-U's rac3_addresses.h) */
    }

    const gaddr code = OPENRAC_LCODE(1, veldin_place);

    /* Code not loaded, or too near the end of memory to read, gives no address. */
    if (code == 0 || code + 64u > openrac_guest_ram_size) {
        return 0;
    }

    uint32_t hi = 0;
    unsigned reg = 32;

    /* The pair is looked for in the copy's first 12 instructions. */
    for (unsigned i = 0; i < 12; ++i) {
        const uint32_t w = GREF(uint32_t, code + 4u * i);
        const unsigned op = w >> 26, rs = (w >> 21) & 31u, rt = (w >> 16) & 31u;

        /* The first lui gives the high half and the register the addiu must read. */
        if (op == 0x0Fu && reg == 32) { /* lui */
            hi = w << 16;
            reg = rt;
        } else if (op == 0x09u && reg != 32 && rs == reg) { /* addiu */
            const gaddr at = hi + (gaddr)(int32_t)(int16_t)(w & 0xFFFFu);

            return at >= 0x001D5680u && at < 0x00700000u ? at : 0;
        }
    }

    return 0;
}

/* The ship's scene's lap of the ship heading into the galaxy, the third of its four. */
#define GALAXY_LAP 2

/* Where a copy of the flight's lap picker keeps its laps: how many (0x001D8CF8), the one its check
 * for "all played" leaves out (0x001D8CFC), the marks of the laps played, one byte a lap
 * (0x001DA290; its reset, 0x003BE0C0, clears ten), and what each lap's pick returns (0x001DA268). */
typedef struct LapPicker {
    const char* name;
    gaddr count;
    gaddr excluded;
    gaddr played;
    gaddr values;
} LapPicker;

#define LAP_MARKS 10

/* Picks a lap with `pick`, the game's picker, never the galaxy's. The picker marks each lap it
 * picks, takes only unmarked ones, and clears every mark once all but the left-out one are marked.
 * Marking the galaxy's lap first is not enough: the port reads a level's files in about three laps,
 * so the marks fill within a flight or two, the picker clears them, the galaxy's with them, and then
 * picks it as often as any other (the galaxy came back on nearly every trip). So the clearing is
 * done here first, as the picker would do it, and the galaxy's lap is marked after it: the picker
 * then always finds an unmarked lap other than the galaxy's and never clears. With four laps that
 * leaves at least two to pick from, so the picker's wish for a lap other than the one playing is
 * always met. A deviation from the game, which picks among all four on every flight. */
static int pick_without_galaxy(const LapPicker* p, int (*pick)(void)) {
    /* A copy whose places are not known: the game's own pick. */
    if (p->count == 0 || p->excluded == 0 || p->played == 0 || p->values == 0) {
        return pick(); /* a release whose copy is not paired (NTSC-U's levels) */
    }

    const int count = GREF(int32_t, p->count);
    const int excluded = GREF(int32_t, p->excluded);

    /* A lap count the galaxy's lap is not in, or more than the marks, or marks outside the RAM: the
     * game's own pick. */
    if (count <= GALAXY_LAP || count > LAP_MARKS
        || p->played + LAP_MARKS > openrac_guest_ram_size) {
        return pick();
    }

    int open = 0;

    /* The unmarked laps the picker could take, not counting the left-out one and the galaxy's. */
    for (int i = 0; i < count; i++) {
        /* A lap the picker could still take. */
        if (i != excluded && i != GALAXY_LAP && GREF(uint8_t, p->played + (gaddr)i) == 0) {
            open++;
        }
    }

    /* None left: the marks are cleared first, as the picker would clear them. */
    if (open == 0) {
        /* Every mark, as the picker's reset clears ten. */
        for (int i = 0; i < LAP_MARKS; i++) {
            GREF(uint8_t, p->played + (gaddr)i) = 0;
        }
    }

    uint8_t before[LAP_MARKS];

    GREF(uint8_t, p->played + GALAXY_LAP) = 1;

    /* The marks as they were before the pick, to find the lap it marks. */
    for (int i = 0; i < LAP_MARKS; i++) {
        before[i] = GREF(uint8_t, p->played + (gaddr)i);
    }

    const int value = pick();
    int picked = -1;

    /* The lap whose mark the pick set is the one picked. */
    for (int i = 0; i < count; i++) {
        /* A mark that was not there before. */
        if (before[i] == 0 && GREF(uint8_t, p->played + (gaddr)i) != 0) {
            picked = i;
        }
    }

    fprintf(
        stderr,
        "[info] rac3: flight lap %d picked (%s, value %d, %d laps, %d left out, %s)\n",
        picked,
        p->name,
        value,
        count,
        excluded,
        open == 0 ? "marks cleared first" : "marks kept"
    );

    return value;
}

/* The levels' copy of the picker (0x003BDD38's, Veldin's 0x004D8360), with its own laps, at
 * Veldin's places; the trip's row's value (0x0016C580 + 0x2E) is 5 for the ship's flight. */
#define LOADING_VALUE (RAC3_ADDR(0x0016C580u) + 0x2Eu)
#define LOADING_SHIP 5

int func_L01_004D8360__game(void);

/* A planet's own flight never plays the galaxy's lap. */
int func_L01_004D8360(void) {
    /* Not the ship's flight: the game's own pick. */
    if (GREF(int16_t, LOADING_VALUE) != LOADING_SHIP) {
        return func_L01_004D8360__game();
    }

    const LapPicker level = {
        "the level's",
        RAC3_LADDR(1, 0x001DB8E8u) != 0 ? OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001DB8E8u)) : 0,
        RAC3_LADDR(1, 0x001DB8ECu) != 0 ? OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001DB8ECu)) : 0,
        RAC3_LADDR(1, 0x001E12C0u) != 0 ? OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001E12C0u)) : 0,
        RAC3_LADDR(1, 0x001E1298u) != 0 ? OPENRAC_LDATA(1, RAC3_LADDR(1, 0x001E1298u)) : 0,
    };

    return pick_without_galaxy(&level, func_L01_004D8360__game);
}

/* The level a menu of the front end asks for: 1 for a New Game, else the save's planet. */
#define FRONT_END_LEVEL_NEXT RAC3_ADDR(0x001D9D04u)
#define NEW_GAME_LEVEL 1

int func_003BE0F0__game(void);
int func_003BDD38__frontbin__game(void);

/* The flight leaving the front end picks with the boot program's picker (0x003BE0F0) or frontbin's
 * (0x003BDD38), both on the boot program's laps. A New Game's flight keeps the game's pick, the
 * galaxy's lap among them, its way into Veldin; a loaded save's never plays it. */
static int front_end_lap(int (*pick)(void), const char* name) {
    /* A New Game's flight keeps the game's pick, the galaxy's lap among them. */
    if (GREF(int32_t, FRONT_END_LEVEL_NEXT) == NEW_GAME_LEVEL) {
        return pick();
    }

    const LapPicker boot = {
        name,
        RAC3_ADDR(0x001D8CF8u),
        RAC3_ADDR(0x001D8CFCu),
        RAC3_ADDR(0x001DA290u),
        RAC3_ADDR(0x001DA268u),
    };

    return pick_without_galaxy(&boot, pick);
}

/* The boot program's picker, for the flight leaving the front end. */
int func_003BE0F0(void) {
    return front_end_lap(func_003BE0F0__game, "the boot program's");
}

/* Frontbin's picker, for the flight leaving the front end. */
int func_003BDD38__frontbin(void) {
    return front_end_lap(func_003BDD38__frontbin__game, "frontbin's");
}

/* The flight's state (render.c: the planet's picture), 0 outside a flight. */
gaddr rac3_loading_state(void) {
    /* During a level's own flight, its copy's state is the one the planet's picture reads. */
    if (rac3_level_flight() == 0) {
        return level_formed(LEVEL_LAP_END);
    }

    return s_active ? FLIGHT_STATE : 0;
}

/* Start was pressed with Skip cutscenes on during a level's own flight. */
static int s_level_skipping;

/* Start with Skip cutscenes on (openrac_game_skip): the flight ends as soon as the game lets it. */
void rac3_loading_skip(void) {
    /* A level's own flight is skipped from the frame hook; the boot program's from its update. */
    if (rac3_level_flight() == 0) {
        s_level_skipping = 1;
    } else if (s_active) {
        s_skipping = 1;
    }
}

int func_L01_004D7070__game(int loaded);

/* One pass of a planet's own flight (the levels' copy of 0x003BCE00): the ship's is held for the
 * console's load time as the boot program's, else the port's quick loading leaves one lap before
 * the approach. The other trips play as they come. Returns 1 on its last pass. */
int func_L01_004D7070(int loaded) {
    static int passes;
    static int was_loaded = 1;
    const gaddr state = level_formed(LEVEL_LAP_END);

    /* A pass with the files unread after one with them read is the start of a new load. */
    if (!loaded && was_loaded) {
        passes = 0;
    }

    was_loaded = loaded;
    ++passes;

    /* Another scene, a skip, a copy whose state is not found, or the approach begun: no hold. */
    if (GREF(int16_t, LOADING_VALUE) != LOADING_SHIP || s_level_skipping || state == 0
        || GREF(uint8_t, state + FLIGHT_APPROACH) != 0) {
        return flight_pass(loaded, func_L01_004D7070__game);
    }

    return flight_pass(
        loaded && passes >= load_passes(LEVEL_LOAD_SECONDS), func_L01_004D7070__game
    );
}

/* Once a frame: a level's own flight skipped ends its laps once the files are read (the level's
 * loop passes them as read the pass after the loader says so, and its lap's end then starts the
 * approach, which ends in its turn). */
static void (*s_previous_frame)(unsigned frame);

/* Ends the laps of a skipped level flight once the files are read, after the frame hook installed
 * before. */
static void loading_frame(unsigned frame) {
    /* The hook installed before runs first. */
    if (s_previous_frame != NULL) {
        s_previous_frame(frame);
    }

    /* Only a skipped level flight needs work. */
    if (!s_level_skipping) {
        return;
    }

    /* Once the level's own flight is over, the skip is done. */
    if (rac3_level_flight() != 0) {
        s_level_skipping = 0;
        return;
    }

    const gaddr scene = level_formed(LEVEL_LAP);

    /* The lap ends only once its code is found and the loader has the files read. */
    if (scene != 0 && GREF(int32_t, LOADER_STATE) >= LOADER_READ) {
        end_lap(scene);
    }
}

/* Installs the loading screen's frame hook in front of the one installed before. */
void rac3_loading_install(void) {
    s_previous_frame = openrac_game_on_frame;
    openrac_game_on_frame = loading_frame;
}
