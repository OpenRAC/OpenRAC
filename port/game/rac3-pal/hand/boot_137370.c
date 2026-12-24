/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The movie player's DMA interrupt handler, in C: hand-written assembly in the decompilation. The
 * player (func_00136D50) sends a picture's macroblocks to the image processing unit, which takes at
 * most 0xFFFF quadwords at a time: each time the channel ends, the handler starts the next part. */
#include "common.h"

/* What is left to send. */
typedef struct {
    u32 count; /* quadwords */
    u32 address;
} Rest;

#define DMA_STATUS (*(volatile u32 *)0x1000E010)
#define TO_IPU_CONTROL (*(volatile u32 *)0x1000B400)
#define TO_IPU_ADDRESS (*(volatile u32 *)0x1000B410)
#define TO_IPU_COUNT (*(volatile u32 *)0x1000B420)

#define CHANNEL_4 0x10
#define START_FROM_MEMORY 0x101
#define LONGEST 0xFFFF

/* Returns 1 when all has been sent. (`sync` and `ei` have no C: the port has no such interrupt.) */
s32 func_00137370(s32 channel, Rest *rest) {
    DMA_STATUS = CHANNEL_4;
    if (rest->count == 0) {
        return 1;
    }
    TO_IPU_ADDRESS = rest->address;
    if (rest->count > LONGEST) {
        TO_IPU_COUNT = LONGEST;
        TO_IPU_CONTROL = START_FROM_MEMORY;
        rest->address = (rest->address + LONGEST * 16) & 0x0FFFFFFF;
        rest->count -= LONGEST;
    } else {
        TO_IPU_COUNT = rest->count;
        TO_IPU_CONTROL = START_FROM_MEMORY;
        rest->count = 0;
    }
    return 0;
}
