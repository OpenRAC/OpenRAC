/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's flash of a multiplayer weapon, whose matching C adds two vectors in inline VU0
 * assembly, which hostgen leaves out. The same C with the sum in C. */
#include "common.h"
#include "vu0.h"

void func_L39_00521DE8(void *arg) {
    TwinGunQuadMoby *obj = arg;
    TwinGunQuadVars *data = obj->p68;
    TwinGunQuadViewer *t = data->p58;
    V4_00521DE8 m[4];
    TwinGunFlashQuad p;
    f32 s1, s2;
    s32 i;
    vu0_q qa, qb;

    s1 = func_L39_005B4410(0.75f, 0.95f);
    s2 = func_L39_005B4410(2.0f, 2.5f);
    m[0] = obj->vD0;
    vec_sub_ba(&m[1], &t->v23A0, &obj->v10);
    func_0038CE90(&m[2], &m[1], &m[0]);
    func_0038CF68(&m[2], &m[2], s1);
    func_0038CF68(&m[0], &m[0], s2);
    m[0].w = 0.0f;
    m[1].w = 0.0f;
    m[2].w = 0.0f;
    func_003D93B0(&p, 0x3F, 1, 0x80);
    p.f50 = 0;
    p.f54 = 0;
    p.f58 = 0;
    p.f5C = 1.0f;
    p.f60 = 1.0f;
    p.f64 = 0;
    p.f68 = 1.0f;
    p.f6C = 1.0f;
    for (i = 0; i < 4; i++) {
        qzero(&p.v[i]);
        if (i < 2) {
            p.v[i].x = 0.0f;
        } else {
            p.v[i].x = 1.0f;
        }
        p.v[i].y = 0.0f;
        if (i & 1) {
            p.v[i].z = 1.0f;
        } else {
            p.v[i].z = -1.0f;
        }
        p.v[i].w = 1.0f;
        p.c[i] = 0x7FFFFFFF;
    }
    *(u128_t *)&p.v90 = 0;
    p.v90.y = -2.0f;
    func_0038D000(&m[3], &p.v90, &obj->mC0);
    vec_add_ab(&m[3], &m[3], data->s64 != 0 ? &data->v0 : &data->v10);
    m[3].w = 1.0f;
    func_003D2DA0(&p, m, 0);
}
