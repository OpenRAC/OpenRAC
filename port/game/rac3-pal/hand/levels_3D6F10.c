/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The levels' ring of eight points about a moby, by hand: its matching C, whose two inline VU0
 * subtractions from a global are vu0.h's here. */
#include "common.h"
#include "vu0.h"

void func_L01_003D6F10(u8 *obj) {
    extern f32 func_003C3D30(void *, s32, s32, f32);
    extern void func_0038CF68(void *, void *, f32);
    extern f32 func_003824E0(f32, f32);
    extern f32 func_00382538(void);
    extern f32 func_0038D098(f32);
    extern f32 func_0038D0B0(f32);
    extern f32 func_0038CE68(void *, void *);
    extern void func_0038CE20(void *, void *, f32);
    extern void func_0038D890(void *, void *, void *, f32);
    vu0_v4 v;
    vu0_v4 pos;
    vu0_v4 normal;
    BlastPointVars *vars = *(BlastPointVars **)(obj + 0x68);
    f32 half = vars->radius * 0.5f;
    f32 radius, angle, z;
    s32 i;
    s32 j;
    if (vars->own_gravity == 0) {
        z = func_003C3D30(obj + 0x10, 0, 0, 3.0f);
        func_0038CF68(&vars->up, &D_L01_001EAA40, 1.0f);
        vars->up.w = z;
        for (i = 0; i < 8; i++) {
            if (i < 3) radius = func_003824E0(0.0f, half);
            else radius = func_003824E0(half, vars->radius);
            angle = func_00382538();
            qzero(&v);
            v.x = func_0038D098(angle) * radius;
            v.y = func_0038D0B0(angle) * radius;
            vec_add_ba(&vars->points[i], &v, obj + 0x10);
            { f32 height = vars->up.w;
            vars->points[i].w = radius;
            vars->points[i].z = height; }
        }
    } else {
        *(vu0_q *)&pos = *(vu0_q *)(obj + 0x10);
        vec_sub_ab(&normal, &D_L01_001D66B0, &pos);
        func_0038CE20(&normal, &vars->up, func_0038CE68(&vars->up, &normal));
        vec_add_ba(&normal, &pos, &normal);
        vec_sub_ab(&normal, &D_L01_001D66B0, &normal);
        func_0038CF68(&normal, &normal, 1.0f);
        *(vu0_q *)&vars->side = *(vu0_q *)&normal;
        for (j = 0; j < 8; j++) {
            qzero(&v);
            func_0038D890(&v, &normal, &vars->up, func_00382538());
            if (j < 3) radius = func_003824E0(0.0f, half);
            else radius = func_003824E0(half, vars->radius);
            func_0038CE20(&v, &v, radius);
            vec_add_ab(&vars->points[j], &v, obj + 0x10);
            vars->points[j].w = radius;
        }
    }
}
