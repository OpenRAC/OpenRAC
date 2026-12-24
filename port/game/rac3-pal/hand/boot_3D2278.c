/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's ribbon projection of the boot program, in C: hand-written VU0 assembly in the
 * decompilation. Projects `count` segments of world points (in place) to screen vertices and notes
 * each piece's facing. The arithmetic is written operation for operation. */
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

s32 func_003D2278(Vec *points, s32 count) {
    Vec m[4];
    Vec scale = *(Vec *)(D_00225900 + 0x190);
    Vec origin = *(Vec *)(D_00225900 + 0x1A0);
    Vec *out = points;
    s32 left = count;
    s32 i;

    camera_matrix(m);
    for (i = 0; i < 4; i++) {
        f32 w = m[i].w;
        f32 t;

        t = scale.x * m[i].x;
        m[i].x = t + origin.x * w;
        t = scale.y * m[i].y;
        m[i].y = t + origin.y * w;
        t = scale.z * m[i].z;
        m[i].z = t + origin.z * w;
    }
    do {
        Vec in[2];

        in[0] = *QUAD(out);
        in[1] = *QUAD(out + 1);
        for (i = 0; i < 2; i++) {
            Vec v;
            f32 q;

            v.x = m[3].x * 1.0f;
            v.y = m[3].y * 1.0f;
            v.z = m[3].z * 1.0f;
            v.w = m[3].w * 1.0f;
            v.x = v.x + m[2].x * in[i].z;
            v.y = v.y + m[2].y * in[i].z;
            v.z = v.z + m[2].z * in[i].z;
            v.w = v.w + m[2].w * in[i].z;
            v.x = v.x + m[1].x * in[i].y;
            v.y = v.y + m[1].y * in[i].y;
            v.z = v.z + m[1].z * in[i].y;
            v.w = v.w + m[1].w * in[i].y;
            v.x = v.x + m[0].x * in[i].x;
            v.y = v.y + m[0].y * in[i].x;
            v.z = v.z + m[0].z * in[i].x;
            v.w = v.w + m[0].w * in[i].x;
            q = 1.0f / v.w;
            /* the fourth word is overwritten by the vertex's depth below */
            QUAD(out + i)->x = v.x * q;
            QUAD(out + i)->y = v.y * q;
            QUAD(out + i)->z = v.z * q;
        }
        out += 2;
        left--;
    } while (left != 0);

    vertices(points, count);
    return 0;
}
