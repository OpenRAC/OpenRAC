/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Two of the levels' particle updates (hand-written VU0 and MMI assembly), in C. A particle's
 * update is called with the particle. In hostgen.json "ps2_float". */
#include "common.h"
#include "vu0.h"

/* The pool's release of a particle. */
extern void func_L01_00461A28(u8 *particle);

typedef struct {
    u8 type;
    u8 pad1[3];
    u32 colour;       /* 0x04: RGBA, one byte each */
    u8 age;           /* 0x08 */
    u8 pad9;
    s16 life;         /* 0x0A: frames left */
    f32 size;         /* 0x0C */
    vu0_v4 position;  /* 0x10 */
    vu0_v4 velocity;  /* 0x20: w is added to z each frame */
    u32 startColour;  /* 0x30 */
    u32 endColour;    /* 0x34 */
    s16 duration;     /* 0x38 */
    s16 pad3A;
    f32 growth;       /* 0x3C */
} Particle461B28;

/* A colour's four channels as floats, the alpha scaled by `fade`. */
static vu0_v4 channels(u32 colour, f32 fade) {
    vu0_v4 c;

    c.x = (f32)(s32)(colour & 0xFF);
    c.y = (f32)(s32)((colour >> 8) & 0xFF);
    c.z = (f32)(s32)((colour >> 16) & 0xFF);
    c.w = (f32)(s32)(colour >> 24) * fade;
    return c;
}

/* Ages a particle: it moves under its velocity and pull, grows, and its colour goes from the first
 * to the second over its duration, the alpha fading over the last eight frames. */
void func_L01_00461B28(u8 *object) {
    Particle461B28 *p = (Particle461B28 *)object;
    s32 life = p->life - 1;
    s32 duration = p->duration;
    u32 start = p->startColour;
    u32 end = p->endColour;
    vu0_v4 position, velocity, from, to;
    f32 t, left, fade;

    if (life <= 0) {
        func_L01_00461A28(object);
        return;
    }

    p->life = life;
    position = p->position;
    velocity = p->velocity;
    t = (f32)life / (f32)duration;
    fade = (f32)((life < 8 ? life : 8) << 9) * (1.0f / 4096.0f);
    p->age++;
    position.x = position.x + velocity.x;
    position.y = position.y + velocity.y;
    position.z = position.z + velocity.z;
    velocity.z = velocity.z + velocity.w;
    from = channels(start, fade);
    to = channels(end, fade);
    left = 1.0f - t;
    t = 0.0f + t;
    p->position = position;
    p->velocity = velocity;
    p->size = p->size + p->growth;
    p->colour = ((u32)(s32)(to.x * left + from.x * t) & 0xFF) |
                (((u32)(s32)(to.y * left + from.y * t) & 0xFF) << 8) |
                (((u32)(s32)(to.z * left + from.z * t) & 0xFF) << 16) |
                (((u32)(s32)(to.w * left + from.w * t) & 0xFF) << 24);
}

/* The update that is kept in the particle itself, at 0x3C. */
void func_L01_00461C20(u8 *particle) {
    ((void (*)(u8 *))*(u32 *)(particle + 0x3C))(particle);
}
