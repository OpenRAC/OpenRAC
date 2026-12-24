/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's turn of three vectors by a quaternion, in the levels' shared code: hand-written
 * VU0 assembly, in C. In hostgen.json "ps2_float". */
#include "common.h"
#include "vu0.h"

#define QUAD(p) (*(vu0_v4 *)((u32)(p) & ~15u))

/* v's x, y and z through the matrix with columns cx, cy and cz; v's w is kept. */
static vu0_v4 turned(vu0_v4 v, vu0_v4 cx, vu0_v4 cy, vu0_v4 cz) {
    vu0_v4 r;

    r.x = cx.x * v.x + cy.x * v.y + cz.x * v.z;
    r.y = cx.y * v.x + cy.y * v.y + cz.y * v.z;
    r.z = cx.z * v.x + cy.z * v.y + cz.z * v.z;
    r.w = v.w;
    return r;
}

/* Turns the vectors a, b and c by the quaternion and writes them to outA, outB and outC. */
void func_L01_0040F128(void *outA, void *outB, void *outC, void *a, void *b, void *c, void *quat) {
    vu0_v4 q = QUAD(quat);
    vu0_v4 va = QUAD(a);
    vu0_v4 vb = QUAD(b);
    vu0_v4 vc = QUAD(c);
    f32 x2 = q.x + q.x;
    f32 y2 = q.y + q.y;
    f32 z2 = q.z + q.z;
    f32 wx = 0.0f + x2 * q.w;
    f32 wy = y2 * q.w;
    f32 wz = z2 * q.w;
    f32 xx = x2 * q.x;
    f32 xy = y2 * q.x;
    f32 xz = z2 * q.x;
    f32 yy = y2 * q.y;
    f32 yz = z2 * q.y;
    f32 zz = z2 * q.z;
    vu0_v4 cx, cy, cz;

    wy = 0.0f + wy;
    wz = 0.0f + wz;
    xy = 0.0f + xy;
    xz = 0.0f + xz;
    yz = 0.0f + yz;

    cx.x = (1.0f - yy) - zz;
    cx.y = wz + xy;
    cx.z = (0.0f - wy) + xz;
    cy.x = xy - wz;
    cy.y = (1.0f - xx) - zz;
    cy.z = wx + yz;
    cz.x = xz + wy;
    cz.y = yz - wx;
    cz.z = (1.0f - xx) - yy;

    va = turned(va, cx, cy, cz);
    vb = turned(vb, cx, cy, cz);
    vc = turned(vc, cx, cy, cz);

    QUAD(outA) = va;
    QUAD(outB) = vb;
    QUAD(outC) = vc;
}
