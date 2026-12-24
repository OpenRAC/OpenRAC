/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The boot program binds the IOP's sound server and asks it for its three addresses, in C: a linker
 * remnant in the decompilation, though func_003983C8 calls it. */
#include "common.h"

typedef struct {
    u8 pad00[0x24];
    void *serve; /* 0 until the server is there */
    u8 pad28[0x18];
} Client_003A8900;

typedef struct {
    s32 at00;
    s32 at04;
    s32 pad[2];
} Slot_003A8900;

extern volatile Client_003A8900 D_001D4B08;
extern s32 D_001D4B00;
extern s32 D_001D4B04;
extern s32 D_001D4B30;
extern s32 D_001D4B34;
extern s32 D_001D4B38;
extern Slot_003A8900 D_0022DF20[64];
extern void func_00121FE8(s32);
extern s32 func_00122630(volatile void *client, u32 id, s32 mode);
extern s32 func_00122A10(volatile void *client);
extern s32 func_00122810(volatile void *client, s32 number, s32 mode, void *send, s32 sent, void *receive, s32 received,
                         void *end, void *argument);

void func_003A8900(void) {
    s32 answer[8] __attribute__((aligned(16))); /* four words, and the 16 bytes above them in its frame */
    s32 i;

    func_00121FE8(0);
    for (;;) {
        if (func_00122630(&D_001D4B08, 0x11, 1) < 0) {
            for (;;) {
            }
        }
        while (func_00122A10(&D_001D4B08) != 0) {
        }
        if (D_001D4B08.serve != 0) {
            break;
        }
        for (i = 0xFFFF; i != -1; i--) {
        }
    }
    func_00122810(&D_001D4B08, 2, 0, 0, 0, answer, 16, 0, 0);
    D_001D4B04 = answer[1];
    D_001D4B30 = answer[0];
    D_001D4B38 = answer[2];
    D_001D4B00 = answer[0];
    D_001D4B34 = 0;
    for (i = 63; i >= 0; i--) {
        D_0022DF20[63 - i].at00 = 0;
        D_0022DF20[63 - i].at04 = 0;
    }
}
