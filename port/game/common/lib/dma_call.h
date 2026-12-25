/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The fixed packets a game's display list calls (a DMA ref tag) to clear the picture. The window
 * draws no packet: the call is found where the list has got to, and a clear is recorded there.
 * Shared by rac1/host and rac2/host.
 */
#pragma once

#include <stdint.h>

#include "openrac/frame.h"
#include "openrac/guest.h"

/* The packet that clears the draw buffer to the background colour, the same in both games. */
enum {
    OPENRAC_CLEAR_QUADWORDS = 0x15,  /* TEST, PRIM and RGBAQ, then 16 sprites at depth 0 */
    OPENRAC_CLEAR_COLOUR_WORD = 0x38 /* where the RGBAQ word is in the packet, in bytes */
};

/* The address of the DMA ref tag right before the list cursor `end` that calls a packet of
 * `quadwords`, or 0 for any other end of the list. */
static inline gaddr openrac_dma_call(gaddr end, uint32_t quadwords) {
    enum {
        DMA_REF = 0x30000000,   /* a DMA tag that sends data from elsewhere in memory */
        VIF_DIRECT = 0x50000000 /* the VIF code that hands it to the GS, with the same count */
    };

    const gaddr after = openrac_frame_ram_cursor(end);

    /* A cursor outside the game's memory follows no tag. */
    if (after == UINT32_MAX || after < 16u) {
        return 0;
    }

    const gaddr tag = after - 16u;

    const int calls = GREF(uint32_t, tag) == (DMA_REF | quadwords)
                      && GREF(uint32_t, tag + 12u) == (VIF_DIRECT | quadwords);

    return calls ? tag : 0;
}

/* The call of the clear packet the display list ends with, whose cursor is `end`: recorded as a
 * clear of the whole target where the call is. Nothing for any other packet. */
static inline void openrac_record_clear_call(gaddr end) {
    const gaddr tag = openrac_dma_call(end, OPENRAC_CLEAR_QUADWORDS);

    /* Not the clear packet's call. */
    if (tag == 0) {
        return;
    }

    const uint32_t rgba = GREF(uint32_t, GREF(gaddr, tag + 4u) + OPENRAC_CLEAR_COLOUR_WORD);

    openrac_frame_anchor(tag);
    openrac_frame_clear(rgba, OPENRAC_CLEAR_COLOUR | OPENRAC_CLEAR_DEPTH);
}
