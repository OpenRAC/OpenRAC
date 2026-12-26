/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The kernel library's calls that Size Matters (NTSC-U) makes and the shared replacements
 * (common/lib/kernel.c) do not have. The retail routines are system code (COP0, system calls, the
 * EE's timer registers), which the port does not run. */
#include <stdint.h>

#include "game_protos.h"
#include "openrac/guest.h"
#include "threads.h"

/* newlib's program break (retail 0x01ED1330 keeps it here), and the end of the heap: the entry gives
 * SetupHeap 0x01FF0000 and 0x8000 bytes. */
#define RAC5_PROGRAM_BREAK 0x01EFEF44u
#define RAC5_HEAP_END (0x01FF0000u + 0x8000u)

/* customGsSyncPath (0x01E847A0): the game's own sceGsSyncPath with a time limit. It returns 0 when
 * the DMA channels, the VIFs, the VU and the GIF are idle, which they always are in the port. */
int game_customGsSyncPath__FiUs(int mode, unsigned short timeout) {
    (void)mode;
    (void)timeout;
    return 0;
}

/* The modules' copies of it: the menu's and the levels'. */
int func_L00_00F9E2C8(int mode, unsigned short timeout) {
    return game_customGsSyncPath__FiUs(mode, timeout);
}

int func_L01_00DEC3A8(int mode, unsigned short timeout) {
    return game_customGsSyncPath__FiUs(mode, timeout);
}

/* The modules' wait for the end of the drawing (LEVEL_01 + 0xA0FD0): retail polls the graphics chip's
 * FINISH event. Nothing is in flight here. */
void func_L01_00DEC350(void) {}

/* sbrk (0x01ED1330): moves the program break by `increment` bytes. Returns the old break, or all ones
 * with errno set when the new one would pass the heap's end. */
gaddr game_sbrk(int increment) {
    const uint32_t previous = GREF(uint32_t, RAC5_PROGRAM_BREAK);
    const uint32_t next = previous + (uint32_t)increment;

    /* A break past the heap's end fails. */
    if (next > RAC5_HEAP_END) {
        GREF(int, game___errno()) = 12; /* The game's ENOMEM. */
        return UINT32_MAX;
    }

    GREF(uint32_t, RAC5_PROGRAM_BREAK) = next;

    return previous;
}

/* GetTimerSystemTime (0x01ED9A30): the time since the start in ticks of the bus clock, 147.456 MHz.
 * Retail reads timer 2 and counts its overflows in an interrupt handler. Here it is the scheduler's clock
 * (threads.c), as the levels measure each picture with it and leave the vertical blank out below 29 a
 * second. Each call adds a microsecond, so a loop that waits for a time without giving way ends. */
unsigned long long game_GetTimerSystemTime(void) {
    static uint64_t calls;

    calls++;

    return (rac5_threads_clock() + calls) * 147456u / 1000u;
}

/* iGetTimerSystemTime (0x01ED99E0): the same call for interrupt handlers. */
unsigned long long game_iGetTimerSystemTime(void) {
    return game_GetTimerSystemTime();
}
