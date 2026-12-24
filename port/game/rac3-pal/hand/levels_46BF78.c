/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A particle a tick, by hand: the 60 Hz patch makes the fade of its last ticks a division by 10. The
 * numbers are the 60 Hz ones (tables/pal60.tsv). */
#include "common.h"

extern s32 func_0038DBD8(s32, s32, f32);
extern void func_003C4C18(void *, f32);
extern u8 *func_L01_0046BD88(void *, u8, u8, u8, u8, u8, s32, f32, f32);
extern f32 func_0038CF38(void *, void *);
extern void func_0038CF68(void *, void *, f32);
extern void func_L01_00446A70(s32, s32, s32, void *, void *, f32);
extern s32 func_0013D3E0(void);
extern Vec4 D_001A4C60;
extern u8 *D_L01_00221180[];
extern u8 *D_L01_001E0278;

void func_L01_0046BF78(u8 *o)
{
    u8 *c = o + 0x20;
    u8 *h;
    u8 *hp;
    vu0_v4 t;
    f32 f;
    f32 sc;
    s32 i;
    s32 r;

    switch (c[0x14]) {
    case 0:
        *(s32 *)(o + 4) = func_0038DBD8(0xFF4080FF, 0, ((f32)c[0x11] - (f32)*(s16 *)(o + 0xA)) / (f32)c[0x11]);
        if (func_0038CB00((s16 *)(o + 0xA)) == 0) {
            return;
        }
        if (c[0x10] == 1) {
            func_003CD250((Obj *)o);
            return;
        }
        c[0x14] = 1;
        *(s16 *)(o + 0xA) = c[0x12];
        return;
    case 1:
        i = 0;
        if (c[0x13] != 0) {
            do {
                t = *(vu0_v4 *)(o + 0x10);
                func_003C4C18(&t, 0.05f);
                sc = 1.0f;
                if (*(s16 *)(o + 0xA) < 10) {
                    sc = (f32)*(s16 *)(o + 0xA) / 10.0f;
                }
                i++;
                func_L01_0046BD88(&t, 2, c[0x11], c[0x12], c[0x13], c[0x15], *(s32 *)(c + 0x18), *(f32 *)(c + 0x1C), sc);
            } while (i < c[0x13]);
        }
        if (func_0038CB00((s16 *)(o + 0xA)) != 0) {
            func_003CD250((Obj *)o);
        }
        if (func_0038CF38(o + 0x10, (u8 *)&D_001A4C60) < 0.3f) {
            hp = (u8 *)&D_001A4C60;
            h = hp - 0x80;
            if (*(f32 *)(h + 0x88) < *(f32 *)(o + 0x18) + 1.2f) {
                vec_sub_ab(&t, hp, o + 0x10);
                func_0038CF68(&t, &t, 1.0f);
                t.z = 1.0f;
                func_L01_00446A70(*(s32 *)(h + 0x25C0), *(s32 *)(c + 0x18), 1, o + 0x10, &t, *(f32 *)(c + 0x1C));
            }
        }
        return;
    case 2:
        vec_add_ab(o + 0x10, o + 0x10, o + 0x20);
        f = ((f32)c[0x15] - (f32)*(s16 *)(o + 0xA)) / (f32)c[0x15];
        *(s32 *)(o + 4) = func_0038DBD8((c[0x16] << 24) | 0x4060, 0x8FAFFF, f);
        if (f < 0.6f) {
            *(f32 *)(o + 0xC) = *(f32 *)(o + 0xC) + 9030.0f;
        } else {
            *(f32 *)(o + 0xC) = *(f32 *)(o + 0xC) - 16800.0f;
        }
        r = func_0013D3E0();
        o[2] = D_L01_00221180[0][r & 7];
        if (((o - D_L01_001E0278) >> 6) & 1) {
            o[8] = o[8] + 1;
        } else {
            o[8] = o[8] - 1;
        }
        if (func_0038CB00((s16 *)(o + 0xA)) != 0) {
            func_003CD250((Obj *)o);
        }
        return;
    }
}
