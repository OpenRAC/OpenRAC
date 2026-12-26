/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The calls of the sound library (989snd) that Size Matters makes (NTSC-U) and the shared replacements
 * (common/lib/snd.c) do not have. The library's own routines send each command to its driver on the
 * console's second processor and wait for the answer there, which never comes in the port: the two that
 * send answer at once, so that a command nobody replaces ends. */
#include <stdio.h>

#include "game_protos.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"
#include "openrac/sound_engine.h"

/* What a change of a sound sets (openrac_sound_set_params). */
#define SET_VOLUME 1
#define SET_PAN 6

/* A pan the game does not want to change. */
#define KEEP_PAN (-2)

/* Calls the game's `callback` with an answer, as the driver would. */
static void answer(gaddr callback, int value, long long argument) {
    /* The game may not want the answer. */
    if (callback != 0) {
        GFN(void (*)(int, long long), callback)(value, argument);
    }
}

/* Says once for each number that a command has no replacement. */
static void unanswered(int command) {
    static unsigned char said[256];

    /* Only the numbers that the table holds. */
    if (command >= 0 && command < 256 && !said[command]) {
        said[command] = 1;
        fprintf(stderr, "[game] sound command 0x%02X has no replacement in the port\n", command);
    }
}

/* snd_SendIOPCommandAndWait (0x01EBA548): 0. */
int game_snd_SendIOPCommandAndWait(unsigned int command, int size, gaddr data) {
    (void)size;
    (void)data;
    unanswered((int)command);

    return 0;
}

/* snd_SendIOPCommandNoWait (0x01EBA018): its callback gets 0. */
void game_snd_SendIOPCommandNoWait(
    int command, int size, gaddr data, gaddr callback, long long argument
) {
    (void)size;
    (void)data;
    unanswered(command);
    answer(callback, 0, argument);
}

/* snd_BankLoadFromIOP_CB: loads the bank that the game sent to the second processor's memory. */
void game_snd_BankLoadFromIOP_CB(int bank, int callback, long long argument) {
    answer((gaddr)callback, openrac_lib_snd_BankLoadFromIOP(bank), argument);
}

/* snd_GetLastLoadError: none. */
int game_snd_GetLastLoadError(void) {
    return 0;
}

/* snd_PauseSound, snd_ContinueSound: of the streams (the game's music and speech). The port has no pause
 * of one sound of a bank; it goes on. */
void game_snd_PauseSound(int sound) {
    openrac_stream_pause((uint32_t)sound, 1);
}

void game_snd_ContinueSound(int sound) {
    openrac_stream_pause((uint32_t)sound, 0);
}

/* snd_SetSoundVolPan: a stream has a volume only. */
void game_snd_SetSoundVolPan(int sound, int volume, int pan) {
    /* A stream, or a sound of a bank. */
    if (openrac_stream_live((uint32_t)sound)) {
        openrac_stream_set_volume((uint32_t)sound, volume);
    } else {
        openrac_sound_set_params(
            (uint32_t)sound, SET_VOLUME | (pan != KEEP_PAN ? SET_PAN : 0), volume, pan, 0, 0
        );
    }
}

/* snd_SetSFXGlobalReg: a value that the driver's sound scripts can read. The port has none. */
void game_snd_SetSFXGlobalReg(int number, signed char value) {
    (void)number;
    (void)value;
}

/* snd_StreamSafeCheckCDIdle_CB: 1, the drive is always idle. */
void game_snd_StreamSafeCheckCDIdle_CB(int mode, int callback, long long argument) {
    (void)mode;
    answer((gaddr)callback, 1, argument);
}
