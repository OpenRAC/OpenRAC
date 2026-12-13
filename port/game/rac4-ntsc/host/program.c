/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Which of Deadlocked's programs is loaded, and --level N from the front end.
 *
 * The boot loop (func_00157C58) calls the running program's entry (the front end's 0x00437EB0
 * first), and when it returns func_001579A0 copies the next program in from the block at D_21DA24
 * and returns its entry: a level's program is a whole game of its own (its .text at about
 * 0x003C0000, ~3 MB) loaded over the front end's. The level number it loads is D_0021DE10. The port
 * wraps func_001579A0 to say which overlay a code address means (hostgen.json "overlay_hook").
 *
 * The front end leaves for a level as func_0045CA60 (request_level_change) does: the next level in
 * D_002212E0 and the exit word D_0021EDBC set, which the front end's loop (0x00437EB0) tests. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"

#define LEVELS 75
#define CURRENT_LEVEL 0x0021DE10u
#define NEXT_LEVEL 0x002212E0u
#define FRONT_END_EXIT 0x0021EDBCu
#define SEEN_PICTURES 0x00221F20u
#define SEEN_PICTURES_BYTES 4
#define CHALLENGES 0x001F87F0u
#define CHALLENGE_BLOCK 0x304u
#define BOT_UPGRADES 0x00171B80u

static int loaded_overlay = OPENRAC_OVERLAY_EXE;

static const char* const level_names[LEVELS] = {
    [0] = "Multiplayer Menu",
    [1] = "DreadZone Station",
    [2] = "Catacrom IV",
    [4] = "Sarathos",
    [5] = "Kronos",
    [6] = "Shaar",
    [7] = "Orxon",
    [8] = "Valix Belt",
    [10] = "Torval",
    [11] = "Stygia",
    [13] = "Maraxus",
    [14] = "Ghost Station",
    [15] = "DreadZone Station Interior",
    [41] = "Battledome",
};

static openrac_front_end front_end = {
    .levels = LEVELS,
    .level_names = level_names,
    .level = CURRENT_LEVEL,
};

int rac4_loading_active(void);   /* host/render.c */
void rac4_loading_install(void); /* host/render.c */

/* The loading screen's flight to Dreadzone Station is drawn as a world of its own, the loading
 * pack's (GameProfile::loading_world, level 97): world_to_draw's -2 while it shows. */
static int loading_flight(void) {
    return rac4_loading_active() ? 0 : -1;
}

/* The hero, for OPENRAC_WALK, OPENRAC_RECORD and the camera tools (frontend/record.cpp): his place and
 * turn and the player's state, from the player's block. Level 1 (the station and the Battledome) keeps
 * its place at 0x2302E0, its turn (x, y, yaw) at 0x369010 and its state at 0x2304D0; Catacrom IV's block
 * lies 0x3480 lower, Sarathos's (level 4) 0x80 lower still (place 0x22CDE0; its turn reads the yaw the
 * Landstalker holds too: -1.544 on its pad), Kronos's (level 5) 0x30C0 lower (place 0x22D220), the Valix Belt's
 * (level 7) 0x3640 lower (place 0x22CCA0, turn 0x3659D0, state 0x22CE90) and Torval's (level 10) 0x32C0 lower
 * (place 0x22D020, state 0x22D210: 49 on the hoverbike). A level whose block is not known says no hero. */
#define HERO_POSITION 0x002302E0u
#define HERO_ROTATION 0x00369010u
#define HERO_STATE 0x002304D0u
#define CATACROM_BLOCK 0x3480u
#define SARATHOS_BLOCK 0x3500u
#define KRONOS_BLOCK 0x30C0u
#define VALIX_BLOCK 0x3640u
#define TORVAL_BLOCK 0x32C0u

static int hero(float position[3], float rotation[3], int32_t* state) {
    int32_t level;
    uint32_t lower = 0;

    memcpy(&level, G(CURRENT_LEVEL), sizeof level);

    /* Each level's player block lies a fixed distance below level 1's (see above). Level 1 has none
     * to subtract, and a level with no known block has no hero. */
    if (level == 2) {
        lower = CATACROM_BLOCK;
    } else if (level == 4) {
        lower = SARATHOS_BLOCK;
    } else if (level == 5) {
        lower = KRONOS_BLOCK;
    } else if (level == 7) {
        lower = VALIX_BLOCK;
    } else if (level == 10) {
        lower = TORVAL_BLOCK;
    } else if (level != 1) {
        return 0;
    }

    memcpy(position, G(HERO_POSITION - lower), 3 * sizeof(float));
    memcpy(rotation, G(HERO_ROTATION - lower), 3 * sizeof(float));
    memcpy(state, G(HERO_STATE - lower), sizeof *state);

    return 1;
}

void rac4_install_front_end(void) {
    openrac_game_front_end = &front_end;
    openrac_game_flight = loading_flight;
    openrac_game_hero = hero;
    rac4_loading_install();
}

/* The programs' range (hostgen.json "relocate"): what a level's program replaces, from .lit up to
 * above the longest level's .text (level 0's ends at 0x0077E120). */
#define PROGRAMS_LOW 0x0021E180u
#define PROGRAMS_HIGH 0x00800000u
#define PROGRAM_GP 0x0022597Fu /* $gp, main.elf's .reginfo, the same in every program */

static int32_t word(gaddr at) {
    int32_t v;

    memcpy(&v, G(at), sizeof v);
    return v;
}

static void set_word(gaddr at, int32_t v) {
    memcpy(G(at), &v, sizeof v);
}

int func_001579A0__game(void);
void func_004E5550(void);

int func_001579A0(void) {
    static int range_set;

    /* The relocation's $gp and the levels' range are set once, on the first call, before the game
     * copies a program in. */
    if (!range_set) {
        range_set = 1;
        /* As rac3-pal: only $gp and the levels' range. The executable's own C is not relocated
         * (its front end gives way to the levels' copies, which hostgen names apart: hostgen.json
         * "place_kinds_as_levels"). A level function named after another level (func_L00_...) is
         * paired with the loaded level's code from that level's program
         * (<data>/decompiler_out/rac4/levels/NN/overlay.bin, program/levels.cpp). */
        openrac_guest_set_relocation(0, 0, PROGRAM_GP, NULL, 0, 0);
        openrac_guest_set_level_range(PROGRAMS_LOW, PROGRAMS_HIGH);
    }

    const int entry = func_001579A0__game();
    const int level = word(CURRENT_LEVEL);

    loaded_overlay = level >= 0 && level < LEVELS ? level : OPENRAC_OVERLAY_EXE;
    fprintf(
        stderr,
        "[info] rac4: next program: level %d (next word %d), entry 0x%08x\n",
        level,
        word(NEXT_LEVEL),
        (unsigned)entry
    );

    return entry;
}

/* hostgen.json: "overlay_hook": true. */
int openrac_game_loaded_overlay(void) {
    return loaded_overlay;
}

void openrac_game_restore_overlay(int overlay) {
    loaded_overlay = overlay >= 0 && overlay < LEVELS ? overlay : OPENRAC_OVERLAY_EXE;
}

/* OPENRAC_RAC4_NEXT=FRAME:LEVEL, and --level N with OPENRAC_DIRECT (at the DIRECT_FRAME-th VIF1
 * chain, once the main menu runs): the front end is sent to LEVEL. Called with each VIF1 chain
 * sent (dma.c). */
#define DIRECT_FRAME 1000

void rac4_program_probe(void) {
    static long frame = -1, level;
    static long sent;

    /* The first call reads the settings; later calls keep what it found. */
    if (frame < 0) {
        const char* v = openrac_env_string("OPENRAC_RAC4_NEXT");
        char* end = NULL;

        frame = v != NULL ? strtol(v, &end, 10) : 0;
        level = end != NULL && *end == ':' ? strtol(end + 1, NULL, 10) : -1;

        /* With no OPENRAC_RAC4_NEXT, --level under OPENRAC_DIRECT sends the front end at the
         * DIRECT_FRAME-th chain. */
        if (frame <= 0 && openrac_game_start_level >= 0
            && openrac_env_string("OPENRAC_DIRECT") != NULL) {
            frame = DIRECT_FRAME;
            level = openrac_game_start_level;
        }
    }

    /* Only the front end's chain of the frame asked for sends it on, once. */
    if (frame <= 0 || level < 0 || loaded_overlay != OPENRAC_OVERLAY_EXE || ++sent != frame) {
        return;
    }

    fprintf(
        stderr,
        "[info] rac4: the front end was sent to level %ld (current %d)\n",
        level,
        word(CURRENT_LEVEL)
    );

    /* Level 1 is left the way the main menu's New Game leaves for it. Every other level is set up
     * by hand: its challenges, the bot upgrades, then the next level and the exit word. */
    if (level == 1) {
        /* Level 1 as the main menu's New Game leaves for it (func_004D3618's first case):
         * func_004E5550 sets 0x00171B2C, 0x001DFC48 and 0x0021DAD8 to 1 and calls
         * request_level_change(1, 1, -1). Writing only the next level skipped those words. */
        func_004E5550();
    } else {
        /* A planet's challenges: 12-byte records in its 0x304-byte progress block at 0x001F87F0,
         * status at +8 (bit 0 exists, bit 1 = available, bit 2 active) and attempts at +9. A fresh game has none for any planet
         * but Dreadzone, so the level stops at an empty CHALLENGES menu. Marking the first one
         * available makes level entry (func_0046AC80's scan) pick and start it, as in retail.
         * OPENRAC_RAC4_CHALLENGE=0 keeps the empty menu. */
        const char* challenge = openrac_env_string("OPENRAC_RAC4_CHALLENGE");

        /* Only levels up to 20 index a challenge block; OPENRAC_RAC4_CHALLENGE=0 leaves its records
         * empty. */
        if (level <= 20 && (challenge == NULL || strcmp(challenge, "0") != 0)) {
            uint8_t* first = G(CHALLENGES + (gaddr)((level - 1) % 20) * CHALLENGE_BLOCK);

            /* A first challenge whose status is still 0 belongs to a fresh game; a status already
             * set is left alone. */
            if (first[8] == 0) {
                /* Retail's Catacrom arrival (savestate 17) has 7 for the running challenge (bit 0 exists,
                 * bit 1 available, bit 2 active) and 1 for each other challenge the planet defines; the
                 * CHALLENGES page lists the records with bit 0 set. Level entry adds bit 2. */
                first[8] = 3;
                first[9] = 0;
                /* The planet's own flags byte at +0x300 of its block: bit 0 exists, bit 1 available (Planet Select
                 * sets them when the planet unlocks; Dreadzone's is 3 from a new game), bit 3 campaign complete.
                 * A campaign win (func_L00_005DB7C0 -> func_L00_005DB970) only re-checks a planet's challenges
                 * (func_L00_005DBE48 sets bit 1 on the dread ones) when that byte has bit 1, so without it the
                 * dread challenges stayed padlocked after Valix's Let the Light Shine Through. */
                first[0x300] |= 3;
                const int defined =
                    level == 2 ? 7
                               : (
                                     level == 4 ? 7 : (level == 7 ? 6 : (level == 10 ? 5 : 1))
                                 ); /* retail's counts (Catacrom, Sarathos, Valix, Torval) */
                /* Sarathos's table has seven: its fifth, Search and Destroy, is not listed in retail at the end of the
                 * planet (the dread challenges are Check Me Out and Swamp Fever) and black-screens when forced to start. */
                const int hidden = level == 4 ? 4 : -1;
                /* OPENRAC_RAC4_UNLOCK_CHALLENGES=1 (test aid): every defined challenge is available, so the pause
                 * menu's CHALLENGES page can start any of them (Sarathos's Puma and Landstalker ones). */
                const char* unlock = openrac_env_string("OPENRAC_RAC4_UNLOCK_CHALLENGES");
                const uint8_t others = (unlock != NULL && unlock[0] == '1') ? 3 : 1;

                /* Every other challenge the planet defines gets the status the setting asks for,
                 * except the hidden one. */
                for (int i = 1; i < defined; i++) {
                    /* A challenge that already has a status keeps it, and the hidden one stays
                     * unlisted. */
                    if (i != hidden && first[i * 12 + 8] == 0) {
                        first[i * 12 + 8] = others;
                    }
                }
            }
        }

        /* The bot upgrades a player has by then: one byte each at 0x00171B80 (the save's copy;
         * func_0047D368 sets it and the level's bot block). Retail gives two as challenge rewards
         * (the challenge table's completion record, byte 4): the Hacker (7) for Catacrom's fourth
         * challenge ("Rise Up"), 9 for Sarathos's fourth. Without the Hacker the bots never offer D-pad Right
         * at a hacker orb, and Torval's first challenge (its forcefield orbs) cannot be finished. */
        if (level != 1 && level != 2 && level <= 20) {
            uint8_t* upgrades = G(BOT_UPGRADES);

            upgrades[7] = 1;

            /* Sarathos's fourth challenge is the one that rewards upgrade 9, so a start there
             * leaves it unset. */
            if (level != 4) {
                upgrades[9] = 1;
            }
        }

        set_word(NEXT_LEVEL, (int32_t)level);
        set_word(FRONT_END_EXIT, 1);
    }
    /* The loading screen's picks (func_004F4E88): a byte per picture shown (0x00221F20, as many
     * as the word at 0x00220978 says, 4 for Dreadzone), never the one D_001DFC40.last names. Over
     * the title they hold the attract loop's picks, and with every other byte set and the free one
     * the last, its random pick never ends. A new game starts them clear. */
    memset(G(SEEN_PICTURES), 0, SEEN_PICTURES_BYTES);
}

/* func_004F24A8 (the boot program's copy): a level's number to the planet the loading screen
 * names (0 none, 1-4), through a jump table at 0x003D32B0 whose cases are 8-byte returns the
 * decompilation splits into functions of their own (func_004F24F8 1, func_004F2500 2,
 * func_004F2508 3, func_004F2510 4; 0x004F24F0 and func_004F2518 0). Translated, a jump to one of
 * those is a jump out of the function, which returned no value: levels 6, 7, 8, 10, 11, 13, 14 and
 * 15 then read through a bad pointer in func_00462160 (0x0205C110) at their load. */
int func_004F24A8__game(int a0);

int func_004F24A8(int a0) {
    /* In a level's program the game's own copy runs; this replacement serves the boot program's. */
    if (openrac_guest_overlay() >= 0) {
        return func_004F24A8__game(a0); /* a level's copy: its own table and cases */
    }

    int32_t index = a0 - 1;

    /* Split screen's levels are numbered from 0x15, not 1, so the index starts there. */
    if (GREF(int32_t, 0x0021EDD4u) == 0 && GREF(int32_t, 0x0021EDD8u) == 1) {
        index = a0 - 0x15; /* split screen's levels */
    }

    /* The jump table has 15 entries; a level number outside it names no planet. */
    if ((uint32_t)index >= 15u) {
        return 0;
    }

    /* Each table entry is the address of one of the split-off functions that return the planet; the
     * case turns that address into the planet's number. */
    switch (GREF(uint32_t, 0x003D32B0u + 4u * (uint32_t)index)) {
        case 0x004F24F8u:
            return 1;
        case 0x004F2500u:
            return 2;
        case 0x004F2508u:
            return 3;
        case 0x004F2510u:
            return 4;
        default:
            return 0;
    }
}

/* TEMP (Kotor 2026-12-10, exit-pad black screen; a workaround until the real cause is found):
 * func_L00_005B2E70 and every level's copy of it (level 1's 0x0054D3A0) is the screen-fade step
 * (f12 = step): each player's fade (level 0's 0x00222190, level 1's 0x00222A50) goes up by the step
 * and it answers 1 once every fade has reached step + 1.0. After the first arena the exit pad's
 * controller (class 8355, state 14) calls it with 0.1 each frame and leaves state 14 on 1; retail
 * does so the frame the fade reaches 1.0. In the port another writer pulls the fade back below 1.0
 * within the frame and clamps it to exactly 1.0 after, so the step lands just short of 1.1 every
 * frame, 8355 stays in state 14 and the screen stays black (work/testteam/kotor_exit_pad_claude2.md).
 * Here every fade at 1.0 or above after the game's own step (1e-3 below for the round-to-zero
 * sums) counts as done. OPENRAC_RAC4_FADE_STRICT=1 turns this off. */
int func_L00_005B2E70__game(float a0);

int func_L00_005B2E70(float a0) {
    static int strict = -1;

    /* The setting is read once. */
    if (strict < 0) {
        strict = openrac_env_string("OPENRAC_RAC4_FADE_STRICT") != NULL;
    }

    const int done = func_L00_005B2E70__game(a0);

    /* The game's own answer stands once it says done, and always with OPENRAC_RAC4_FADE_STRICT
     * set. */
    if (done || strict) {
        return done;
    }

    const gaddr fade = openrac_relocate_level_data(0, 0x00222190u);
    const gaddr players = (gaddr)word(0x0021DDA4u);
    const int32_t count = players != 0 ? word(players) : 0;
    int reached = count > 0;

    /* Every player's fade must have reached 1.0 (less the rounding margin); the walk stops at the
     * first one that has not. */
    for (int32_t i = 0; i < count && reached; i++) {
        float f;

        memcpy(&f, G(fade + 4u * (uint32_t)i), sizeof f);
        reached = f >= 1.0f - 1e-3f;
    }

    return reached;
}

/* OPENRAC_RAC4_SKIP_WAVES (a debug workaround, owner 2026-12-09): the first arena after Boot Camp spawns
 * no enemies yet (its node spawn tick, func_L01_0056C878, never feeds the pools), so its wave manager waits
 * forever. func_L01_0056B5B0 is that manager's idle check (each frame, a0 = its pvars): its wave nodes hang
 * off owner+0x3F0 (next at node+0x1AC), and a node is done when its progress bits (+0x178) cover its
 * required bits (+0x174). With the variable set, every node is marked done, so the waves end at once. */
int func_L01_0056B5B0__game(int a0);

int func_L01_0056B5B0(int a0) {
    static int skip = -1;

    /* The setting is read once; an empty value or 0 leaves it off. */
    if (skip < 0) {
        const char* v = openrac_env_string("OPENRAC_RAC4_SKIP_WAVES");

        skip = v != NULL && v[0] != '\0' && v[0] != '0';
    }

    /* With the setting on and the manager's pvars inside main memory, its wave nodes are marked
     * done. */
    if (skip && a0 != 0 && (gaddr)a0 < 0x02000000u) {
        gaddr node = GREF(uint32_t, (gaddr)a0 + 0x3F0u);
        int marked = 0;

        /* The walk is capped at 64 nodes and ends at a link outside main memory, so a broken list
         * cannot run it forever. */
        for (int k = 0; k < 64 && node != 0 && node < 0x02000000u; ++k) {
            /* A node whose progress bits differ from its required bits is not done; copying the
             * required bits over marks it done. */
            if (GREF(uint32_t, node + 0x178u) != GREF(uint32_t, node + 0x174u)) {
                GREF(uint32_t, node + 0x178u) = GREF(uint32_t, node + 0x174u);
                ++marked;
            }

            node = GREF(uint32_t, node + 0x1ACu);
        }

        /* Log only when a node was changed. */
        if (marked != 0) {
            fprintf(
                stderr,
                "[info] OPENRAC_RAC4_SKIP_WAVES: %d wave(s) of the manager at %08x marked done\n",
                marked,
                (unsigned)a0
            );
        }
    }

    return func_L01_0056B5B0__game(a0);
}
