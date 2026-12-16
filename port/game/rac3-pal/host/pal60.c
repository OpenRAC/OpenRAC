/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal (PAL) in its own 60 Hz mode, as the port runs it (hostgen.json tick_rate 60,
 * rac1-pal's way: docs/port/SETTINGS.md, "The tick and the frames").
 *
 * The PAL game has the mode NTSC-U always runs in: with the state word 0x00143950 at 0, every level
 * load sets the speed scales to NTSC-U's (func_L01_0044DF00 with 0: D_001D5308 1.0 where 50 Hz has
 * 1.2, 1/60 s a tick where it has 1/50). The front end reads the word itself (its effects' rates,
 * the timer's divisor). The boot code sets it to 1 before the main menu, so it is cleared there, and
 * the level load always takes the 60 Hz branch. Nothing may set it later either (a memory card's
 * options, the multiplayer executable's start), so it is cleared again after each frame, as
 * rac1-pal's is.
 *
 * The numbers PAL's code keeps at 50 Hz whatever the mode (a 150-tick boot screen where NTSC-U
 * counts 180) are NTSC-U's from the disc on (tables/pal60.tsv, rac3_pal60.py), and those it
 * reads as data as they are loaded (pal60_data.c).
 */
#include <stddef.h>
#include <stdint.h>

#include "exec.h"
#include "game_protos.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "pal60_data.h"
#include "rac3_version.h"

#define STATE_WORD RAC3_ADDR(0x00143950u) /* 1: PAL's 50 Hz mode, 0: 60 Hz */
/* The multiplayer executable's copy of it (D_001A5810). */
#define MP_STATE_WORD RAC3_LADDR(39, 0x001A5810u)

/* The boot code's next step after it sets the state word to 1 (the boot program's main): the
 * word goes back to 0 first, and the program's own data gets NTSC-U's numbers. */
void func_0039C458(gaddr work) {
    GREF(int32_t, STATE_WORD) = 0;
    rac3_pal60_program(OPENRAC_OVERLAY_EXE);
    func_0039C458__game(work);
}

/* The level load's 50 or 60 Hz switch: always 60 Hz. */
void func_L01_0044DF00(int fifty) {
    (void)fifty;
    func_L01_0044DF00__game(0);
}

#ifdef RAC3_NTSC

/* NTSC-U has only the 60 Hz mode. */
void rac3_pal60_install(void) {}

#else

/* The frame hook another part set before this one, which runs first. */
static void (*s_previous_frame)(unsigned frame);

/* After each frame: the running executable's state word stays at 60 Hz. */
static void hold_sixty(unsigned frame) {
    /* The hook that was there before keeps running. */
    if (s_previous_frame != NULL) {
        s_previous_frame(frame);
    }

    const int multiplayer = rac3_exec_program() == RAC3_EXEC_MULTIPLAYER;

    GREF(int32_t, multiplayer ? MP_STATE_WORD : STATE_WORD) = 0;
}

/* Installs the hook, from crt0 (entry.c). */
void rac3_pal60_install(void) {
    s_previous_frame = openrac_game_on_frame;
    openrac_game_on_frame = hold_sixty;
}

#endif
