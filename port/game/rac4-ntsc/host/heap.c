/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * NTSC-U's newlib program break, without the console's interrupt masking.
 * Startup 0x001576B0..0x001576C4 configures SetupHeap(0x01F38000, 0xC6500).
 * sbrk's binary identification was checked against libkernl.a/glue.o.
 */
#include <stdint.h>

#include "openrac/guest.h"

/* The end of the heap: SetupHeap's start plus its size, from the startup above. */
#define RAC4_HEAP_END (0x01F38000u + 0x000C6500u)

/* The word that holds the current program break (assumed). */
static const gaddr kProgramBreak = 0x0016468Cu;

/* Returns the heap's end, the program break's limit. */
gaddr func_00126B80(void) {
    return RAC4_HEAP_END;
}

/* Moves the program break by `increment` bytes, as newlib's sbrk does. Returns the old break, or
 * all ones with errno set to ENOMEM when the new break would pass the heap's end. It does not
 * check a negative `increment` against the heap's start. */
gaddr func_00127298(int increment) {
    const uint32_t previous = GREF(uint32_t, kProgramBreak);
    const uint32_t next = previous + (uint32_t)increment;

    /* A break past the heap's end fails, as the retail sbrk does (assumed). */
    if (next > RAC4_HEAP_END) {
        /* 0x00163E74 points at newlib's reent record, whose first word is errno (assumed). */
        const gaddr reent = GREF(gaddr, 0x00163E74u);

        GREF(int, reent) = 12; /* The game's ENOMEM. */
        return UINT32_MAX;
    }

    GREF(uint32_t, kProgramBreak) = next;

    return previous;
}
