/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's step of a drifting screen particle (the front end's; the levels' func_L01_004D98C8): its place and
 * its trail move by its speed until it leaves the screen, which gives it back. The trail's w becomes the
 * speed's 0 and the place's stays, as the VU0 registers of the disc's code have them. */
#include "common.h"

typedef struct {
    f32 x, y, z, w;
} __attribute__((aligned(16))) Vec;

typedef struct {
    u8 pad0[0x10];
    Vec place; /* 0x10 */
    Vec trail; /* 0x20 */
    Vec speed; /* 0x30: w is the least depth it is seen at */
} Particle;

extern void func_003CD250(s32 particle);

void func_003BF2A0(Particle *p) {
    f32 depth = p->speed.w;
    f32 x, y, z;

    if (depth < p->place.z || p->place.x < 0.0f || p->place.y < 0.0f || 1024.0f < p->place.x || 1024.0f < p->place.y) {
        func_003CD250((s32)p);
        return;
    }
    x = p->speed.x;
    y = p->speed.y;
    z = p->speed.z;
    p->trail.x = p->trail.x + x;
    p->trail.y = p->trail.y + y;
    p->trail.z = p->trail.z + z;
    p->trail.w = 0.0f;
    p->place.x = p->place.x + x;
    p->place.y = p->place.y + y;
    p->place.z = p->place.z + z;
    p->speed.z = p->speed.z - 0.00392f;
    p->speed.w = depth;
}
