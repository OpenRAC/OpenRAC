/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A delay of the multiplayer program (hand-written assembly), in C. */
#include "common.h"

/* Two loops of nops, about a hundred instructions, and 0: nothing the port has to wait for. The
 * program never calls it: a diagnostic reply (frame.c) has its address. */
s32 func_0016EA98(void) {
    return 0;
}
