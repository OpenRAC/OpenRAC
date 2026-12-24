/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's matrix and quaternion products of the boot program, in C: hand-written VU0 assembly (ASM_FUNC in
 * src/boot_elf/text/38D6B0.c), written operation for operation, in hostgen.json "ps2_float".
 * handdiff.py checks each against hostgen's translation of the retail routine. */
#include "common.h"
#include "vu0.h"

static vu0_v4 load_row(u32 at) {
    return *(vu0_v4 *)(at & ~15);
}

static void store_row(u32 at, vu0_v4 row) {
    *(vu0_v4 *)(at & ~15) = row;
}

/* m0 v.x + m1 v.y + m2 v.z, all four components. */
static vu0_v4 rows3(vu0_v4 m0, vu0_v4 m1, vu0_v4 m2, vu0_v4 v) {
    vu0_v4 r;

    r.x = m0.x * v.x + m1.x * v.y + m2.x * v.z;
    r.y = m0.y * v.x + m1.y * v.y + m2.y * v.z;
    r.z = m0.z * v.x + m1.z * v.y + m2.z * v.z;
    r.w = m0.w * v.x + m1.w * v.y + m2.w * v.z;

    return r;
}

/* 4x4 matrix product: each row of `v` is taken through the rows of `m`. The four rows of `m` are
 * read first; each row of `v` is read just before its result is written. */
void func_0038DA20(void *out, void *m, void *v) {
    u32 d = (u32)out;
    u32 s = (u32)v;
    vu0_v4 m0 = load_row((u32)m);
    vu0_v4 m1 = load_row((u32)m + 16);
    vu0_v4 m2 = load_row((u32)m + 32);
    vu0_v4 m3 = load_row((u32)m + 48);
    s32 i;

    for (i = 0; i < 4; i++) {
        vu0_v4 row = load_row(s + i * 16);
        vu0_v4 r = rows3(m0, m1, m2, row);

        r.x = r.x + m3.x * row.w;
        r.y = r.y + m3.y * row.w;
        r.z = r.z + m3.z * row.w;
        r.w = r.w + m3.w * row.w;
        store_row(d + i * 16, r);
    }
}

/* Blends two quaternions by t and normalises: a (1 - t) + b t, or a (1 - t) - b t when those two
 * scaled quaternions point apart (the sign bit of their dot product). */
void func_0038DAA8(void *out, void *a, void *b, float t) {
    float rest = 1.0f - t;
    vu0_v4 p = load_row((u32)a);
    vu0_v4 q = load_row((u32)b);
    vu0_v4 s;
    float sx;
    float sy;
    float sz;
    float sw;
    float scale;
    union {
        float f;
        s32 i;
    } dot;
    float len;

    p.x = p.x * rest;
    p.y = p.y * rest;
    p.z = p.z * rest;
    p.w = p.w * rest;
    q.x = q.x * t;
    q.y = q.y * t;
    q.z = q.z * t;
    q.w = q.w * t;
    s.x = p.x + q.x;
    s.y = p.y + q.y;
    s.z = p.z + q.z;
    s.w = p.w + q.w;
    sx = p.x * q.x;
    sy = p.y * q.y;
    sz = p.z * q.z;
    sw = p.w * q.w;
    dot.f = sy + sx;
    dot.f = dot.f + 1.0f * sz;
    dot.f = dot.f + 1.0f * sw;
    len = s.x * s.x + s.y * s.y + 1.0f * (s.z * s.z);
    len = len + 1.0f * (s.w * s.w);

    if (dot.i < 0) {
        s.x = p.x - q.x;
        s.y = p.y - q.y;
        s.z = p.z - q.z;
        s.w = p.w - q.w;
        len = s.x * s.x + s.y * s.y + 1.0f * (s.z * s.z);
        len = len + 1.0f * (s.w * s.w);
    }

    /* rsqrt.s: one over the root. */
    scale = 1.0f / __builtin_sqrtf(len);
    s.x = s.x * scale;
    s.y = s.y * scale;
    s.z = s.z * scale;
    s.w = s.w * scale;
    store_row((u32)out, s);
}
