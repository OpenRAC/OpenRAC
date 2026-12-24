/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The 60 Hz patch divides by 5 in the seven waits its macro makes. The numbers are the 60 Hz ones (tables/pal60.tsv). */
#include "common.h"

extern f32 D_L28_001DDDC0;
__asm__(".extern D_L28_001DDDC0, 4");
extern f32 D_L28_001DDDC4;
__asm__(".extern D_L28_001DDDC4, 4");
extern f32 D_L28_001DDDC8;
__asm__(".extern D_L28_001DDDC8, 4");
extern f32 D_L28_001DDDCC;
__asm__(".extern D_L28_001DDDCC, 4");
extern f32 D_L28_001DDDD0;
__asm__(".extern D_L28_001DDDD0, 4");
extern f32 D_L28_001DDDD4;
__asm__(".extern D_L28_001DDDD4, 4");
extern s32 D_L28_001DDDD8;
__asm__(".extern D_L28_001DDDD8, 4");
extern f32 D_L28_001DDDDC;
__asm__(".extern D_L28_001DDDDC, 4");
extern f32 D_L28_001DDDE0;
__asm__(".extern D_L28_001DDDE0, 4");
extern f32 D_L28_001DDDE4;
__asm__(".extern D_L28_001DDDE4, 4");
extern f32 D_L28_001DDDE8;
__asm__(".extern D_L28_001DDDE8, 4");
extern f32 D_L28_001DDDEC;
__asm__(".extern D_L28_001DDDEC, 4");
extern s32 D_L28_001DDDF4;
__asm__(".extern D_L28_001DDDF4, 4");
extern s32 D_L28_001DDDF8;
__asm__(".extern D_L28_001DDDF8, 4");
extern s32 D_L28_001DDDFC;
__asm__(".extern D_L28_001DDDFC, 4");
extern s32 D_L28_001DDE00;
__asm__(".extern D_L28_001DDE00, 4");
extern f32 D_L28_001DDE04;
__asm__(".extern D_L28_001DDE04, 4");
extern f32 D_L28_001DDE08;
__asm__(".extern D_L28_001DDE08, 4");
extern f32 D_L28_001DDE0C;
__asm__(".extern D_L28_001DDE0C, 4");
extern f32 D_L28_001DDE10;
__asm__(".extern D_L28_001DDE10, 4");
extern f32 D_L28_001DDE14;
__asm__(".extern D_L28_001DDE14, 4");
extern f32 D_L28_001DDE18;
__asm__(".extern D_L28_001DDE18, 4");
extern f32 D_L28_001DDE1C;
__asm__(".extern D_L28_001DDE1C, 4");
extern f32 D_L28_001DDE20;
__asm__(".extern D_L28_001DDE20, 4");
extern f32 D_L28_001DDE24;
__asm__(".extern D_L28_001DDE24, 4");
extern f32 D_L28_001DDE28;
__asm__(".extern D_L28_001DDE28, 4");
extern s32 D_L28_001DDE2C;
__asm__(".extern D_L28_001DDE2C, 4");
extern s32 D_L28_001DDE30;
__asm__(".extern D_L28_001DDE30, 4");
extern s32 D_L28_001DDE34;
__asm__(".extern D_L28_001DDE34, 4");
extern s32 D_L28_001DDE38;
__asm__(".extern D_L28_001DDE38, 4");
extern s32 D_L28_001DDE3C;
__asm__(".extern D_L28_001DDE3C, 4");
extern s32 D_L28_001DDE40;
__asm__(".extern D_L28_001DDE40, 4");
extern s32 D_L28_001DDE44;
__asm__(".extern D_L28_001DDE44, 4");
extern s32 D_L28_001DDE48;
__asm__(".extern D_L28_001DDE48, 4");
extern s32 D_L28_001DDE4C;
__asm__(".extern D_L28_001DDE4C, 4");
extern s32 D_L28_001DDE50;
__asm__(".extern D_L28_001DDE50, 4");
extern f32 D_L28_001DDE54;
__asm__(".extern D_L28_001DDE54, 4");
extern f32 D_L28_001DDE58;
__asm__(".extern D_L28_001DDE58, 4");
extern f32 D_L28_001DDE5C;
__asm__(".extern D_L28_001DDE5C, 4");
extern f32 D_L28_001DDE60;
__asm__(".extern D_L28_001DDE60, 4");
extern f32 D_L28_001DDE64;
__asm__(".extern D_L28_001DDE64, 4");
extern f32 D_L28_001DDE68;
__asm__(".extern D_L28_001DDE68, 4");
extern f32 D_L28_001DDE6C;
__asm__(".extern D_L28_001DDE6C, 4");
extern f32 D_L28_001DDE70;
__asm__(".extern D_L28_001DDE70, 4");
extern f32 D_L28_001DDE74;
__asm__(".extern D_L28_001DDE74, 4");
extern f32 D_L28_001DDE78;
__asm__(".extern D_L28_001DDE78, 4");
extern s32 D_L28_001DDE7C;
__asm__(".extern D_L28_001DDE7C, 4");
extern s32 D_L28_001DDE80;
__asm__(".extern D_L28_001DDE80, 4");
extern s32 D_L28_001DDE84;
__asm__(".extern D_L28_001DDE84, 4");
extern s32 D_L28_001DDE88;
__asm__(".extern D_L28_001DDE88, 4");
extern s32 D_L28_001DDE8C;
__asm__(".extern D_L28_001DDE8C, 4");
extern s32 D_L28_001DDE90;
__asm__(".extern D_L28_001DDE90, 4");
extern s32 D_L28_001DDE94;
__asm__(".extern D_L28_001DDE94, 4");
extern s32 D_L28_001DDE98;
__asm__(".extern D_L28_001DDE98, 4");
extern f32 D_L28_001DDE9C;
__asm__(".extern D_L28_001DDE9C, 4");
extern s32 D_L28_001DDEA0;
__asm__(".extern D_L28_001DDEA0, 4");
extern s32 D_L28_001DDEA4;
__asm__(".extern D_L28_001DDEA4, 4");
extern f32 D_L28_001DDEA8;
__asm__(".extern D_L28_001DDEA8, 4");
extern f32 D_L28_001DDEAC;
__asm__(".extern D_L28_001DDEAC, 4");
extern f32 D_L28_001DDEB0;
__asm__(".extern D_L28_001DDEB0, 4");
extern f32 D_L28_001DDEB4;
__asm__(".extern D_L28_001DDEB4, 4");
extern f32 D_L28_001DDEB8;
__asm__(".extern D_L28_001DDEB8, 4");
extern f32 D_L28_001DDEBC;
__asm__(".extern D_L28_001DDEBC, 4");


extern u8 *D_L28_001DEC9C;
__asm__(".extern D_L28_001DEC9C, 16");
extern s32 D_L28_001DE840;
extern s32 D_L28_001E8298[];
extern u8 *D_001A73E8[];
extern u8 D_001A4BE0[];

extern s32 func_L28_0039CCD8(u8 *);
extern void func_L08_003A0D40(void *);
extern void func_L28_0039D280(u8 *);
extern void func_003C2880(void *);
extern s32 func_00382468(s32);
extern s32 func_00382498(s32, s32);
extern f32 func_00382538(void);
extern f32 func_003824E0(f32, f32);
extern void func_L01_004450F0(void *, s32, s32);
extern s32 func_L01_004561B8(void *);
extern s32 func_L01_0045D218(void *, void *);
extern void func_003C3A10(void *, s32, s32, s32);
extern void func_0038CF68(void *, void *, f32);
extern f32 func_0038CE68(void *, void *);
extern void func_0038CE90(void *, void *, void *);
extern void func_0038CE20(void *, void *, f32);
extern f32 func_0038CF38(void *, void *);
extern s32 func_003A52A0(s32, s32, void *);
extern f32 func_0038D098(f32);
extern f32 func_0038D0B0(f32);
extern f32 func_0038D160(f32, f32);
extern f32 func_0038DBA0(f32, f32);
extern void func_0038D890(void *, void *, void *, f32);
extern void func_L01_0045BD78(void *, f32, f32, f32, f32);
extern f32 func_L01_004395E0(void *);
extern void func_L01_004468C8(u8 *, s32, f32, s32, f32, f32, s32, s32, s32);
extern s32 func_L01_003FB640(void *, s32, void *, f32);
extern void func_L01_00446780(u8 *, void *, s32, s32, s32, s32, f32, f32, f32);
extern void func_003C4C18(void *, f32);
extern s32 func_0038DBD8(f32, u32, u32);
extern void func_L01_004739D8(void *, void *, s32, s32, s16, u8, f32);
extern s32 func_L01_00463378(void *, void *, void *, s32, s32, s32, s32, s32, s32);

static inline f32 fmin_0039BA28_own(f32 a, f32 b) {
    if (a < b) return a;
    return b;
}
static inline f32 fmin2_0039BA28_own(f32 a, f32 b) {
    return a < b ? a : b;
}
#define FRAMES_own(x) (((x) * 5 + 2) / 5)
#define U8_own(p, o) (((struct { u8 _p[o]; u8 v; } *)(p))->v)
#define U16_own(p, o) (((struct { u8 _p[o]; u16 v; } *)(p))->v)
#define S16_own(p, o) (((struct { u8 _p[o]; s16 v; } *)(p))->v)
#define S32_own(p, o) (((struct { u8 _p[o]; s32 v; } *)(p))->v)
#define F32_own(p, o) (((struct { u8 _p[o]; f32 v; } *)(p))->v)

void func_L28_0039BA28(u8 *self) {
    V4_0039BA28 v;
    V4_0039BA28 a;
    V4_0039BA28 b;
    V4_0039BA28 c;
    V4_0039BA28 n;
    u8 *st = *(u8 **)(self + 0x68);
    u8 *m;
    s32 idx;
    s32 i, j, k, n6, n8;
    f32 f, g, f6, f9, save;

    if (func_L28_0039CCD8(self) != 0) {
        func_L08_003A0D40(self);
        func_003C2880(self);
        return;
    }

    switch (self[0x20]) {
    case 1:
        if (S32_own(st, 0x1BC) == 2) {
            func_L01_004450F0(self, 2, -1);
            break;
        }
        idx = S32_own(st, 0x1B0);
        if (idx != -1) {
            m = D_L28_001DEC9C + (idx << 8);
            if (m == 0 || m[0x20] == 0xFE || m[0x20] == 0xFD) {
                if (func_00382468(0x3c) == 0) {
                    func_L01_004450F0(self, 2, -1);
                    break;
                }
            }
        } else if (S32_own(st, 0x1B8) != idx) {
            m = D_L28_001DEC9C + (S32_own(st, 0x1B8) << 8);
            if (m == 0 || m[0x20] == 0xFE || m[0x20] == 0xFD) {
                if (func_00382468(0x3c) == 0) {
                    func_L01_004450F0(self, 2, -1);
                    break;
                }
            }
        } else if (S16_own(st, 0x174) == 1) {
            if (func_00382468(0x3c) == 0) {
                func_L01_004450F0(self, 2, -1);
                break;
            }
        }
        break;
    case 2:
        if (func_L01_004561B8(self) != 0) {
            u8 *o = *(u8 **)(self + 0x24);
            U16_own(self, 0x34) &= ~0x41;
            U16_own(self, 0x34) |= U16_own(o, 0x44) & 0x1000;
            S32_own(self, 0x98) = S32_own(o, 0x10);
            if (self[0x43] != 2) {
                func_003C3A10(self, 2, 0, 10);
            }
            S16_own(st, 0x36) = 0x28;
            F32_own(self, 0xC0) = 1.0f;
            S32_own(self, 0xC4) = 0;
            S32_own(self, 0xC8) = 0;
            vec_sub_ba(&v, st + 0x160, self + 0x10);
            func_0038CF68(&v, &v, 1.0f);
            if (abs_asm(func_0038CE68(&v, self + 0xE0) < 0.9f)) {
                *(q_0039BA28 *)(self + 0xC0) = *(q_0039BA28 *)&v;
            }
            func_0038CE90(self + 0xD0, self + 0xE0, self + 0xC0);
            func_0038CF68(self + 0xD0, self + 0xD0, 1.0f);
            func_0038CE90(self + 0xC0, self + 0xD0, self + 0xE0);
            func_0038CF68(self + 0xC0, self + 0xC0, 1.0f);
            F32_own(st, 0x1C8) = F32_own(self, 0x2C);
            func_003A52A0(6, 0, self);
        }
        func_L01_0045D218(self, self + 0x10);
        F32_own(self, 0x2C) = fmin2_0039BA28_own(F32_own(st, 0x1C8) * (f32)U16_own(self, 0x96) / 30.0f, F32_own(st, 0x1C8));
        if (self[0x60] & 2) {
            func_L01_004450F0(self, 3, -1);
            if (self[0x43] != 1) {
                func_003C3A10(self, 1, 0, 10);
            }
            F32_own(self, 0x2C) = F32_own(st, 0x1C8);
        }
        break;
    case 3:
        if (func_L01_004561B8(self) != 0) {
            if (self[0x42] != 1 && self[0x43] != 1) {
                func_003C3A10(self, 1, 0, 10);
            }
        }
        func_L01_0045D218(self, self + 0x10);
        if (S16_own(st, 0x174) == 1 && (func_00382468(0x3c) == 0 || U16_own(self, 0x96) > 0x3c)) {
            func_L01_004450F0(self, 6, -1);
            break;
        }
        if (S32_own(st, 0x1C0) != 0 && (func_00382468(0x1e) == 0 || U16_own(self, 0x96) > 0x1e)) {
            func_L01_004450F0(self, 5, -1);
            S32_own(st, 0x1C0) = 0;
        }
        break;
    case 4:
        if (func_L01_004561B8(self) != 0) {
            f32 ang4, r4;
            if (self[0x42] != 0 && self[0x43] != 0) {
                func_003C3A10(self, 0, 0, 10);
            }
            ang4 = func_00382538();
            r4 = func_003824E0(4.0f, 8.0f);
            qzero(st + 0x1A0);
            F32_own(st, 0x1A0) = func_0038D098(ang4) * r4;
            F32_own(st, 0x1A4) = func_0038D0B0(ang4) * r4;
            vec_add_ab(st + 0x1A0, st + 0x1A0, st + 0x190);
            func_L01_0045BD78(self, D_L28_001DDDC4 * 0.5f * 0.000277777785f, D_L28_001DDDC0 * 0.5f * 0.0166666675f,
                              0.00698131742f, 0.209439531f);
        }
        func_0038CF68(&a, self + 0xC0, 3.0f);
        vec_add_ba(&v, self + 0x10, &a);
        func_L01_0045D218(self, &v);
        f = func_0038D160(F32_own(st, 0x1A0) - F32_own(self, 0x10), F32_own(st, 0x1A4) - F32_own(self, 0x14));
        if (func_0038DBA0(F32_own(self, 0xF8), f) > 0.17453292f) {
            func_0038D890(self + 0xC0, self + 0xC0, self + 0xE0, 0.0756309405f);
            func_0038D890(self + 0xD0, self + 0xD0, self + 0xE0, 0.0756309405f);
            F32_own(self, 0xF8) = func_0038D160(F32_own(self, 0xC0), F32_own(self, 0xC4));
        }
        if (func_0038CF38(self + 0x10, st + 0x1A0) < 0.75f) {
            func_L01_004450F0(self, 4, -1);
        }
        if (S16_own(st, 0x174) == 1 || (((D_L28_001DDDF4) * 5 + 2) / 5) < U16_own(self, 0x96)) {
            func_L01_004450F0(self, 3, -1);
        }
        break;
    case 5:
        if (func_L01_004561B8(self) != 0) {
            if (self[0x42] != 1 && self[0x43] != 1) {
                func_003C3A10(self, 1, 0, 10);
            }
        }
        func_L01_0045D218(self, self + 0x10);
        if (S16_own(st, 0x174) == 1) {
            func_L01_004450F0(self, 6, -1);
            break;
        }
        if ((((D_L28_001DDDF8) * 5 + 2) / 5) < U16_own(self, 0x96) && func_00382468(0x64) == 0) {
            func_L01_004450F0(self, 3, -1);
        }
        break;
    case 6:
        if (func_L01_004561B8(self) != 0) {
            if (self[0x43] != 0) {
                func_003C3A10(self, 0, 0, 10);
            }
            self[0xBC] = 0;
            func_L01_0045BD78(self, D_L28_001DDDC4 * 0.000277777785f, D_L28_001DDDC0 * 0.0166666675f, 0.00698131742f,
                              0.209439531f);
        }
        if (self[0xBC] == 0) {
            func_L01_0045D218(self, st + 0x160);
            F32_own(self, 0xF8) = func_0038D160(F32_own(self, 0xC0), F32_own(self, 0xC4));
            if (func_00382468((((D_L28_001DDDFC) * 5 + 2) / 5)) == 0) {
                func_L01_004450F0(self, 7, -1);
            }
            vec_sub_ba(&v, st + 0x160, self + 0x10);
            func_0038CF68(&v, &v, 1.0f);
            f6 = func_0038CE68(&v, self + 0xC0);
            if (func_0038CF38(self + 0x10, st + 0x160) < D_L28_001DDDC8 && D_L28_001DDDCC < f6) {
                self[0xBC] = 1;
                if (self[0x43] != 4) {
                    func_003C3A10(self, 4, 0, 10);
                }
                func_L01_0045BD78(self, D_L28_001DDDD4 * 0.000277777785f, D_L28_001DDDD0 * 0.0166666675f,
                                  0.00698131742f, 0.209439531f);
            }
        } else if (self[0xBC] == 1) {
            if (func_L01_004395E0(self) > 11.0f && func_L01_004395E0(self) < 18.0f && self[0x42] == 4 &&
                func_0038CF38(self + 0x10, st + 0x160) > 1.75f) {
                save = F32_own(st, 0xA4);
                S32_own(st, 0xA4) = 0;
                for (n6 = 0; n6 < D_L28_001DDDD8; n6++) {
                    vec_sub_ba(&v, st + 0x160, self + 0x10);
                    func_0038CE20(&v, &v, 1.0f / (f32)D_L28_001DDDD8);
                    vec_add_ba(&a, self + 0x10, &v);
                    func_L01_0045D218(self, &a);
                    S32_own(st, 0x12C) = D_L28_001DE840 - 1;
                }
                F32_own(st, 0xA4) = save;
                {
                    u8 *h = D_001A4BE0;
                    func_L01_004468C8(self, 0, 1.1f, S32_own(st, 0x170) == S32_own(h, 0x25C0) ? 1 : 0x10001, 3.0f, 1.5f, 0, 1, 0);
                }
            }
            if (self[0x60] & 2) {
                if (D_001A73E8[0] == self) {
                    func_L01_004450F0(self, 7, -1);
                } else {
                    func_L01_004450F0(self, 6, -1);
                }
            }
        }
        if (S16_own(st, 0x174) != 1) {
            func_L01_004450F0(self, 4, -1);
        }
        break;
    case 7:
        if (func_L01_004561B8(self) != 0 && self[0x43] != 3) {
            func_003C3A10(self, 3, 7, 6);
        }
        func_L01_0045D218(self, self + 0x10);
        if (self[0x60] & 2) {
            func_L01_004450F0(self, self[0x94], -1);
        }
        break;
    case 8:
        if (func_L01_004561B8(self) != 0) {
            if (self[0x43] != 3) {
                func_003C3A10(self, 3, 6, 3);
            }
            func_L01_0045BD78(self, D_L28_001DDDE4 * 0.000277777785f, D_L28_001DDDE0 * 0.0166666675f, 0.00698131742f,
                              0.209439531f);
            S32_own(st, 0xA8) |= 0x10;
            F32_own(self, 0x48) = D_L28_001DDDDC;
            v = *(V4_0039BA28 *)(self + 0xE0);
            for (n8 = 0; n8 < D_L28_001DDE00; n8++) {
                f32 ang, r, z, s, g;
                s32 c1, c2;
                ang = func_00382538();
                r = func_003824E0(D_L28_001DDE10, D_L28_001DDE14);
                z = func_003824E0(D_L28_001DDE18, D_L28_001DDE1C);
                qzero(&b);
                b.x += func_0038D098(ang) * (r * 0.0166666675f);
                b.y += func_0038D0B0(ang) * (r * 0.0166666675f);
                func_0038CF68(&n, &v, z * 0.0166666675f);
                vec_add_ba(&b, &b, &n);
                c = b;
                func_0038CF68(&n, &v, -(D_L28_001DDE20 * 0.000277777785f) * (f32)(((D_L28_001DDE40) * 5 + 2) / 5));
                vec_add_ab(&c, &c, &n);
                s = func_003824E0(0.5f, 1.5f);
                b.w = s * D_L28_001DDE24;
                c.w = s * D_L28_001DDE28;
                func_0038CF68(&a, &v, D_L28_001DDE04);
                vec_add_ba(&a, &a, self + 0x10);
                func_003C4C18(&a, D_L28_001DDE08);
                func_003C4C18(&c, D_L28_001DDE0C * 0.0166666675f);
                c1 = func_0038DBD8(func_003824E0(0.0f, 1.0f), D_L28_001DDE2C, D_L28_001DDE34);
                c2 = func_0038DBD8(func_003824E0(0.0f, 1.0f), D_L28_001DDE30, D_L28_001DDE38);
                g = func_003824E0((f32)D_L28_001DDE44, (f32)D_L28_001DDE48);
                func_L01_00463378(&a, &b, &c, c1, c2, (((D_L28_001DDE3C) * 5 + 2) / 5), (((D_L28_001DDE40) * 5 + 2) / 5),
                                  (s32)((g * 1.0f + 0.0f) / 1.0f), -1);
            }
        }
        func_0038CF68(&a, self + 0xC0, -3.0f);
        vec_add_ba(&v, self + 0x10, &a);
        func_L01_0045D218(self, &v);
        func_0038CF68(&b, self + 0xE0, D_L28_001DDDEC);
        vec_add_ab(&b, &b, self + 0x10);
        if (func_L01_003FB640(&b, 0, self, D_L28_001DDDE8) != 0) {
            S32_own(st, 0xA8) &= ~0x10;
            func_L01_00446780(self, &b, 0x10000, 0, 1, 0, D_L28_001DDDE8, 5.0f, 1.0f);
            func_L01_004450F0(self, 9, -1);
        }
        if ((self[0x60] & 2) || func_00382468((s32)((60.0f / D_L28_001DDDDC * 1.0f + 0.0f) / 1.0f)) == 0) {
            S32_own(st, 0xA8) &= ~0x10;
            func_L01_004450F0(self, 9, -1);
        }
        break;
    case 9:
        func_L08_003A0D40(self);
        v = *(V4_0039BA28 *)(self + 0xE0);
        for (i = 0; i < D_L28_001DDE98; i++) {
            func_0038CF68(&a, &v, func_003824E0(D_L28_001DDEA8, D_L28_001DDEAC) * 0.0166666675f);
            func_003C4C18(&a, D_L28_001DDEBC * 0.0166666675f);
            func_0038CF68(&b, &v, D_L28_001DDE9C);
            vec_add_ab(&b, &b, self + 0x10);
            func_003C4C18(&b, D_L28_001DDEB8);
            f9 = func_003824E0(D_L28_001DDEB0, D_L28_001DDEB4) * 210000.0f;
            func_L01_004739D8(&b, &a, D_L28_001DDEA0, D_L28_001DDEA4, (((func_00382498(0x78, 0xF0)) * 5 + 2) / 5), 0, f9);
        }
        for (j = 0; j < D_L28_001DDE4C; j++) {
            f32 ang, r, z;
            a = *(V4_0039BA28 *)(self + 0x10);
            func_003C4C18(&a, D_L28_001DDE54);
            ang = func_00382538();
            r = func_003824E0(D_L28_001DDE60, D_L28_001DDE64);
            z = func_003824E0(D_L28_001DDE68, D_L28_001DDE6C);
            qzero(&b);
            b.x += func_0038D098(ang) * (r * 0.0166666675f);
            b.y += func_0038D0B0(ang) * (r * 0.0166666675f);
            b.z += z * 0.0166666675f;
            c = b;
            c.z -= D_L28_001DDE70 * 0.000277777785f * (f32)(((D_L28_001DDE90) * 5 + 2) / 5);
            for (k = 0; k < D_L28_001DDE50; k++) {
                f32 s, g;
                s32 c1, c2;
                s = func_003824E0(0.5f, 1.5f);
                b.w = s * D_L28_001DDE74;
                c.w = s * D_L28_001DDE78;
                func_003C4C18(&a, D_L28_001DDE58);
                func_003C4C18(&c, D_L28_001DDE5C * 0.0166666675f);
                c1 = func_0038DBD8(func_003824E0(0.0f, 1.0f), D_L28_001DDE7C, D_L28_001DDE84);
                c2 = func_0038DBD8(func_003824E0(0.0f, 1.0f), D_L28_001DDE80, D_L28_001DDE88);
                g = (f32)D_L28_001DDE94;
                g = func_003824E0(g * 0.5f, g * 2.5f);
                func_L01_00463378(&a, &b, &c, c1, c2, (((D_L28_001DDE8C) * 5 + 2) / 5), (((D_L28_001DDE90) * 5 + 2) / 5),
                                  (s32)((g * 1.0f + 0.0f) / 1.0f), -1);
            }
        }
        func_003C2880(self);
        return;
    }
    func_L28_0039D280(self);
}
