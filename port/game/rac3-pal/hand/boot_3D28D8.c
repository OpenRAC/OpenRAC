/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's clipped ribbon drawing of the boot program, in C: hand-written VU0 assembly in the
 * decompilation. Adds to the draw packet the ribbon's pieces that face one way, then the outline of
 * each edge that is on that side; each polygon is clipped to the view volume and projected. */
#include "common.h"

typedef struct {
    f32 x, y, z, w;
} Vec;

#define QUAD(at) ((Vec *)((u32)(at) & ~15u))
#define POINTS ((Vec *)0x70000000)
#define FACING ((s8 *)0x70003000)

extern s32 D_001DA6F0;
extern s32 D_001DA6F8;
extern s32 D_001DA6FC;
extern u8 *D_001DA050;
extern u8 D_00225900[];
extern Vec D_001DA6E0;

extern s32 func_003D2630(Vec *points, s32 count);

static void quadword(u8 *at, u32 a, u32 b, u32 c) {
    u32 *out = (u32 *)((u32)at & ~15u);

    out[0] = a;
    out[1] = b;
    out[2] = c;
    out[3] = 0;
}

static u32 fixed(f32 value) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.f = value;
    return bits.u & 0xFFFFu;
}

/* The CLIP instruction's verdict: whether x, y or z is beyond -|w| to |w|. */
static s32 outside(Vec v) {
    union {
        f32 f;
        u32 u;
    } w;
    f32 limit;

    w.f = v.w;
    w.u &= 0x7FFFFFFFu;
    limit = w.f;
    return v.x > limit || v.x < -limit || v.y > limit || v.y < -limit || v.z > limit || v.z < -limit;
}

/* Makes `count` clip-space points vertices in place: screen position (xyz by 1/w, the viewport's
 * scale and origin, then the offset), with its GS coordinates packed in the third word and the
 * depth as an integer in the fourth. Returns the end. */
static u8 *project(u8 *out, s32 count) {
    Vec scale = *(Vec *)(D_00225900 + 0x190);
    Vec origin = *(Vec *)(D_00225900 + 0x1A0);
    Vec offset = *(Vec *)&D_001DA6E0;

    do {
        Vec v = *QUAD(out);
        u32 *words = (u32 *)QUAD(out);
        f32 q = 1.0f / v.w;
        f32 x, y, z, t;
        s32 depth;
        u32 packed;

        t = scale.x * v.x;
        x = origin.x * 1.0f + t * q;
        t = scale.y * v.y;
        y = origin.y * 1.0f + t * q;
        t = scale.z * v.z;
        z = origin.z * 1.0f + t * q;
        packed = fixed(x + 786431.5f * 1.0f) | (fixed(y + 786431.5f * 1.0f) << 16);
        v.x = x + offset.x * 1.0f;
        v.y = y + offset.y * 1.0f;
        v.z = z + offset.z * 1.0f;
        depth = (s32)v.z;
        out += 16;
        count--;
        *(Vec *)words = v;
        words[2] = packed;
        words[3] = depth;
    } while (count != 0);
    return out;
}

/* The outline along one edge: every second quad from `from`, as one clipped polygon. */
static u8 *outline(u8 *out, Vec *from, u32 colour) {
    u8 *verts = out + 0x30;
    s32 left = D_001DA6F0;
    s32 count;

    do {
        *QUAD(verts) = *QUAD(from);
        left--;
        from += 2;
        verts += 16;
    } while (left != 0);

    count = func_003D2630((Vec *)(out + 0x30), D_001DA6F0);
    if (count < 3) {
        return out;
    }
    quadword(out, 1, 0x24000000, 1);
    quadword(out + 0x10, colour, 0x44000000, 0x55);
    quadword(out + 0x20, count, 0x24000000, 0x52);
    return project(out + 0x30, count);
}

/* `side` is 1 or 2: which facing of the list to draw. `colour` is the polygons'. */
void func_003D28D8(s32 side, u32 colour) {
    u8 *out = D_001DA050;
    s32 pieces = D_001DA6F0 - 1;
    Vec *point = POINTS;
    s32 i = 0;
    s32 first, second;

    if (pieces == 0) {
        return;
    }
    *(u32 *)out = 1;
    *(u32 *)(out + 4) = 0x10000000;
    *(u32 *)(out + 8) = 0xE;
    *(u32 *)(out + 0x18) = 0x3F;
    out += 0x20;
    do {
        if (FACING[i] == side) {
            Vec a = *QUAD(point);
            Vec b = *QUAD(point + 1);
            Vec c = *QUAD(point + 3);
            Vec d = *QUAD(point + 2);
            s32 count = 4;

            quadword(out, 1, 0x24000000, 1);
            quadword(out + 0x10, colour, 0x44000000, 0x55);
            quadword(out + 0x20, 4, 0x24000000, 0x52);
            *QUAD(out + 0x30) = a;
            *QUAD(out + 0x40) = b;
            *QUAD(out + 0x50) = c;
            *QUAD(out + 0x60) = d;
            if (outside(a) | outside(b) | outside(c) | outside(d)) {
                count = func_003D2630((Vec *)(out + 0x30), 4);
            }
            *(u32 *)(out + 0x20) = count;
            if (count >= 3) {
                out = project(out + 0x30, count);
            }
        }
        i++;
        point += 2;
    } while (i != pieces);

    first = D_001DA6F8;
    if (side == 2) {
        first = (s32)(0u - (u32)first);
    }
    if (first >= 0) {
        out = outline(out, POINTS, colour);
    }
    second = D_001DA6FC;
    if (side == 2) {
        second = (s32)(0u - (u32)second);
    }
    if (second < 0) {
        out = outline(out, POINTS + 1, colour);
    }
    D_001DA050 = out;
}
