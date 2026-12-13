/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Native boundary for Deadlocked's VIF0 DMA-chain submission.
 * Identified from the retail routine's channel-0 CHCR/QWC/TADR accesses.
 * It caches the unmasked chain address and waits for synchronous completion.
 */
#include <stdint.h>
#include <string.h>

#include "openrac/game_host.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"

void rac4_vu0_set_vif0_block(uint32_t ee_block_addr); /* vu0_blocks2.c */
void rac4_program_probe(void);                        /* program.c */

/* The DMA wait mask func_004E7830 spins on (bit 0 is the VIF0 send, bits 0-4 a VIF1 chain's tags):
 * the front end's (main.elf) at 0x002206E8, a level's where level 0's copy keeps it (0x0021FFDC),
 * paired with the loaded level (seen in game code: func_004E7830). */
static gaddr wait_mask(void) {
    return openrac_game_loaded_overlay() == OPENRAC_OVERLAY_EXE ? 0x002206E8u
                                                                : OPENRAC_LDATA(0, 0x0021FFDCu);
}

/* The last chain func_004E7450 sent: the front end's at 0x002206EC, a level's at level 0's
 * 0x0021FFE0 (assumed). */
static gaddr last_chain(void) {
    return openrac_game_loaded_overlay() == OPENRAC_OVERLAY_EXE ? 0x002206ECu
                                                                : OPENRAC_LDATA(0, 0x0021FFE0u);
}

/* The two display-list buffers the game builds in turn: the front end's at 0x00221E18, a level's
 * at level 0's 0x00222ED8. */
static gaddr list_buffers(void) {
    return openrac_game_loaded_overlay() == OPENRAC_OVERLAY_EXE ? 0x00221E18u
                                                                : OPENRAC_LDATA(0, 0x00222ED8u);
}

/* Clears `bits` of the game's DMA wait mask: those sends are done. */
static void retire_waits(uint32_t bits) {
    uint32_t pending = 0;

    memcpy(&pending, G(wait_mask()), sizeof pending);
    pending &= ~bits;
    memcpy(G(wait_mask()), &pending, sizeof pending);
}

/* Sends the VIF0 chain at `address` to the native renderer and retires its wait. The same chain
 * again, right after it was sent, is not sent twice: the call then returns the chain's address
 * instead of 0. */
int func_004E7450(int address) {
    /* True once a chain went out, so the last chain's word holds a real one. */
    static int submitted_to_native_renderer;
    const uint32_t chain = (uint32_t)address;
    uint32_t previous;

    rac4_vu0_set_vif0_block(chain & 0x0FFFFFFFu);
    memcpy(&previous, G(last_chain()), sizeof previous);

    /* A chain the native renderer already has goes out once (assumed). */
    if (submitted_to_native_renderer && chain == previous) {
        return (int)previous;
    }

    /* 0x10008000 is channel 0's (VIF0) register block; the mask drops the address's segment bits
     * (assumed). */
    openrac_lib_sceDmaSend(0x10008000u, chain & 0x0FFFFFFFu);
    /* The retail VIF0 path has no game-registered DMAC callback. Its native
     * renderer hand-off is synchronous, so retire the corresponding bit in
     * Deadlocked's DMA wait mask here. */
    retire_waits(1u);
    memcpy(G(last_chain()), &chain, sizeof chain);
    submitted_to_native_renderer = 1;

    return 0;
}

/* The levels' copy of func_004E7450 (catalogue row "main", level 0's place first): the same
 * hand-off. Retail polls VIF0's CHCR.STR, which nothing clears in the port. */
int func_L00_00678CD0(int address) {
    return func_004E7450(address);
}

/* Tells the frame recorder which of the two display-list buffers the game builds next, the one
 * `chain` (just sent) is not. */
static void note_next_list(gaddr chain) {
    const gaddr buffers = list_buffers();

    /* No buffer table yet (before the game set up its display lists), or one whose two words
     * would lie past the 32 MB of EE memory: nothing to tell the recorder. */
    if (buffers == 0 || buffers + 8u > 0x02000000u) {
        return;
    }

    const gaddr b0 = GREF(gaddr, buffers);
    const gaddr b1 = GREF(gaddr, buffers + 4u);
    const gaddr next = chain == b0 ? b1 : b0;

    /* A buffer that is not set, or not in EE memory, is not a list the recorder can start on. */
    if (next != 0 && next < 0x02000000u) {
        openrac_frame_list_begin(next);
    }
}

/* Deadlocked submits its title-frame VIF0 work before this VIF1 chain, then
 * waits on bit 0 of 0x2206E8. Native sends are synchronous; after the retail
 * VIF1 interrupt handler has run, retire the paired VIF0 wait as well. */
int func_00139DA0(gaddr channel, gaddr chain) {
    /* A send on channel 0 (VIF0) carries the VU0 blocks too. */
    if (channel == 0x10008000u) {
        rac4_vu0_set_vif0_block(chain & 0x0FFFFFFFu);
    }

    openrac_lib_sceDmaSend(channel, chain);

    /* Only a send on channel 1 (VIF1, registers at 0x10009000) is a frame's display list. */
    if (channel == 0x10009000u) {
        rac4_program_probe();
        note_next_list(chain);
        /* func_004E7708 sets bits 0-4 of the wait mask for the chain it sends; the retail VIF1
         * handler (func_004E8168) clears them as the chain's IRQ tags arrive (0x201..0x208 one
         * bit each, 0x200 all five), reading VIF1's CHCR and TADR, which the port does not keep.
         * The native send is whole and synchronous: every tag has arrived, so retire all five.
         * Without this the level loader's func_004F3898 waits on bits 0x2/0xC for ever. */
        retire_waits(0x1Fu);
    }

    return 0;
}
