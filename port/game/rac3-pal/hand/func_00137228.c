/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* libmpeg's channel 3 (IPU out) interrupt handler (ASM_FUNC in src/boot_elf/core/kernel/do_csc2.c), in C:
 * written from what the hand-written routine's instructions do and in their order; handdiff.py
 * checks it against hostgen's translation of the retail routine. It is Going Commando's handler
 * (port/game/rac2-pal/hand/mpeg_csc.c, func_0012E238) with an `ei` before each return, which the
 * port, taking no interrupts, has nothing for (and the `sync`s neither). The port plays movies with
 * its own player (host/movie.c), so nothing runs it in play.
 *
 * _doCSC2's handler: counts the finished chunk, and while the IPU is idle starts the next
 * 0x3FF-macroblock chunk (or the last, shorter one) of the colour conversion. rec: chunks done, a
 * busy flag, macroblocks left, the next destination, the number of chunks; volatile: the thread that
 * started the transfer waits on it. */
#include "common.h"

#define MPEG_HW(addr) (*(volatile u32 *)(addr))

void func_00137228(s32 channel, volatile s32 *rec) {
    MPEG_HW(0x1000E010) = 8;
    rec[0] = rec[0] + 1;
    if (MPEG_HW(0x1000B020) != 0 || (MPEG_HW(0x1000B000) & 0x100) != 0) {
        rec[1] = 1;
        return;
    }
    if (rec[0] < rec[4] - 1) {
        MPEG_HW(0x1000B010) = rec[3];
        MPEG_HW(0x1000B020) = 0xFFC0;
        MPEG_HW(0x1000B000) = 0x100;
        MPEG_HW(0x10002000) = 0x700003FF;
        rec[3] = (rec[3] + 0xFFC00) & 0x0FFFFFFF;
    } else if (rec[0] == rec[4] - 1) {
        s32 done = rec[0];
        s32 left = rec[2];
        s32 next = rec[3];
        rec[2] = left - (done * 0x3FF);
        MPEG_HW(0x1000B010) = next;
        MPEG_HW(0x1000B020) = rec[2] << 6;
        MPEG_HW(0x1000B000) = 0x100;
        MPEG_HW(0x10002000) = rec[2] | 0x70000000;
    }
}
