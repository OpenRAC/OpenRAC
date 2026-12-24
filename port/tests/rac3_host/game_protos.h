/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A stand-in for hostgen's game_protos.h (PAL's names), for unit tests that compile a piece of the
 * shared rac3 host C (port/game/rac3-pal/host) without a disc: the pieces declare what they call
 * themselves, and each test defines it. */
#ifndef OPENRAC_GAME_PROTOS_H
#define OPENRAC_GAME_PROTOS_H
#include "openrac/guest.h"

/* The game's own bodies of the draw routines render.c wraps, which hostgen declares. */
void func_003A7EF8__game(gaddr a0);
void func_003A6B90__game(gaddr a0);
void func_L01_004AD768__game(gaddr a0);
void func_L01_004B04D8__game(gaddr a0);
void func_003D98C0__game(gaddr a0, int a1, int a2, int a3, float a4, float a5, float a6);
/* The Hovership's steering step, which hovership.c wraps. */
int func_L18_00352350__game(gaddr a0);
/* The throwing of a broken moby's pieces, which crate_debris.c wraps. */
void func_L01_00451FE0__game(
    gaddr a0,
    int a1,
    gaddr a2,
    float a3,
    float a4,
    float a5,
    float a6,
    int a7,
    float a8,
    float a9,
    int a10,
    int a11,
    int a12,
    int a13,
    float a14,
    float a15,
    int a16,
    int a17
);

#endif
