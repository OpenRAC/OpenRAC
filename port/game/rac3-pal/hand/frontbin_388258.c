/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The front end's band across a quad, by hand: its matching C passes vectors by value, which the console
 * passes as pointers. The same C with the pointers, and the times of the 60 Hz patch (tables/pal60.tsv). */
#include "common.h"
#include "vu0.h"

extern void func_003C4098(void *, void *, void *, f32);
extern void func_0038CE90(void *, void *, void *);

/* A point between two corners. The console hands on copies of them. */
static __inline__ void Between_00388258(V_00388258 *to, V_00388258 *corners, f32 t) {
    V_00388258 a = corners[0];
    V_00388258 b = corners[1];

    func_003C4098(to, &a, &b, t);
}

void func_00388258(void *o_, void *v_, long tex) {
    O_00388258 *o = o_;
    V_00388258 *v = v_;
    P_00388258 s;
    V_00388258 a, b, n, d;
    f32 sc, dot;

    if (func_0038CAD0(&o->glint_delay) == 0) {
        return;
    }
    s.tex1 = 0xFF9000000260UL;
    s.tex = tex;
    s.clamp = 5;
    s.alpha = 0x8000000044UL;
    s.rgba[0] = s.rgba[1] = s.rgba[2] = s.rgba[3] = D_001D59B8;
    Between_00388258(&s.pos[0], &v[0], o->glint_position - D_001D59B0);
    Between_00388258(&s.pos[1], &v[0], o->glint_position + D_001D59B0);
    Between_00388258(&s.pos[2], &v[2], o->glint_position - D_001D59B0);
    Between_00388258(&s.pos[3], &v[2], o->glint_position + D_001D59B0);
    vec_sub_ab(&a, &v[1], &v[0]);
    vec_sub_ab(&b, &v[2], &v[0]);
    func_0038CE90(&n, &a, &b);
    vec_sub_ab(&d, &D_00222480_00388258, &v[0]);
    dot = func_0038CE68(&n, &d);
    sc = D_001D59BC;
    if (!(0.0f < dot)) {
        sc = -sc;
    }
    func_0038CF68((s32)&n, (s32)&n, sc);
    vec_add_ab(&s.pos[0], &s.pos[0], &n);
    vec_add_ab(&s.pos[1], &s.pos[1], &n);
    vec_add_ab(&s.pos[2], &s.pos[2], &n);
    vec_add_ab(&s.pos[3], &s.pos[3], &n);
    s.uv[0][0] = o->uv_scale_x * D_001D5948 + 0.5f + D_001D59B4;
    s.uv[1][0] = o->uv_scale_x * D_001D594C + 0.5f + D_001D59B4;
    s.uv[2][0] = o->uv_scale_x * D_001D5950 + 0.5f - D_001D59B4;
    s.uv[3][0] = o->uv_scale_x * D_001D5954 + 0.5f - D_001D59B4;
    s.uv[0][1] = o->uv_scale_y * func_003C4088(D_001D5958, D_001D595C, o->glint_position - D_001D59B0) + 0.5f;
    s.uv[1][1] = o->uv_scale_y * func_003C4088(D_001D595C, D_001D5958, o->glint_position - D_001D59B0) + 0.5f;
    s.uv[2][1] = o->uv_scale_y * func_003C4088(D_001D5960, D_001D5964, o->glint_position - D_001D59B0) + 0.5f;
    s.uv[3][1] = o->uv_scale_y * func_003C4088(D_001D5964, D_001D5960, o->glint_position - D_001D59B0) + 0.5f;
    func_003D2DA0(&s, 0, 0);
    o->glint_position += o->glint_speed;
    if (0.0f < o->glint_speed) {
        if (1.0f - D_001D59B0 <= o->glint_position) {
            o->glint_position -= 1.0f;
            o->glint_delay = (func_00382498(30, 120) * 5 + 2) / 5;
        }
        if (o->glint_position < D_001D59B0) {
            o->glint_position = D_001D59B0;
        }
    } else {
        if (o->glint_position <= D_001D59B0) {
            o->glint_position += 1.0f;
            o->glint_delay = (func_00382498(30, 120) * 5 + 2) / 5;
        }
        if (1.0f - D_001D59B0 <= o->glint_position) {
            o->glint_position = 1.0f - D_001D59B0;
        }
    }
}
