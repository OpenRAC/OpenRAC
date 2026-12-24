/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's row of shots, by hand: the console draws a spark's colour, size and time from the
 * random numbers in that order. The translation of the matching C passes the size, a float, last, and so
 * draws the time before it. The same C with the colour and the size worked out before the call, and the
 * numbers of the 60 Hz patch (tables/pal60.tsv). */
#include "common.h"
#include "vu0.h"

void func_L01_00304C48(u8 *self) {
    LavaStreamVars *s;
    s32 idx;
    s32 i;
    LavaStreamPoint *e;
    vu0_v4 v0;
    vu0_v4 v10;
    vu0_v4 v20;
    vu0_v4 v30;
    vu0_v4 m40[4];
    u8 *t;
    u8 *st;
    u8 *m;
    s32 n;
    s32 k;
    s32 nx;

    if (D_L01_001DC5C4 == 0) {
        return;
    }
    s = *(LavaStreamVars **)(self + 0x68);
    idx = s->newest_point;
    for (i = 0; i < s->point_count; i++) {
        e = &D_L01_001DC5C4[idx];
        if (i != 0) {
            func_L01_004CAB30(e, e);
        }
        if (e->w38 >= 0) {
            func_L01_004C8688(e->w38, &e->vel, e);
        }
        vec_add_ab(&v0, e, &e->vel);
        if (e->w34 == 0) {
            if (func_003D3CB0(e, &v0, 0x10, self, 0) != 0) {
                e->pos = *(vu0_q *)&D_L01_001EAA00.v20;
                qzero(&e->vel);
                func_0038CF68(&v10, &D_L01_001EAA00.v40, 0.1f);
                vec_add_ba(e, e, &v10);
                e->w34 = 1;
                func_L01_004C8668(e->w38);
                e->w38 = -1;
                e->q20 = *(vu0_q *)&v10;
                func_0038CF68(&v20, &v10, 0.01f);
                v30.x = func_003824E0(-0.7853982f, 0.7853982f);
                v30.y = func_003824E0(negq_00304C48(), 0.7853982f);
                v30.z = func_003824E0(-0.7853982f, 0.7853982f);
                func_0038D328(m40, &v30);
                xyzero_00304C48(&m40[3]);
                func_0038D028(&v20, &v20, m40);
                if (row_00304C48(0x11)->b1 >= 4) {
                    if ((func_0013D3E0() & 1) != 0) {
                        s32 color = (func_00382498(0x40, 0x64) << 16) | 0x64004040;
                        f32 size = func_003824E0(0.1f, 0.2f) * 210000.0f;

                        func_L01_004739D8(e, &v20, color, size, 0xFF0A0A, (func_00382498(0x14, 0x50) * 5 + 2) / 5, 0);
                    }
                } else {
                    func_L01_00466F50(e, &v20, 0, -1.0f, 0.0f);
                }
                qzero(&v30);
                t = D_L01_001EAA00.w18;
                if (t != 0 && t != D_001A4BE0.x25C0 && ((*(u16 *)(t + 0x34) & 0x1000) != 0 || (*(u8 **)(t + 0x24))[0x46] == 5)) {
                    st = func_00382348(t);
                    if (st != 0 && *(f32 *)st <= row_00304C48(0x11)->f6C && row_00304C48(0x11)->b1 >= 4 && func_003C4B50(D_L01_001EAA00.w18) == 0) {
                        if (st[0xE] == 3) {
                            LavaDamageRecord hit;
                            func_L01_00446748(&hit, D_L01_001EAA00.w18, 0x10010000, row_00304C48(0x11)->f6C);
                            hit.b18 = 9;
                            func_L01_00446978(D_L01_001EAA00.w18, &hit);
                            nx = idx - 1;
                        } else {
                            s32 bonus;
                            s32 bits;
                            s32 id;
                            s32 reward;
                            m = D_L01_001EAA00.w18;
                            func_L01_004AAC98(1, 0, self, 0xC59);
                            func_L01_00315900(m, 5, func_L01_003DE198);
                            func_L01_003E31A8(m);
                            bonus = (D_00142660[14] + 49) / 50;
                            id = *(u16 *)(m + 0xB2);
                            bits = D_001BBE90[((s16)id >> 1) + (D_001D545C << 10)];
                            if (((id & 1) ? bits >> 4 : bits) & 8) {
                                reward = func_L01_004006C8(D_L01_001D60E0, *(u16 *)(m + 0xB6), *(s16 *)(m + 0xB2));
                            } else {
                                reward = func_L01_004006C8(D_L01_001D60D8, *(u16 *)(m + 0xB6), *(s16 *)(m + 0xB2));
                            }
                            reward <<= D_001A4BE0.shift;
                            if (func_L01_0041A4F0()) {
                                reward = scale_00304C48(reward);
                            }
                            D_00142DE0.w44 += reward + bonus;
                            nx = idx - 1;
                        }
                    } else {
                        vu0_v4 dir;
                        LavaDamageRecord hit;
                        vec_sub_ba(&dir, D_L01_001EAA00.w18 + 0x10, self + 0x10);
                        func_0038CF68(&dir, &dir, 1.0f);
                        func_0038CF68(&hit, &hit, 1.0f);
                        hitdesc_00304C48(&hit, self, &dir, row_00304C48(0x11)->f6C);
                        hit.v0 = *(vu0_q *)&dir;
                        ((f32 *)&hit.v0)[3] = 5627.925f;
                        hit.w20 = 1;
                        hit.b18 = 9;
                        hit.b19 = 1;
                        hit.h1A = *(u16 *)(D_L01_001EAA00.w18 + 0xAA);
                        func_L01_00446978(D_L01_001EAA00.w18, &hit);
                        if (s->sound_cooldown == 0) {
                            if (row_00304C48(0x11)->b1 >= 4) {
                                s->sound_cooldown = 8;
                                func_L01_004AAC98(1, 0, self, 0xC59);
                            } else {
                                s->sound_cooldown = 8;
                                func_L01_004AAC98(1, 0, self, 0x5C9);
                            }
                        }
                        n = func_003D4D00(D_L01_001EAA00.w18 + 0x10, 0x10, self, 0, 1.5f);
                        if (s->sound_cooldown == 0) {
                            if (row_00304C48(0x11)->b1 >= 4) {
                                s->sound_cooldown = 8;
                                func_L01_004AAC98(1, 0, self, 0xC59);
                            } else {
                                s->sound_cooldown = 8;
                                func_L01_004AAC98(1, 0, self, 0x5C9);
                            }
                        }
                        nx = idx - 1;
                        for (k = 0; k < n; k++) {
                            if (D_L01_001EEA80[k] != D_001A4BE0.x25C0) {
                                vec_sub_ab(&dir, D_L01_001EEA80[k] + 0x10, self + 0x10);
                                func_0038CF68(&dir, &dir, 1.0f);
                                func_0038CF68(&hit, &hit, 1.0f);
                                hitdesc_00304C48(&hit, self, &dir, row_00304C48(0x11)->f70);
                                hit.v0 = *(vu0_q *)&dir;
                                ((f32 *)&hit.v0)[3] = 5627.925f;
                                hit.w20 = 1;
                                hit.b18 = 9;
                                hit.b19 = 1;
                                hit.h1A = *(u16 *)(D_L01_001EEA80[k] + 0xAA);
                                func_L01_00446978(D_L01_001EEA80[k], &hit);
                                if (s->sound_cooldown == 0) {
                                    if (row_00304C48(0x11)->b1 >= 4) {
                                        s->sound_cooldown = 8;
                                        func_L01_004AAC98(1, 0, self, 0xC59);
                                    } else {
                                        s->sound_cooldown = 8;
                                        func_L01_004AAC98(1, 0, self, 0x5C9);
                                    }
                                }
                            }
                        }
                    }
                } else {
                    nx = idx - 1;
                    if (func_0013D3E0() % 11 == 0) {
                        func_L01_00306628((s32)self, &D_L01_001EAA00.v20.x, &v10, &v30);
                    }
                }
            } else {
                func_L01_004C7D40(e, &e->vel, 0.006f);
                nx = idx - 1;
            }
        } else {
            nx = idx - 1;
        }
        vec_add_ab(e, e, &e->vel);
        idx = nx;
        if (nx < 0) idx = 0x22;
        if (func_0013D3E0() % 7 == 0) {
            func_0038CF68(&v10, &e->vel, 0.05f);
            func_L01_00305970(self, e, &e->vel);
        }
        if (func_0013D3E0() % 22 == 0) {
            func_0038CF68(&v10, &e->vel, 0.05f);
            if (row_00304C48(0x11)->b1 >= 4) {
                if ((func_0013D3E0() & 1) != 0) {
                    s32 color = (func_00382498(0x40, 0x64) << 16) | 0x64004040;
                    f32 size = func_003824E0(0.1f, 0.2f) * 210000.0f;

                    func_L01_004739D8(e, &v10, color, size, 0xFF0A0A, (func_00382498(0x14, 0x50) * 5 + 2) / 5, 0);
                }
            } else {
                func_L01_00466F50(e, &v10, 0, -1.0f, 0.0f);
            }
        }
    }
}
