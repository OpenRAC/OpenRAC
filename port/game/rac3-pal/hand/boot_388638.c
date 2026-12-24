/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The boot program's band across a quad, by hand: its matching C passes vectors by value, which the
 * console passes as pointers. The same C with the pointers, and the times of the 60 Hz patch
 * (tables/pal60.tsv). */
#include "common.h"
#include "vu0.h"

extern void func_003C4450(void *, void *, void *, f32);
extern void func_0038D270(void *, void *, void *);

/* A point between two corners. The console hands on copies of them. */
static __inline__ void Between_00388638(V_00388638 *to, V_00388638 *corners, f32 t) {
    V_00388638 a = corners[0];
    V_00388638 b = corners[1];

    func_003C4450(to, &a, &b, t);
}

void func_00388638(GlintDisplay *o, V_00388638 *v, long tex) {
    GlintPacket s;
    V_00388638 a, b, n, d;
    f32 sc, dot;

    if (func_0038CEB0(&o->glint_delay) == 0) {
        return;
    }
    s.tex1 = 0xFF9000000260UL;
    s.tex = tex;
    s.clamp = 5;
    s.alpha = 0x8000000044UL;
    s.rgba[0] = s.rgba[1] = s.rgba[2] = s.rgba[3] = D_001D59B8_00388638;
    Between_00388638(&s.pos[0], &v[0], o->glint_position - D_001D59B0_00388638);
    Between_00388638(&s.pos[1], &v[0], o->glint_position + D_001D59B0_00388638);
    Between_00388638(&s.pos[2], &v[2], o->glint_position - D_001D59B0_00388638);
    Between_00388638(&s.pos[3], &v[2], o->glint_position + D_001D59B0_00388638);
    vec_sub_ab(&a, &v[1], &v[0]);
    vec_sub_ab(&b, &v[2], &v[0]);
    func_0038D270(&n, &a, &b);
    vec_sub_ab(&d, &D_00222480_00388638, &v[0]);
    dot = func_0038D248(&n, &d);
    sc = D_001D59BC_00388638;
    if (!(0.0f < dot)) {
        sc = -sc;
    }
    func_0038D348((s32)&n, (s32)&n, sc);
    vec_add_ab(&s.pos[0], &s.pos[0], &n);
    vec_add_ab(&s.pos[1], &s.pos[1], &n);
    vec_add_ab(&s.pos[2], &s.pos[2], &n);
    vec_add_ab(&s.pos[3], &s.pos[3], &n);
    s.uv[0][0] = o->uv_scale_x * D_001D5948_00388638 + 0.5f + D_001D59B4_00388638;
    s.uv[1][0] = o->uv_scale_x * D_001D594C_00388638 + 0.5f + D_001D59B4_00388638;
    s.uv[2][0] = o->uv_scale_x * D_001D5950_00388638 + 0.5f - D_001D59B4_00388638;
    s.uv[3][0] = o->uv_scale_x * D_001D5954_00388638 + 0.5f - D_001D59B4_00388638;
    s.uv[0][1] = o->uv_scale_y * func_003C4440(D_001D5958_00388638, D_001D595C_00388638, o->glint_position - D_001D59B0_00388638) + 0.5f;
    s.uv[1][1] = o->uv_scale_y * func_003C4440(D_001D595C_00388638, D_001D5958_00388638, o->glint_position - D_001D59B0_00388638) + 0.5f;
    s.uv[2][1] = o->uv_scale_y * func_003C4440(D_001D5960_00388638, D_001D5964_00388638, o->glint_position - D_001D59B0_00388638) + 0.5f;
    s.uv[3][1] = o->uv_scale_y * func_003C4440(D_001D5964_00388638, D_001D5960_00388638, o->glint_position - D_001D59B0_00388638) + 0.5f;
    func_003D3158(&s, 0, 0);
    o->glint_position += o->glint_speed;
    if (0.0f < o->glint_speed) {
        if (1.0f - D_001D59B0_00388638 <= o->glint_position) {
            o->glint_position -= 1.0f;
            o->glint_delay = (func_00382878(30, 120) * 5 + 2) / 5;
        }
        if (o->glint_position < D_001D59B0_00388638) {
            o->glint_position = D_001D59B0_00388638;
        }
    } else {
        if (o->glint_position <= D_001D59B0_00388638) {
            o->glint_position += 1.0f;
            o->glint_delay = (func_00382878(30, 120) * 5 + 2) / 5;
        }
        if (1.0f - D_001D59B0_00388638 <= o->glint_position) {
            o->glint_position = 1.0f - D_001D59B0_00388638;
        }
    }
}
