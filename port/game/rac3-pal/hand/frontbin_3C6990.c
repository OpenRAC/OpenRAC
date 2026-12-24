/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The front end's swaying part, by hand: the console keeps the move's w in the position it stores, and the
 * translation of the matching C keeps the position's own. The same C with
 * that w and the time of the 60 Hz patch (tables/pal60.tsv). The levels' copies run it too
 * (tables/frontbin_copies.tsv). */
#include "common.h"
#include "vu0.h"

void func_003C6990(SwayingMoby *o, MobySway *c, V_3C1440 *tgt) {
    V_3C1440 a, b;
    f32 cc[4] __attribute__((aligned(16)));
    V_3C1440 e, g, f, h[3], i, k, l;
    s32 n;
    f32 *pe;
    s32 r;
    s32 m;
    a = o->pos;
    b = o->fF0;
    func_0011A264(cc, 0, 0x10);
    if (tgt != 0 || (D_1A4BE0.f35C == o && D_1A4BE0.f360 >= 2)) {
        if (tgt != 0) vec_sub_ab(&e, tgt, &o->pos);
        else vec_sub_ab(&e, &D_1A4BE0.f80, &o->pos);
        func_003C5060(o, &e, &e, 0);
        vec_sub_ab(&e, &e, &c->f10);
        cc[0] = -e.y * c->f6C;
        cc[1] = e.x * c->f70;
        cc[2] = -c->f74;
        if (c->fAC == 0) {
            for (m = 0; m < 3; m++) c->f3C[m] += cc[m] * c->f78[m];
            c->fAC = 10;
        }
    } else {
        func_0038CAD0(&c->fAC);
    }
    pe = &e.x;
    for (n = 0; n < 3; n++) {
        c->f3C[n] += c->f48[n] * (cc[n] - c->f30[n]);
        c->f3C[n] -= c->f54[n] * c->f3C[n];
        c->f30[n] += c->f3C[n];
        c->f84[n] = func_0038DAB8_003C6990(c->f84[n], c->f90[n]);
        pe[n] = c->f9C[n] * func_0038D0B0(c->f84[n]);
    }
    *(Q_3C1440 *)&f = 0;
    f.x = c->f30[0] + e.x;
    f.y = c->f30[1] + e.y;
    g = f;
    if (c->f60 < g.x) g.x = c->f60;
    else if (g.x < -c->f60) g.x = -c->f60;
    if (g.y > c->f64) g.y = c->f64;
    else if (g.y < -c->f64) g.y = -c->f64;
    func_0038D308(h, &g);
    func_0038D308(o->fC0, c->f20);
    func_0038D5F0(o->fC0, o->fC0, h);
    f = c->f10;
    f.z = f.z + e.z;
    func_0038D000(&i, &f, o->fC0);
    {
        Q_3C1440 t1, t2, t3, t4, w, t5, t6, t7, t8;
        __asm__("lqc2 %0, %1" : "=j"(t1) : "m"(i));
        __asm__("lqc2 %0, %1" : "=j"(t2) : "m"(o->pos));
        __asm__("vadd.xyz %0, %1, %2" : "=j"(t3) : "j"(t1), "j"(t2));
        __asm__("sqc2 %1, %0" : "=m"(i) : "j"(t3));
        __asm__("lqc2 %0, %1" : "=j"(w) : "m"(o->pos));
        __asm__("lqc2 %0, %1" : "=j"(t4) : "m"(c->f0));
        __asm__("lqc2 %0, %1" : "=j"(t5) : "m"(i));
        __asm__("vsub.xyz %0, %1, %2" : "=j"(t6) : "j"(t4), "j"(t5));
        __asm__("sqc2 %1, %0" : "=m"(k) : "j"(t6));
        __asm__("lqc2 %0, %1" : "=j"(t7) : "m"(k));
        __asm__("vadd.xyz %0, %1, %2" : "=j"(t8) : "j"(w), "j"(t7));
        __asm__("sqc2 %1, %0" : "=m"(o->pos) : "j"(t8));
        o->pos.w = k.w;
    }
    {
        f32 v = -c->f30[2];
        if (c->f68 < v) v = c->f68;
        else if (v < -c->f68) v = -c->f68;
        func_003C52F8(o, &o->pos, &o->pos, v);
    }
    r = func_003C4D58(o);
    if (r != 0) {
        vec_sub_ba(&l, &o->pos, &a);
        func_003C4DA8(r, &l, &b, &o->fF0);
    }
}
