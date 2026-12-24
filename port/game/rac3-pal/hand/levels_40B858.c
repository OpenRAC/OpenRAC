/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's line of light, with the 60 Hz patch (tables/pal60.tsv): its helper turned a time into
 * 50 Hz ones, (x * 5 + 2) / 6, and is the time itself now. */
#include "common.h"

static __inline__ f32 g16_60(f32 x) {
    return x;
}

void func_L01_0040B858(W16Line *line, W16Params *p) {
    vu0_v4 dir, cam, cross, from, to;
    W16Draw draw;
    W16Vals vals;
    f32 t, wide, total, current, firstWide, seg, end, next, r;
    s32 elapsed;
    if (!line->state) return;
    if (!p) p = &D_L01_002C54B0;
    if (line->state == 2) {
        elapsed = D_L01_001DFB40_0040B858 - line->time;
        if (elapsed >= p->fadeout) { line->state = 0; line->time = 0; return; }
        wide = 1.0f - (f32)elapsed / (f32)p->fadeout;
    } else if (line->time > 0) {
        elapsed = D_L01_001DFB40 - line->time;
        if (elapsed >= p->fadein) { line->time = 0; wide = 1.0f; }
        else wide = (f32)elapsed / (f32)p->fadein * p->fade;
    } else wide = 1.0f;
    wide = wide * p->width;
    firstWide = wide * p->widthScale;
    vec_sub_ba(&dir, &line->to, &line->from);
    total = func_0038CEA8(&dir);
    current = 0.0f;
    func_0038CF68(&dir, &dir, 1.0f);
    vec_sub_ba(&cam, D_L01_001E29C0, &line->from);
    func_0038CE90(&cross, &cam, &dir);
    func_0038CF68(&cross, &cross, 1.0f);
    if (!p->a40) p->a40 = &D_001D6430_sda;
    if (!p->a44) p->a44 = &D_001D6450_sda;
    if (!p->a48) p->a48 = &D_001D6410_sda;
    r = func_L01_0040F518((f32)D_L01_001DFB40_0040B858, g16_60(1.0f / p->p0));
    t = g16_60(1.0f / p->p1);
    vals.v[1] = r / g16_60(1.0f / p->p0) - 8.0f;
    r = func_L01_0040F518((f32)D_L01_001DFB40_0040B858, t);
    t = g16_60(1.0f / (p->p0 * p->p2));
    vals.v[0] = r / g16_60(1.0f / p->p1) - 8.0f;
    r = func_L01_0040F518((f32)D_L01_001DFB40_0040B858, t);
    t = g16_60(1.0f / (p->p1 * p->p3));
    vals.v[3] = r / g16_60(1.0f / (p->p0 * p->p2)) - 8.0f;
    r = func_L01_0040F518((f32)D_L01_001DFB40_0040B858, t);
    t = r / g16_60(1.0f / (p->p1 * p->p3)) - 8.0f;
    draw.a = &from; draw.b = &to; draw.cross = &cross;
    draw.width = wide; draw.other = wide;
    draw.f0 = &vals.v[0]; draw.f1 = &vals.v[1]; draw.f2 = &vals.v[2]; draw.f3 = &vals.v[3];
    draw.a28 = p->a; draw.b2c = p->b;
    vals.v[2] = t;
    func_003A9440(8, 0);
    func_003A9440(20, 0xff9000000260UL);
    func_003A9440(71, 0x513f1);
    func_003A9440(6, func_00389598(p->texture));
    func_0038C750();
    if (p->first > 0.0f) {
        seg = p->first;
        if (total < seg) seg = total;
        from = line->from;
        func_0038CE20(&to, &dir, seg);
        current = seg + current;
        vec_add_ab(&to, &to, &line->from);
        draw.width = firstWide; draw.length = seg;
        func_L01_0040B3C0((BeamPieceParams *)p, (BeamPieceSegment *)&draw);
        draw.width = wide;
    }
    while (current < total - 0.05f) {
        seg = total - current;
        if (p->step * (f32)p->count < seg) seg = p->step * (f32)p->count;
        func_0038CE20(&from, &dir, current);
        next = current + seg;
        vec_add_ab(&from, &from, &line->from);
        func_0038CE20(&to, &dir, next);
        current = next;
        vec_add_ab(&to, &to, &line->from);
        draw.length = seg;
        func_L01_0040B3C0((BeamPieceParams *)p, (BeamPieceSegment *)&draw);
    }
    func_003A9440(71, 0x5360b);
}
