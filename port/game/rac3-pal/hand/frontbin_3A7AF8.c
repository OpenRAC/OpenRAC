/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The front end's mirrored model, by hand: the console still has a pointer into the packet in the fourth
 * argument register when it draws a quad, which the matching C does not name. The same C with it, and the
 * times of the 60 Hz patch (tables/pal60.tsv). */
#include "common.h"
#include "vu0.h"

void func_003A7AF8(void *arg) {
    ShipGlassQuad q;
    V_003A7AF8 mtx[4];
    V_003A7AF8 nrm_w;
    V_003A7AF8 ref;
    V_003A7AF8 eye;
    V_003A7AF8 *verts;
    V_003A7AF8 *norms;
    ShipGlassVertexRef (*quads)[4];
    s32 nverts;
    s32 nquads;
    s32 col;
    s32 show;
    s32 i;
    s32 j;
    f32 blend;
    f32 m;
    f32 u;
    long tex;

    nverts = 43;
    nquads = 38;
    verts = D_003343D0;
    norms = D_003348E0;
    quads = D_00334680;
    tex = func_00389598(0x15);
    col = 0x3CA5A281;
    if (D_001D5B94_003A7AF8 == 2) col = 0x28A5A281;
    q.f80 = 0xFF9000000260UL;
    q.f78 = tex;
    q.f88 = 0x8000000044UL;
    q.f70 = 0;
    q.col[3] = col;
    q.col[2] = col;
    q.col[1] = col;
    q.col[0] = col;
    func_003C2EC0(arg, 0, (u8 *)mtx);
    show = 0;
    if (D_001D5B94_003A7AF8 == 0 || D_001D5B94_003A7AF8 == 2) {
        if (fabs_asm(D_002222C0_003A7AF8.x - ((ShipGlassShipView *)arg)->x) < 16.0f
            && fabs_asm(D_002222C0_003A7AF8.y - ((ShipGlassShipView *)arg)->y) < 16.0f) show = 1;
    } else {
        show = 1;
    }
    if (D_001D5B94 == 6 && D_0016C5A0[0] == 2) show = 0;
    if (show || D_001D6EE0 == 1) {
        D_001D6EE4 = 1;
        func_0038CAD0(&D_001D6EE8);
        blend = (f32)D_001D6EE8 / 60.0f;
        for (i = 0; i < nverts; i++) {
            func_0038D028(&D_0022D9C0[i], &verts[i], mtx);
            vec_sub_ab(&eye, &D_0022D9C0[i], &D_00222400_003A7AF8);
            func_0038CF68(&eye, &eye, 1.0f);
            func_0038D028(&nrm_w, &norms[i], mtx);
            func_0038CF68(&nrm_w, &nrm_w, 0.1f);
            func_0038CE20_003A6890(&ref, &nrm_w, func_0038CE68(&nrm_w, &eye) * 2.0f);
            vec_sub_ab(&ref, &eye, &ref);
            func_0038CF68(&ref, &ref, 1.0f);
            ref.z += 1.0f;
            m = sqrt_asm(ref.z + ref.z) * 2.0f;
            if (D_001D6EE0 == 1 || D_001D6EE8 == 0) {
                D_0022DC70[i].u = ref.x / m + 0.5f;
                D_0022DC70[i].v = ref.y / m + 0.5f;
            } else {
                u = ref.x / m + 0.5f;
                D_0022DC70[i].u = u + (D_0022DDC8[i].u - u) * blend;
                u = ref.y / m + 0.5f;
                D_0022DC70[i].v = u + (D_0022DDC8[i].v - u) * blend;
            }
        }
        if (D_001D6EE0 == 1) D_001D6EE0 = 2;
    } else {
        if (D_001D6EE4 == 1) {
            D_001D6EE4 = 0;
            for (i = 0; i < nverts; i++) {
                D_0022DDC8[i].u = D_0022DC70[i].u;
                D_0022DDC8[i].v = D_0022DC70[i].v;
                func_0038D028(&D_0022D9C0[i], &verts[i], mtx);
            }
        } else {
            for (i = 0; i < nverts; i++) {
                func_0038D028(&D_0022D9C0[i], &verts[i], mtx);
            }
        }
        D_001D6EE8 = 60;
    }
    for (i = 0; i < nquads; i++) {
        for (j = 0; j < 4; j++) {
            s32 k = quads[i][j].i;
            q.v[j].q = D_0022D9C0[k].q;
            q.uv[j][0] = D_0022DC70[k].u;
            q.uv[j][1] = D_0022DC70[k].v;
        }
        ((void (*)(void *, s32, s32, void *))func_003D2DA0)(&q, 0, 0, &q.f70);
    }
}
