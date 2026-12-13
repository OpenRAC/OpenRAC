/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Native boundary for Deadlocked's VIF0 DMA-chain submission.
 * Identified from the retail routine's channel-0 CHCR/QWC/TADR accesses.
 * It caches the unmasked chain address and waits for synchronous completion.
 */
#include <stdint.h>
#include <string.h>

#include "openrac/frame.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"

/* The DMA wait mask func_004E7830 spins on; bit 0 is the VIF0 send (seen in game code:
 * func_004E7830). */
static const gaddr kWaitMask = 0x002206E8u;

/* The last chain func_004E7450 sent (assumed). */
static const gaddr kLastChain = 0x002206ECu;

/* Clears bit 0 of the game's DMA wait mask: the VIF0 send is done. */
static void retire_vif0_wait(void) {
    uint32_t pending = 0;

    memcpy(&pending, G(kWaitMask), sizeof pending);
    pending &= ~1u;
    memcpy(G(kWaitMask), &pending, sizeof pending);
}

/* Sends the VIF0 chain at `address` to the native renderer and retires its wait. The same chain
 * again, right after it was sent, is not sent twice: the call then returns the chain's address
 * instead of 0. */
int func_004E7450(int address) {
    /* True once a chain went out, so the word at 0x002206EC holds a real one. */
    static int submitted_to_native_renderer;
    const uint32_t chain = (uint32_t)address;
    uint32_t previous;

    memcpy(&previous, G(kLastChain), sizeof previous);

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
    retire_vif0_wait();
    memcpy(G(kLastChain), &chain, sizeof chain);
    submitted_to_native_renderer = 1;

    return 0;
}

/* Deadlocked submits its title-frame VIF0 work before this VIF1 chain, then
 * waits on bit 0 of 0x2206E8. Native sends are synchronous; after the retail
 * VIF1 interrupt handler has run, retire the paired VIF0 wait as well. */
int func_00139DA0(gaddr channel, gaddr chain) {
    openrac_lib_sceDmaSend(channel, chain);

    /* Only a send on channel 1 (VIF1, registers at 0x10009000) has a VIF0 wait paired with it. */
    if (channel == 0x10009000u) {
        /* Deadlocked double-buffers its display list (0x00221E18[0..1]; BeginDisplayList flips
         * to the other buffer for the next frame). Close the just-sent list's recording into
         * m_kept and retire any stale recording owned by the next buffer so residual-only frames
         * (such as the loading screen after the main menu) never replay the previous mode's
         * picture commands. */
        const gaddr sent = openrac_guest_ram_address(chain);
        const gaddr buf0 = openrac_guest_ram_address(GREF(gaddr, 0x00221E18u));
        const gaddr buf1 = openrac_guest_ram_address(GREF(gaddr, 0x00221E1Cu));

        /* The list just sent was buffer 0: buffer 1 records next; a missing or shared second
         * buffer has nothing to retire. */
        if (sent == buf0 && buf1 != 0 && buf1 != buf0) {
            openrac_frame_list_begin(buf1);
        } else if (sent == buf1 && buf0 != 0 && buf0 != buf1) {
            openrac_frame_list_begin(buf0);
        }

        retire_vif0_wait();
    }

    return 0;
}
