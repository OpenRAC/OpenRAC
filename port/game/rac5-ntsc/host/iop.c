/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Requests to the console's second processor that Size Matters (NTSC-U) makes at its start and the
 * shared replacements do not answer. The port has no such processor: its drivers' work is done by the
 * library replacements, so a driver is loaded as soon as it is asked for. */
#include <stdarg.h>

#include "game_protos.h"
#include "openrac/guest.h"

/* The id every driver gets: any positive number says that it is loaded. */
#define RAC5_MODULE_ID 1

/* sceSifLoadModule (0x01ED87B8): loads the driver file `path`. Returns its id. */
int game_sceSifLoadModule(gaddr path, int length, gaddr arguments) {
    (void)path;
    (void)length;
    (void)arguments;
    return RAC5_MODULE_ID;
}

/* sceSifLoadStartModule (0x01ED87D8): the same, with the driver's own answer in `result`: 0, resident. */
int game_sceSifLoadStartModule(gaddr path, int length, gaddr arguments, gaddr result) {
    /* The caller may not want the answer. */
    if (result != 0) {
        GREF(int, result) = 0;
    }

    return game_sceSifLoadModule(path, length, arguments);
}

/* sceSdRemoteInit (0x01EC5728): connects to the sound hardware's driver. The port mixes the sound itself. */
int game_sceSdRemoteInit(void) {
    return 0;
}

/* sceSdRemote (0x01EC57E8): a command to the sound hardware. The game sets output volumes and effects at
 * its start, which the port's mixer has already. */
int game_sceSdRemote(int wait, ...) {
    (void)wait;
    return 0;
}

/* RAD_IOPStartUp (0x01EAEBB0): starts RAD's driver, which plays Bink's sound and reads ahead. 0 says that
 * it did not start, and the game goes on without the sound of its movies. */
int game_RAD_IOPStartUp(
    unsigned int buffers, int command, unsigned int memory, unsigned int flags
) {
    (void)buffers;
    (void)command;
    (void)memory;
    (void)flags;
    return 0;
}
