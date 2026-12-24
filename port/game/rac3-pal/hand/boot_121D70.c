/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Hand-written assembly of the boot program's core (ASM_FUNC in src/boot_elf/core/121D70.c), in C.
 * func_00121DF0 takes a received command packet, copies it to the stack and calls the handler that
 * its command number names. func_00121F38 writes a range of the data cache back to memory, one 64-byte line at a time. The
 * port has no data cache, so nothing changes. handdiff.py checks each against hostgen's translation
 * of the retail routine. */
#include "common.h"

typedef struct {
    void (*function)(void *, u32);
    u32 argument;
    u32 gp; /* the handler's global pointer, which the port's C does not use */
} Handler;

typedef struct {
    u8 *packet;
    u32 unused04;
    u32 unused08;
    Handler *system; /* commands with the top bit set */
    s32 systemCount;
    Handler *user;
    s32 userCount;
} CommandState;

extern CommandState D_00153158;
extern void func_0011F210(void);

/* Dispatches the packet waiting in the receive buffer, if its length byte is not 0. */
void func_00121DF0(void) {
    u32 copy[64];
    u8 *packet = D_00153158.packet;
    s32 length = packet[0];
    s32 quads;
    u32 from;
    u32 *to;
    s32 command;
    s32 index;

    if (length == 0) {
        return;
    }
    quads = (length + 15) >> 4;
    packet[0] = 0;
    from = (u32)packet;
    to = copy;
    while (quads > 0) {
        u64 lo = ((u64 *)(from & ~15))[0];
        u64 hi = ((u64 *)(from & ~15))[1];

        ((u64 *)to)[0] = lo;
        ((u64 *)to)[1] = hi;
        quads--;
        from += 16;
        to += 4;
    }
    func_0011F210();

    command = (s32)copy[2];
    if (command < 0) {
        index = command & 0x7FFFFFFF;
        if (index < D_00153158.systemCount && D_00153158.system[index].function != 0) {
            D_00153158.system[index].function(copy, D_00153158.system[index].argument);
        }
    } else {
        index = command;
        if (index < D_00153158.userCount && D_00153158.user[index].function != 0) {
            D_00153158.user[index].function(copy, D_00153158.user[index].argument);
        }
    }
}

/* Writes back the cache lines of `size` bytes at `address`: no work on the host. */
void func_00121F38(void *address, s32 size) {
}
