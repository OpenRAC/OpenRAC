/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's movie picture flip of frontbin (the front end's program), in C: hand-written
 * assembly in the decompilation, the same routine as the boot program's func_003B1118. Once per
 * field it shows the next decoded frame: a whole progressive one, or an interlaced one's two fields. */
#include "common.h"

/* The GS control and status register; bit 13 tells which field is on screen. */
#define GS_CSR (*(volatile u64*)0x12001000)

/* The uncached view of a packet's address. */
#define UNCACHED(address) (((u32)(address) & 0x0FFFFFFF) | 0x20000000)

typedef struct {
    s32 state; /* 2: two fields to show, 1: the second is left, 0: shown */
} Frame;

extern s32 D_001D5520; /* progressive scan */
extern u32 D_001DA088;
extern u32 D_001DA0C0; /* the first picture's packet */
extern u32 D_001DA0C4; /* the second picture's packet */
extern s32 D_001DA0CC; /* pictures shown */
extern s32 D_001DA0D0; /* playing */
extern s32 D_001DA0D4; /* fields counted */
extern s32 D_001DA0D8; /* a frame has been used up */
extern s32 D_001DA0DC; /* the field to fill */
extern volatile s32 D_001DA0E0;

extern s32 func_0012D650(u32 channel);
extern s32 func_0012A9F0(s32 mode, u16 arg);
extern Frame* func_003B2D40(u32 queue);
extern void func_003A1028(u32 packet);
extern void func_0012D938(u32 channel, u32 data);

void func_003B0D60(void) {
    u32 channel = func_0012D650(2);
    Frame* frame;

    if (D_001D5520 != 0) {
        D_001DA0DC = D_001DA0DC ^ 1;
    } else {
        D_001DA0DC = (u32)(GS_CSR >> 13) & 1;
    }

    if (D_001DA0D0 == 0) {
        return;
    }
    D_001DA0D4 = D_001DA0D4 + 1;
    D_001DA0E0 = func_0012A9F0(1, 0);
    if (D_001DA0E0 != 0) {
        return;
    }
    frame = func_003B2D40(D_001DA088);
    if (frame == 0) {
        return;
    }

    if (D_001DA0DC == 0 && frame->state == 2) {
        func_0012A9F0(0, 0);
        func_003A1028(UNCACHED(D_001DA0C0));
        func_0012D938(channel, (u32)frame + 0x40);
        frame->state = 1;
        D_001DA0CC = D_001DA0CC + 1;
    } else if (D_001DA0DC == 1 && frame->state == 1) {
        func_0012A9F0(0, 0);
        func_003A1028(UNCACHED(D_001DA0C4));
        func_0012D938(channel, (u32)frame + 0x13F40);
        frame->state = 0;
        D_001DA0CC = D_001DA0CC + 1;
        D_001DA0D8 = 1;
    }
}
