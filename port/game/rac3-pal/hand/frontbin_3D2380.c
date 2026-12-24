/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's ribbon drawing of the front end, in C: hand-written assembly in the
 * decompilation. Adds to the draw packet the ribbon's pieces that face one way, then the outline of
 * each edge that is on that side. */
#include "common.h"

typedef struct {
    f32 x, y, z, w;
} Vec;

#define QUAD(at) ((Vec *)((u32)(at) & ~15u))

extern s32 D_001DA6F0;
extern s32 D_001DA6F8;
extern s32 D_001DA6FC;
extern u8 *D_001DA050;

#define POINTS ((Vec *)0x70000000)
#define FACING ((s8 *)0x70003000)

static void word(u8 *at, u32 value) {
    *(u32 *)at = value;
}

static void dword(u8 *at, u32 value) {
    ((u32 *)at)[0] = value;
    ((u32 *)at)[1] = 0;
}

/* A line strip along one edge: every second quad from `from`. Returns the packet's new end. */
static u8 *outline(u8 *out, Vec *from, u32 colour) {
    u8 *tag = out;
    s32 left = D_001DA6F0;
    s32 points = 0;

    out += 0x30;
    do {
        left--;
        *QUAD(out) = *QUAD(from);
        points++;
        out += 16;
        from += 2;
    } while (left != 0);

    word(tag, 1);
    word(tag + 4, 0x24000000);
    dword(tag + 8, 1);
    word(tag + 0x10, colour);
    word(tag + 0x14, 0x44000000);
    dword(tag + 0x18, 0x55);
    word(tag + 0x20, points);
    word(tag + 0x24, 0x24000000);
    dword(tag + 0x28, 0x52);
    return out;
}

/* `side` is 1 or 2: which facing of the list to draw. `colour` is the outline's. */
void func_003D2380(s32 side, u32 colour) {
    s32 pieces = D_001DA6F0 - 1;
    u8 *out = D_001DA050;
    u8 *tag;
    Vec *point = POINTS;
    s32 i = 0;
    s32 first, second;

    if (pieces <= 0) {
        return;
    }
    word(out, 1);
    word(out + 4, 0x10000000);
    word(out + 8, 0xE);
    word(out + 0x18, 0x3F);
    out += 0x20;
    tag = out;
    out += 0x30;
    do {
        if (FACING[i] == side) {
            Vec a = *QUAD(point);
            Vec b = *QUAD(point + 1);

            *QUAD(out) = a;
            *QUAD(out + 16) = b;
            a = *QUAD(point + 2);
            b = *QUAD(point + 3);
            *QUAD(out + 32) = a;
            *QUAD(out + 48) = b;
            out += 0x40;
        }
        i++;
        point += 2;
    } while (i != pieces);

    word(tag, 1);
    dword(tag + 8, 1);
    word(tag + 4, 0x24000000);
    word(tag + 0x10, colour);
    word(tag + 0x14, 0x44000000);
    dword(tag + 0x18, 0x54);
    word(tag + 0x20, (u32)(out - tag - 0xC) >> 6);
    word(tag + 0x24, 0x84000000);
    dword(tag + 0x28, 0x5252D2D2);

    first = D_001DA6F8;
    second = D_001DA6FC;
    if (side == 2) {
        first = (s32)(0u - (u32)first);
        second = (s32)(0u - (u32)second);
    }
    if (first >= 0) {
        out = outline(out, POINTS, colour);
    }
    if (second < 0) {
        out = outline(out, POINTS + 1, colour);
    }
    D_001DA050 = out;
}
