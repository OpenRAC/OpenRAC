/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Deadlocked's libpad API, backed by the host's controller ports.
 * The retail reader at 0x0013BA20 copies the padman's packet; the game's
 * reader at 0x00490400 consumes the status/id prefix, active-low buttons,
 * sticks and pressures. libpad2 uses the same payload without that prefix.
 * Configuration completes synchronously. Multitaps are absent. Motors: SetActAlign maps each
 * SetActDirect byte to motor 0 (small, on/off) or 1 (large, speed).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "openrac/game_host.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"

/* Each controller port's libpad state, for ports 0 and 1. `open` is set by PortOpen, `analog` by
 * SetMainMode, `pressure` by SetButtonInfo. */
static struct {
    unsigned char open, analog, pressure;
    unsigned char align[6]; /* each SetActDirect byte's motor, 0xFF none */
} pads[2];

/* The motor an alignment byte names: the small (on/off) one, the large (speed) one, or none. */
enum {
    ACT_SMALL = 0,
    ACT_LARGE = 1,
    ACT_COUNT = 2,
    ACT_NONE = 0xFF
};

/* OPENRAC_TRACE_INPUT: what the game's pad library calls see (the report after the mods, and whether
 * the game put the pad in analog mode: a pad that is not in it reads its sticks as zero). */
static int trace_input(void) {
    static int on = -1;

    /* The environment is read once; any non-empty value turns the trace on. */
    if (on < 0) {
        const char* v = openrac_env_string("OPENRAC_TRACE_INPUT");

        on = v != NULL && v[0] != 0;
    }

    return on;
}

/* True when `port` is 0 or 1, `slot` is 0 and the port was opened. */
static int opened(int port, int slot) {
    return port >= 0 && port < 2 && slot == 0 && pads[port].open;
}

/* True when the port is open and the host has a controller on it. */
static int connected(int port, int slot) {
    uint16_t buttons;
    uint8_t analog[4];

    return opened(port, slot) && openrac_game_pad(port, &buttons, analog);
}

/* Closes every port. Always 1. */
int func_0013B1D0(int mode) { /* scePadInit */
    (void)mode;
    memset(pads, 0, sizeof pads);
    return 1;
}

/* Closes every port. Always 1. */
int func_0013B460(void) { /* scePadEnd */
    memset(pads, 0, sizeof pads);
    return 1;
}

/* Opens slot 0 of port 0 or 1 in digital mode with no motor aligned. 1 when opened, 0 for any
 * other port or slot. */
int func_0013B628(int port, int slot, int work) { /* scePadPortOpen */
    (void)work; /* DMA work storage belongs to the console's driver. */

    /* Only the two ports' first slot exists: there are no multitaps. */
    if (port < 0 || port >= 2 || slot != 0) {
        return 0;
    }

    pads[port].open = 1;
    pads[port].analog = 0;
    pads[port].pressure = 0;
    memset(pads[port].align, ACT_NONE, sizeof pads[port].align);
    return 1;
}

/* Closes an open port and forgets its modes. 1 when it was open, else 0. */
int func_0013B810(int port, int slot) { /* scePadPortClose */

    /* A port that was never opened has nothing to close. */
    if (!opened(port, slot)) {
        return 0;
    }

    memset(&pads[port], 0, sizeof pads[port]);
    return 1;
}

/* Writes the controller's 32-byte packet at guest address `data`: byte 1 the mode id, then the
 * buttons, sticks and pressures as the mode has them, the rest zero. Returns 32, or 0 with nothing
 * written when `data` is 0 or no controller is there. */
int func_0013BA20(int port, int slot, int data) { /* scePadRead */

    /* No buffer or no controller: the game keeps the packet it has. */
    if (data == 0 || !connected(port, slot)) {
        return 0;
    }

    /* The id: 0x41 digital, 0x73 analog, 0x79 analog with pressures (assumed: libpad's ids). */
    unsigned char* out = G((gaddr)data);
    memset(out, 0, 32);
    out[1] = pads[port].analog ? (pads[port].pressure ? 0x79 : 0x73) : 0x41;
    openrac_lib_scePad2Read(port, (gaddr)data + 2u);

    /* Digital mode has no sticks or pressures (bytes 4-19); analog without pressure mode has no
     * pressures (bytes 8-19). */
    if (!pads[port].analog) {
        memset(out + 4, 0, 16);
    } else if (!pads[port].pressure) {
        memset(out + 8, 0, 12);
    }

    /* The trace follows the first controller port only. */
    if (trace_input() && port == 0) {
        static unsigned reads;

        /* One read in a hundred is logged, so the output stays short. */
        if (reads++ % 100 == 0) {
            fprintf(
                stderr,
                "[info] rac4 scePadRead %u port %d: analog mode %d, pressure %d, buttons "
                "0x%02x%02x, "
                "right %u %u, left %u %u\n",
                reads - 1,
                port,
                pads[port].analog,
                pads[port].pressure,
                out[3],
                out[2],
                out[4],
                out[5],
                out[6],
                out[7]
            );
        }
    }

    return 32;
}

/* Returns the port's state: 6 stable, 0 disconnected, 99 for a port not opened. */
int func_0013BA98(int port, int slot) { /* scePadGetState */

    /* An unopened port answers before the controller is looked at. */
    if (!opened(port, slot)) {
        return 99; /* same unopened-port result as the retail library */
    }

    return connected(port, slot) ? 6 : 0; /* stable / disconnected */
}

/* Returns the last request's state: 0 completed while a controller is there, 1 failed. */
int func_0013BBD0(int port, int slot) {   /* scePadGetReqState */
    return connected(port, slot) ? 0 : 1; /* completed / failed */
}

/* Returns the motor count when `actuator` is -1, else 1 for an existing motor and 0 for none.
 * Only an analog controller reports motors. */
int func_0013BC30(int port, int slot, int actuator, int term) { /* scePadInfoAct */

    /* Digital mode reports no motors, as a controller with none. */
    if (!connected(port, slot) || !pads[port].analog) {
        return 0;
    }

    /* -1 asks for the count instead of one motor's details. */
    if (actuator == -1) {
        return ACT_COUNT; /* how many motors */
    }
    /* Term details are unknown for Deadlocked; an existing motor answers 1. */
    (void)term;
    return actuator >= 0 && actuator < ACT_COUNT;
}

/* Answers the mode queries of `info`: the ids 4 (digital) and 7 (analog), the mode-table index,
 * and the table of two modes, which `index` -1 counts and 0 or 1 reads. 0 for anything else or
 * no controller. */
int func_0013BD50(int port, int slot, int info, int index) { /* scePadInfoMode */

    /* No controller, no modes. */
    if (!connected(port, slot)) {
        return 0;
    }

    /* The kind of answer `info` asks for (assumed: libpad's InfoMode terms). */
    switch (info) {
        case 1: /* current id */
        case 2: /* current extended id */
            return pads[port].analog ? 7 : 4;
        case 3: /* current mode-table index */
            return pads[port].analog ? 1 : 0;
        case 4: /* mode count, or entry */
            return index == -1 ? 2 : index == 0 ? 4 : index == 1 ? 7 : 0;
        default:
            return 0;
    }
}

/* Sets digital (`mode` 0) or analog (1) mode; digital also ends pressure mode. 1 when set, 0 for
 * another mode or no controller. The lock is not kept. */
int func_0013BE88(int port, int slot, int mode, int lock) { /* scePadSetMainMode */
    (void)lock;

    /* Only the two modes of the table exist. */
    if (!connected(port, slot) || (mode != 0 && mode != 1)) {
        /* A refused mode change is logged when the input trace is on. */
        if (trace_input()) {
            fprintf(
                stderr,
                "[info] rac4 scePadSetMainMode port %d: mode %d refused (connected %d)\n",
                port,
                mode,
                connected(port, slot)
            );
        }

        return 0;
    }

    pads[port].analog = (unsigned char)mode;

    /* Pressures need analog mode. */
    if (!mode) {
        pads[port].pressure = 0;
    }

    /* An accepted mode change is logged when the input trace is on. */
    if (trace_input()) {
        fprintf(stderr, "[info] rac4 scePadSetMainMode port %d: mode %d\n", port, mode);
    }

    return 1;
}

/* Drives the motors from the six bytes at guest address `values`, through the port's alignment.
 * 1 when sent, 0 when `values` is 0 or no controller is there. */
int func_0013BF40(int port, int slot, int values) { /* scePadSetActDirect */

    /* No values or no controller: the motors stay as they are. */
    if (values == 0 || !connected(port, slot)) {
        return 0;
    }

    const unsigned char* data = G((gaddr)values);
    int small = 0, large = 0;

    /* Each of the six bytes goes to the motor its alignment names; a later byte wins. */
    for (int i = 0; i < 6; i++) {
        /* The small motor is on or off; the large one takes the byte as its speed. */
        if (pads[port].align[i] == ACT_SMALL) {
            small = data[i] != 0;
        } else if (pads[port].align[i] == ACT_LARGE) {
            large = data[i];
        }
    }

    openrac_game_set_motors(port, small, large);
    return 1;
}

/* Copies the six alignment bytes at guest address `alignment`. 1 when copied, 0 when it is 0 or
 * no controller is there. */
int func_0013C008(int port, int slot, int alignment) { /* scePadSetActAlign */

    /* No table or no controller: the alignment stays as it is. */
    if (alignment == 0 || !connected(port, slot)) {
        return 0;
    }

    memcpy(pads[port].align, G((gaddr)alignment), sizeof pads[port].align);
    return 1;
}

/* Turns pressure mode on for any nonzero `mask`, off for 0. 1 when set, 0 in digital mode or with
 * no controller. */
int func_0013C0E0(int port, int slot, int mask) { /* scePadSetButtonInfo */

    /* Pressures need analog mode and a controller. */
    if (!connected(port, slot) || !pads[port].analog) {
        return 0;
    }

    pads[port].pressure = mask != 0;
    return 1;
}

/* True when the controller is there and analog, so it can send pressures. */
int func_0013C190(int port, int slot) { /* scePadInfoPressMode */
    return connected(port, slot) && pads[port].analog;
}

/* Turns pressure mode on for all twelve pressure buttons (mask 0xFFF). */
int func_0013C210(int port, int slot) { /* scePadEnterPressMode */
    return func_0013C0E0(port, slot, 0xFFF);
}

/* Returns the padman module's version, 0x0400 (assumed: the retail module's). */
int func_0013C280(void) { /* scePadGetModVersion */
    return 0x0400;
}
