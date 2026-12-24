/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's ribbon transform of the boot program, in C: hand-written VU0 assembly in the
 * decompilation. Takes `count` segments of world points (in place) into clip space. If all are
 * inside the view volume it goes on to screen vertices and returns 0; else it only notes each
 * piece's facing and returns the CLIP flags of all points together. */
#include "common.h"

typedef struct {
    f32 x, y, z, w;
} Vec;

#define QUAD(at) ((Vec *)((u32)(at) & ~15u))

extern u8 D_002222C0[];
extern u8 D_00225900[];
extern Vec D_001DA6E0;
extern f32 D_001DA6F8;
extern f32 D_001DA6FC;

#define FACING ((u8 *)0x70003000)

/* The view matrix's four columns with the points scaled by 1024 and taken from the camera. */
static void camera_matrix(Vec *m) {
    Vec *view = (Vec *)(D_002222C0 + 0xC0);
    Vec eye = *(Vec *)(D_002222C0 + 0x140);
    Vec t = view[3];
    s32 i;

    for (i = 0; i < 3; i++) {
        m[i].x = view[i].x * 1024.0f;
        m[i].y = view[i].y * 1024.0f;
        m[i].z = view[i].z * 1024.0f;
        m[i].w = view[i].w * 1024.0f;
    }
    t.x = t.x + 0.0f;
    t.y = t.y + 0.0f;
    t.z = t.z + 0.0f;
    t.w = t.w + 0.0f;
    t.x = t.x - m[0].x * eye.x;
    t.y = t.y - m[0].y * eye.x;
    t.z = t.z - m[0].z * eye.x;
    t.w = t.w - m[0].w * eye.x;
    t.x = t.x - m[1].x * eye.y;
    t.y = t.y - m[1].y * eye.y;
    t.z = t.z - m[1].z * eye.y;
    t.w = t.w - m[1].w * eye.y;
    m[3].x = t.x - m[2].x * eye.z;
    m[3].y = t.y - m[2].y * eye.z;
    m[3].z = t.z - m[2].z * eye.z;
    m[3].w = t.w - m[2].w * eye.z;
}

/* The GS's 12.4 coordinate: the low half of the float once 786431.5 is added. */
static u32 fixed(f32 value) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.f = value + 786431.5f;
    return bits.u & 0xFFFFu;
}

/* Over `count` segments of projected points: notes which way the two edges turn at the start (the
 * two words at D_001DA6F8) and each piece's facing (1 or 2), and makes each point a vertex: screen
 * position, the same as fixed point, and depth as an integer. */
static void vertices(Vec *points, s32 count) {
    Vec a = *QUAD(points);
    Vec c = *QUAD(points + 2);
    Vec e = *QUAD(points + 4);
    Vec b = *QUAD(points + 1);
    Vec d = *QUAD(points + 3);
    Vec f = *QUAD(points + 5);
    Vec offset;
    f32 turn;

    turn = (e.x - a.x) * (c.y - a.y);
    D_001DA6F8 = turn - (c.x - a.x) * (e.y - a.y);
    turn = (d.y - b.y) * (f.x - b.x);
    D_001DA6FC = turn - (f.y - b.y) * (d.x - b.x);

    {
        Vec next = a;
        u8 *facing = FACING;

        offset = *(Vec *)&D_001DA6E0;
        do {
            Vec p = next;
            Vec q = *QUAD(points + 1);
            u32 *out_p = (u32 *)QUAD(points);
            u32 *out_q = (u32 *)QUAD(points + 1);
            s32 depth_p, depth_q;
            f32 px, py, qx, qy;

            next = *QUAD(points + 2);
            count--;
            turn = (p.y - q.y) * (q.x - next.x);
            turn = turn - (q.y - next.y) * (p.x - q.x);
            {
                f32 z = 1.0f * p.z;

                depth_p = (s32)z;
                z = 1.0f * q.z;
                depth_q = (s32)z;
            }
            px = p.x + offset.x;
            py = p.y + offset.y;
            qx = q.x + offset.x;
            qy = q.y + offset.y;
            *facing++ = (*(s32 *)&turn < 0) + 1;

            ((f32 *)out_p)[0] = px;
            ((f32 *)out_p)[1] = py;
            out_p[3] = depth_p;
            ((f32 *)out_q)[0] = qx;
            ((f32 *)out_q)[1] = qy;
            out_q[3] = depth_q;
            out_p[2] = fixed(p.x) | (fixed(p.y) << 16);
            out_q[2] = fixed(q.x) | (fixed(q.y) << 16);
            points += 2;
        } while (count != 0);
    }
}

/* The CLIP instruction's flags of a point against its own w. */
static u32 clip_flags(Vec v) {
    union {
        f32 f;
        u32 u;
    } w;
    f32 limit;
    u32 flags = 0;

    w.f = v.w;
    w.u &= 0x7FFFFFFFu;
    limit = w.f;
    if (v.x > limit) {
        flags |= 0x01;
    }
    if (v.x < -limit) {
        flags |= 0x02;
    }
    if (v.y > limit) {
        flags |= 0x04;
    }
    if (v.y < -limit) {
        flags |= 0x08;
    }
    if (v.z > limit) {
        flags |= 0x10;
    }
    if (v.z < -limit) {
        flags |= 0x20;
    }
    return flags;
}

/* The three terms of (b x a) . c, each point's w standing for its z. */
static void triple(Vec a, Vec b, Vec c, f32 *x, f32 *y, f32 *z) {
    f32 t;

    t = b.y * a.w;
    *x = (t - a.y * b.w) * c.x;
    t = b.w * a.x;
    *y = (t - a.w * b.x) * c.y;
    t = b.x * a.y;
    *z = (t - a.x * b.y) * c.w;
}

s32 func_003D2468(Vec *points, s32 count) {
    Vec m[4];
    Vec *out = points;
    s32 left = count + count;
    u32 any = 0;

    camera_matrix(m);
    do {
        Vec in = *QUAD(out);
        Vec v;

        v.x = m[0].x * in.x;
        v.y = m[0].y * in.x;
        v.z = m[0].z * in.x;
        v.w = m[0].w * in.x;
        v.x = v.x + m[1].x * in.y;
        v.y = v.y + m[1].y * in.y;
        v.z = v.z + m[1].z * in.y;
        v.w = v.w + m[1].w * in.y;
        v.x = v.x + m[2].x * in.z;
        v.y = v.y + m[2].y * in.z;
        v.z = v.z + m[2].z * in.z;
        v.w = v.w + m[2].w * in.z;
        v.x = v.x + m[3].x * 1.0f;
        v.y = v.y + m[3].y * 1.0f;
        v.z = v.z + m[3].z * 1.0f;
        v.w = v.w + m[3].w * 1.0f;
        any |= clip_flags(v);
        *QUAD(out) = v;
        out++;
        left--;
    } while (left != 0);

    if (any != 0) {
        Vec a = *QUAD(points);
        Vec c = *QUAD(points + 2);
        Vec e = *QUAD(points + 4);
        Vec b = *QUAD(points + 1);
        Vec d = *QUAD(points + 3);
        Vec f = *QUAD(points + 5);
        u8 *facing = FACING;
        Vec next = a;
        f32 x, y, z, sum;

        triple(a, c, e, &x, &y, &z);
        sum = x + y;
        D_001DA6F8 = sum + 1.0f * z;
        triple(b, d, f, &x, &y, &z);
        sum = y + x;
        D_001DA6FC = sum + 1.0f * z;
        do {
            Vec p = next;
            Vec q = *QUAD(points + 1);

            next = *QUAD(points + 2);
            count--;
            triple(p, q, next, &x, &y, &z);
            sum = y + x;
            sum = sum + 1.0f * z;
            *facing++ = (*(s32 *)&sum < 0) + 1;
            points += 2;
        } while (count != 0);
        return any;
    }

    {
        Vec scale = *(Vec *)(D_00225900 + 0x190);
        Vec origin = *(Vec *)(D_00225900 + 0x1A0);

        out = points;
        left = count + count;
        do {
            Vec v = *QUAD(out);
            f32 q = 1.0f / v.w;

            v.x = v.x * q;
            v.y = v.y * q;
            v.z = v.z * q;
            v.x = origin.x * 1.0f + v.x * scale.x;
            v.y = origin.y * 1.0f + v.y * scale.y;
            v.z = origin.z * 1.0f + v.z * scale.z;
            *QUAD(out) = v;
            out++;
            left--;
        } while (left != 0);
    }
    vertices(points, count);
    return 0;
}
