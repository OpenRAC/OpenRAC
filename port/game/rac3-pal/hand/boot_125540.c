/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's timer read and timed calls of the boot program, in C: hand-written assembly in the
 * decompilation (ASM_FUNC in src/boot_elf/core/125540.c). The functions were written from what the
 * routines' instructions do; handdiff.py checks them against hostgen's translation of the retail
 * routines. */
#include "common.h"

/* Timer 2's count and mode registers. */
#define T2_COUNT (*(volatile u32 *)0x10001000)
#define T2_MODE (*(volatile u32 *)0x10001010)

extern u64 D_0013F288; /* how many times timer 2 has overflowed */
extern s32 D_0013F298; /* how many entries are free */
extern u32 D_0013F29C; /* the first free entry */
extern u32 D_0013F2A0; /* the first timed entry */
extern s32 D_0013F2A4; /* the id of the entry being called, -1 outside */

extern void func_00125110(s32 mode);
extern void func_00125328(u64 now);
extern void func_001254B8(u8 *entry);
extern u8 *func_00125540(u8 *entry);

typedef s32 (*Timed)(s32 id, u64 ticks, u64 late, s32 arg, s32 context);

/* The same time in ticks, but shifting by 4 per step of the divider; an overflow that is flagged is
 * counted and its flag written back. */
static u64 tick(void) {
    u32 count = T2_COUNT;
    u32 mode = T2_MODE;

    if (mode & 0x800) {
        D_0013F288 = D_0013F288 + 1;
        func_00125110(mode & 0xFFFFFBFF);
        count = T2_COUNT;
    }
    return ((D_0013F288 << 16) | (u64)(s64)(s32)count) << ((mode & 3) << 2);
}

/* Calls every timed entry that is due and keeps, moves on or frees it by what the call returns. Then
 * sets the next timer interrupt. */
s32 func_00125578(s32 unused0, s32 unused1, s32 context) {
    if (T2_MODE & 0x400) {
        u8 *entry = (u8 *)D_0013F2A0;

        while (entry != 0) {
            u32 count = T2_COUNT;
            u32 mode = T2_MODE;
            u64 deadline = *(u64 *)(entry + 32) + *(u64 *)(entry + 16) - *(u64 *)(entry + 24);
            u64 now;
            u64 late;
            u8 *next;
            s32 again;

            if (mode & 0x800) {
                D_0013F288 = D_0013F288 + 1;
                func_00125110(mode & 0xFFFFFBFF);
                count = T2_COUNT;
            }
            now = ((D_0013F288 << 16) | (u64)(s64)(s32)count) << ((mode & 3) << 2);
            if (now < deadline) {
                break;
            }
            next = func_00125540(entry);
            late = *(u64 *)(entry + 24);
            D_0013F2A4 = ((u32)entry << 4) | *(s32 *)(entry + 8);
            late = now + late - *(u64 *)(entry + 16);
            again = (*(Timed *)(entry + 40))(((u32)entry << 4) | *(s32 *)(entry + 8),
                                             *(u64 *)(entry + 32), late, *(s32 *)(entry + 48),
                                             context);
            if (again == 0) {
                *(s32 *)(entry + 12) &= 0xFFFFFFFD;
            } else if (again == -1) {
                u32 free_head;
                s32 free_count;

                *(s32 *)(entry + 8) = 0;
                *(s32 *)(entry + 12) = 0;
                free_head = D_0013F29C;
                free_count = D_0013F298;
                *(u32 *)entry = free_head;
                free_count--;
                D_0013F29C = (u32)entry;
                D_0013F298 = free_count;
            } else {
                u64 ticks = *(u64 *)(entry + 32);
                u64 step = (u64)(s64)again;

                if (!(0x3998 < step)) {
                    step = 0x3999;
                }
                *(u64 *)(entry + 32) = ticks + step;
                func_001254B8(entry);
            }
            entry = next;
        }
    }
    D_0013F2A4 = -1;
    func_00125328(tick());
    tick();
    return 0;
}

/* Returns the time in bus clock ticks: the overflow count above timer 2's 16 bits, shifted by the
 * timer's clock divider. An overflow that is flagged but not yet counted is added here. */
u64 func_00125820(void) {
    u64 count = T2_COUNT;
    u32 mode = T2_MODE;
    u64 high = D_0013F288;
    s32 clock;
    s32 shift;

    if (mode & 0x800) {
        count = T2_COUNT;
        high = high + 1;
    }
    clock = mode & 3;
    shift = clock != 0 ? 2 << clock : 0;
    return (count | (high << 16)) << shift;
}
