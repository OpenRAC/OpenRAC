/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The multiplayer program's start of the network's VIF0 chain (hand-written assembly), in C. */
#include "common.h"

extern void func_00298D70(u32 chain); /* KickVif0Chain, the port's (host/mp.c) */

/* Retail does what KickVif0Chain does, on the same registers: waits for VIF0's DMA channel, gives it
 * the chain and waits for its end. The port has no channel whose end a loop could see. */
void func_00195438(void* chain) {
    func_00298D70((u32)chain);
}
