/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's kernel entry points the generated binding cannot take (libraries.tsv):
 * sceOpen is declared variadic, as rac2's (rac2/host/io.c), and three hand-written routines read
 * or write COP0 and kernel memory, which the port does not have. */
#include "game_protos.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"
#include "rac3_version.h"

/* sceOpen (0x00123430, libkernl's fileio client): the mode is its only optional argument; the
 * shared replacement answers it. */
int func_00123430(gaddr path, int flags, ...) {
    return openrac_lib_sceOpen(path, flags);
}

/* 0x0011F860: 1 when Status.IE is clear, so that a thread call made with interrupts off returns
 * -1 (0x0011FD40). The port runs the game's code with interrupts on, never from an interrupt. */
int func_0011F860(void) {
    return 0;
}

/* 0x0011F4F0: newlib's sbrk, which malloc grows the heap with (through _sbrk_r, 0x0011B0A0). It
 * moves the heap's end (0x0013DBEC) with interrupts off: COP0's Status read (mfc0) and di until
 * it reads clear, ei after. The port has no interrupts to turn off, so this is the rest: the end
 * moves by the increment and the old end is returned, unless the new one would pass EndOfHeap,
 * which sets errno (the first word of the reentrancy structure 0x00118660 returns) to ENOMEM (12)
 * and returns -1. */
int func_0011F4F0(int increment) {
    const gaddr end = GREF(uint32_t, RAC3_ADDR(0x0013DBECu));
    const gaddr next = end + (uint32_t)increment;

    /* The heap may not grow past EndOfHeap, so sbrk fails with ENOMEM there (seen in game code:
     * func_0011F4F0). */
    if (openrac_lib_EndOfHeap() < next) {
        GREF(int32_t, (gaddr)func_00118660()) = 12;
        return -1;
    }

    GREF(uint32_t, RAC3_ADDR(0x0013DBECu)) = next;

    return (int)end;
}

/* 0x00125090: a store made in kernel mode (interrupts off, EXL set, `sw a1, 0(a0)`, eret). The
 * timer setters (0x00125100, 0x00125110, 0x00125120) write T0's COUNT, MODE and COMP through it at
 * 0xB0001000, the registers' kernel segment address; the port keeps them at their physical one. */
void func_00125090(unsigned int address, int value) {
    GREF(uint32_t, address & 0x1FFFFFFFu) = (uint32_t)value;
}
