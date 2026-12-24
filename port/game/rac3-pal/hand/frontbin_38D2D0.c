/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's matrix and quaternion products of frontbin, in C: hand-written VU0 assembly (ASM_FUNC in
 * src/frontbin/38D2D0.c), written operation for operation, in hostgen.json "ps2_float".
 * handdiff.py checks each against hostgen's translation of the retail routine. */
#include "common.h"
#include "vu0.h"

extern f32 func_0038D098(f32); /* cosine */
extern f32 func_0038D0B0(f32); /* sine */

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

/* 3x3 matrix product, on whole quadwords: the three rows of each matrix are read, then the three
 * results written. */
void func_0038D5F0(void *out, void *m, void *v) {
    u32 d = (u32)out;
    vu0_v4 m0 = load_row((u32)m);
    vu0_v4 m1 = load_row((u32)m + 16);
    vu0_v4 m2 = load_row((u32)m + 32);
    vu0_v4 v0 = load_row((u32)v);
    vu0_v4 v1 = load_row((u32)v + 16);
    vu0_v4 v2 = load_row((u32)v + 32);
    vu0_v4 r0 = rows3(m0, m1, m2, v0);
    vu0_v4 r1 = rows3(m0, m1, m2, v1);
    vu0_v4 r2 = rows3(m0, m1, m2, v2);

    store_row(d, r0);
    store_row(d + 16, r1);
    store_row(d + 32, r2);

}

/* 4x4 matrix product: each row of `v` is taken through the rows of `m`. The four rows of `m` are
 * read first; each row of `v` is read just before its result is written. */
void func_0038D640(void *out, void *m, void *v) {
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

/* The quaternion product of a and b: xyz = b a.w + a b.w + a x b, w = a.w b.w - a . b. */
void func_0038D688(void *out, void *a, void *b) {
    vu0_v4 p = load_row((u32)a);
    vu0_v4 q = load_row((u32)b);
    float ww = q.w * p.w;
    float dx = q.x * p.x;
    float dy = q.y * p.y;
    float dz = q.z * p.z;
    float bx = q.x * p.w;
    float by = q.y * p.w;
    float bz = q.z * p.w;
    float ax = p.x * q.w;
    float ay = p.y * q.w;
    float az = p.z * q.w;
    float cx = p.y * q.z - q.y * p.z;
    float cy = p.z * q.x - q.z * p.x;
    float cz = p.x * q.y - q.x * p.y;
    float dot;
    vu0_v4 r;

    dot = dx + dy;
    dot = dot + 1.0f * dz;
    r.x = bx + ax;
    r.y = by + ay;
    r.z = bz + az;
    r.x = r.x + cx;
    r.y = r.y + cy;
    r.z = r.z + cz;
    r.w = ww - dot;
    store_row((u32)out, r);

}

/* Blends two quaternions by t and normalises: a (1 - t) + b t, or a (1 - t) - b t when those two
 * scaled quaternions point apart (the sign bit of their dot product). */
void func_0038D6C8(void *out, void *a, void *b, float t) {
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

/* The quaternion of a turn about one axis (0 x, 1 y, 2 z), built from the angle's cosine and sine
 * by the half-angle formulas; which of the two is taken as a root depends on the cosine's sign. */
void func_0038D750(void *out, s32 axis, f32 angle) {
    f32 minus_sine = -func_0038D0B0(angle);
    f32 cosine = func_0038D098(angle);
    union {
        f32 f;
        s32 i;
    } twice;
    vu0_v4 r;
    f32 root;

    twice.f = cosine + cosine;
    root = __builtin_sqrtf(__builtin_fabsf(twice.f) + 2.0f);

    r.y = 0.0f;
    r.z = 0.0f;
    if (twice.i >= 0) {
        r.w = 0.5f * root;
        r.x = 0.0f + minus_sine / (0.0f + root);
    } else {
        r.x = 0.5f * root;
        r.w = 0.0f + minus_sine / (0.0f + root);
    }

    if (axis != 0) {
        if (axis == 1) {
            r.y = r.y + r.x;
        } else {
            r.z = r.z + r.x;
        }
        r.x = 0.0f + 0.0f;
    }
    store_row((u32)out, r);
}
