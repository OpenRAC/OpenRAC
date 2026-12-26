/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Size Matters' pad library (NTSC-U): the older libpad, which only the level modules call. The console's
 * second processor reads the controllers and libpad copies its packet; here the packet is made from the
 * host's pad (common/lib/pad_report.h). Every request is done at once. Multitaps are absent.
 *
 * The modules read from the packet: byte 1, the kind of controller; bytes 2 and 3, the buttons, a clear
 * bit for a held one; bytes 4 to 7, the sticks (FRONTEND + 0x4EC8). */
#include <stdint.h>
#include <string.h>

#include "game/common/lib/pad_report.h"
#include "game_protos.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

/* What scePadGetState answers. */
enum {
    PAD_ABSENT = 0,
    PAD_STABLE = 6,
    PAD_CLOSED = 99
};

/* The packet's size, and the kinds of controller in its second byte. */
#define PACKET_BYTES 32
#define KIND_DIGITAL 0x41
#define KIND_ANALOG 0x73

/* The motor an alignment byte names. */
enum {
    MOTOR_SMALL = 0,
    MOTOR_LARGE = 1,
    MOTOR_NONE = 0xFF
};

/* A controller port. */
static struct {
    int open;
    int analog;       /* set by scePadSetMainMode */
    uint8_t motor[6]; /* the motor of each byte of scePadSetActDirect */
} ports[2];

/* Whether the port was opened. */
static int opened(int port, int slot) {
    return port >= 0 && port < 2 && slot == 0 && ports[port].open;
}

/* Whether the port was opened and the host has a pad for it. */
static int connected(int port, int slot) {
    uint16_t buttons;
    uint8_t sticks[4];

    return opened(port, slot) && openrac_game_pad(port, &buttons, sticks);
}

/* scePadInit: always works. */
int game_scePadInit(int mode) {
    (void)mode;
    memset(ports, 0, sizeof ports);

    return 1;
}

/* scePadEnd */
int game_scePadEnd(void) {
    memset(ports, 0, sizeof ports);

    return 1;
}

/* scePadPortOpen: 1 for the first place of the two ports. `work` is the console's packet memory. */
int game_scePadPortOpen(int port, int slot, gaddr work) {
    (void)work;

    /* No multitap, and no port twice. */
    if (port < 0 || port >= 2 || slot != 0 || ports[port].open) {
        return 0;
    }

    ports[port].open = 1;
    ports[port].analog = 0;
    memset(ports[port].motor, MOTOR_NONE, sizeof ports[port].motor);

    return 1;
}

/* scePadPortClose */
int game_scePadPortClose(int port, int slot) {
    /* Only an open one. */
    if (!opened(port, slot)) {
        return 0;
    }

    ports[port].open = 0;

    return 1;
}

/* scePadGetState */
int game_scePadGetState(int port, int slot) {
    /* A closed port answers before the controller is looked at. */
    if (!opened(port, slot)) {
        return PAD_CLOSED;
    }

    return connected(port, slot) ? PAD_STABLE : PAD_ABSENT;
}

/* scePadRead: the packet into `data`. Its size, or 0 with nothing written. */
int game_scePadRead(int port, int slot, gaddr data) {
    /* Nothing to read. */
    if (!connected(port, slot)) {
        return 0;
    }

    uint8_t report[OPENRAC_PAD_REPORT];
    uint8_t packet[PACKET_BYTES] = {0};

    openrac_pad_report(port, report);
    packet[1] = ports[port].analog ? KIND_ANALOG : KIND_DIGITAL;
    /* The two bytes of buttons, and in the analog mode the four of the sticks. */
    memcpy(packet + 2, report, ports[port].analog ? 6 : 2);
    memcpy(G(data), packet, sizeof packet);

    return PACKET_BYTES;
}

/* scePadSetMainMode: digital (0) or analog (1). `lock` keeps the player from changing it. */
int game_scePadSetMainMode(int port, int slot, int mode, int lock) {
    (void)lock;

    /* No controller to ask. */
    if (!connected(port, slot)) {
        return 0;
    }

    ports[port].analog = mode == 1;

    return 1;
}

/* scePadSetActAlign: six bytes at `data` name the motor of each byte that scePadSetActDirect sends. */
int game_scePadSetActAlign(int port, int slot, gaddr data) {
    /* No controller to ask. */
    if (!connected(port, slot)) {
        return 0;
    }

    memcpy(ports[port].motor, G(data), sizeof ports[port].motor);

    return 1;
}

/* scePadSetActDirect: six bytes at `data` for the motors. */
int game_scePadSetActDirect(int port, int slot, gaddr data) {
    /* No controller to shake. */
    if (!connected(port, slot)) {
        return 0;
    }

    const uint8_t* bytes = (const uint8_t*)G(data);
    int small = 0, large = 0;

    for (int i = 0; i < 6; i++) {
        /* The small motor is on or off; the large one has a speed. */
        if (ports[port].motor[i] == MOTOR_SMALL) {
            small = bytes[i] != 0;
        } else if (ports[port].motor[i] == MOTOR_LARGE) {
            large = bytes[i];
        }
    }

    openrac_game_set_motors(port, small, large);

    return 1;
}
