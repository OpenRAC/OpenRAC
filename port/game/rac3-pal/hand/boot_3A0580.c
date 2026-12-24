/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's DMA reset and vertex transforms of the boot program, in C: hand-written assembly in
 * the decompilation (ASM_FUNC in src/boot_elf/text/3A0580.c). The reset drives the DMA controller's
 * registers; the other two transform skinned vertices with VU0 into the scratchpad. The VU0
 * registers they leave are read by no caller. Written from what the instructions do. */
#include "common.h"
#include "vu0.h"

#define REG(address) (*(volatile u32*)(address))

/* Sets bit 9 of the DMA register at 0x1000E020, turns the DMA controller on (D_CTRL, 0x1000E000) and
 * clears the transfer sizes of the channels. Returns the last channel's address, as v0 is left. */
s32 func_003A0658(void) {
    REG(0x1000E020) = REG(0x1000E020) | 0x200;
    REG(0x1000E000) = 1;
    REG(0x10008020) = 0;
    REG(0x10009020) = 0;
    REG(0x1000A020) = 0;
    REG(0x1000B020) = 0;
    REG(0x1000B420) = 0;
    REG(0x1000D020) = 0;
    REG(0x1000D420) = 0;

    return 0x1000D400;
}

/* A matrix of four VU0 rows. */
typedef struct {
    vu0_v4 row[4];
} Matrix;

/* One transformed vertex, 0x20 bytes, from the start of the scratchpad on. */
typedef struct {
    u32 colour;
    f32 q;
    f32 u;
    f32 v;
    u32 xy; /* two 16-bit screen coordinates */
    u32 pad;
    u32 unused[2];
} Vertex;

#define OUTPUT ((Vertex*)0x70000000)
#define BONES ((u8*)0x70002000) /* one Matrix per bone */

static inline void load_matrix(Matrix* m, void* source) {
    s32 i;

    for (i = 0; i < 4; i++) {
        m->row[i] = *(vu0_v4*)(((u32)source + i * 16) & ~15u);
    }
}

/* The point (x, y, z, 1) through m (vmulax, vmadday, vmaddaz, vmaddw). */
static inline vu0_v4 transform(Matrix* m, f32 x, f32 y, f32 z) {
    f32 one = 1.0f;
    vu0_v4 r;

    r.x = m->row[0].x * x + m->row[1].x * y + m->row[2].x * z + m->row[3].x * one;
    r.y = m->row[0].y * x + m->row[1].y * y + m->row[2].y * z + m->row[3].y * one;
    r.z = m->row[0].z * x + m->row[1].z * y + m->row[2].z * z + m->row[3].z * one;
    r.w = m->row[0].w * x + m->row[1].w * y + m->row[2].w * z + m->row[3].w * one;

    return r;
}

/* Two colours multiplied channel by channel, 128 standing for one (pmulth, pmfhl.sh, psrah,
 * ppacb). */
static inline u32 modulate(u32 a, u32 b) {
    u32 result = 0;
    s32 i;

    for (i = 0; i < 32; i += 8) {
        s32 product = ((a >> i) & 0xFF) * ((b >> i) & 0xFF);

        if (product > 32767) {
            product = 32767;
        }
        result |= ((product >> 7) & 0xFF) << i;
    }

    return result;
}

/* The two screen coordinates, truncated, packed in one word. */
static inline u32 pack_xy(vu0_v4 p) {
    return ((u32)(s32)p.x & 0xFFFF) | ((u32)(s32)p.y << 16);
}

/* Transforms vertices of 16 bytes (position and bone, texture coordinates, colour) by their bone
 * and then by `matrix`; the colour is tinted by `tint`. Returns the last vertex's address. */
s32 func_003A08E8(s16* in, void* matrix, s32 count, u32 tint) {
    Matrix screen;
    Matrix bone;
    Vertex* out = OUTPUT;
    u8* bonePtr;
    f32 x, y, z;
    u32 uv, colour;

    load_matrix(&screen, matrix);
    bonePtr = BONES + (in[3] << 6);
    x = (f32)in[0];
    y = (f32)in[1];
    z = (f32)in[2];
    uv = *(u32*)(in + 4);
    colour = *(u32*)(in + 6);

    for (;;) {
        vu0_v4 p;
        u32 shade;
        s32 u, v;

        load_matrix(&bone, bonePtr);
        p = transform(&bone, x, y, z);
        shade = modulate(colour, tint);
        u = (s16)uv;
        v = (s16)(uv >> 16);

        /* The next vertex is read before this one is written. */
        bonePtr = BONES + (in[11] << 6);
        x = (f32)in[8];
        y = (f32)in[9];
        z = (f32)in[10];
        uv = *(u32*)(in + 12);
        colour = *(u32*)(in + 14);
        in += 8;

        p = transform(&screen, p.x, p.y, p.z);
        out->colour = shade;
        out->q = 1.0f;
        out->u = (f32)u / 4096.0f;
        out->v = (f32)v / 4096.0f;
        out->xy = pack_xy(p);
        out->pad = 0;

        if (--count <= 0) {
            break;
        }
        out++;
    }

    return (s32)out;
}

/* The same for untextured vertices of one word each (bone in the top 4 bits, then 14 bits of x and
 * of y), all of one colour. The bone-space y is the sign of the low field, as the assembly's
 * register layout has it. */
s32 func_003A0A28(s32* in, void* matrix, s32 count, u32 colour, u32 tint) {
    Matrix screen;
    Matrix bone;
    Vertex* out = OUTPUT;
    u32 shade;
    s32 word;

    load_matrix(&screen, matrix);
    shade = modulate(colour, tint);
    word = *in;

    for (;;) {
        u8* bonePtr = BONES + ((word >> 28) << 6);
        s32 across = (s32)((u32)word << 4) >> 16;
        s32 low = (s32)((u32)word << 18) >> 16;
        vu0_v4 p;

        load_matrix(&bone, bonePtr);
        p = transform(&bone, (f32)low, (f32)(low >> 31), (f32)across);
        in++;
        word = *in;
        p = transform(&screen, p.x, p.y, p.z);

        out->colour = shade;
        out->q = 1.0f;
        out->pad = 0;
        out->u = 0.0f;
        out->v = 0.0f;
        out->xy = pack_xy(p);

        if (--count <= 0) {
            break;
        }
        out++;
    }

    return (s32)out;
}
