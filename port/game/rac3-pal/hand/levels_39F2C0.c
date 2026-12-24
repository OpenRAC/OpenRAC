/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* By hand: the numbers inside the burst macro have no literal numbers; the patch changes 0.02, 0.0004 and
 * the (x*5+2)/6 divisors there too. The numbers are the 60 Hz ones (tables/pal60.tsv). */
#include "common.h"

extern f32 D_L28_001DE040;
__asm__(".extern D_L28_001DE040, 4");
extern f32 D_L28_001DE044;
__asm__(".extern D_L28_001DE044, 4");
extern f32 D_L28_001DE048;
__asm__(".extern D_L28_001DE048, 4");
extern f32 D_L28_001DE04C;
__asm__(".extern D_L28_001DE04C, 4");
extern f32 D_L28_001DE050;
__asm__(".extern D_L28_001DE050, 4");
extern f32 D_L28_001DE054;
__asm__(".extern D_L28_001DE054, 4");
extern s32 D_L28_001DE058;
__asm__(".extern D_L28_001DE058, 4");
extern s32 D_L28_001DE074;
__asm__(".extern D_L28_001DE074, 4");
extern s32 D_L28_001DE078;
__asm__(".extern D_L28_001DE078, 4");
extern s32 D_L28_001DE07C;
__asm__(".extern D_L28_001DE07C, 4");
extern s32 D_L28_001DE080;
__asm__(".extern D_L28_001DE080, 4");
extern f32 D_L28_001DE084;
__asm__(".extern D_L28_001DE084, 4");
extern f32 D_L28_001DE088;
__asm__(".extern D_L28_001DE088, 4");
extern f32 D_L28_001DE08C;
__asm__(".extern D_L28_001DE08C, 4");
extern f32 D_L28_001DE090;
__asm__(".extern D_L28_001DE090, 4");
extern f32 D_L28_001DE094;
__asm__(".extern D_L28_001DE094, 4");
extern f32 D_L28_001DE098;
__asm__(".extern D_L28_001DE098, 4");
extern f32 D_L28_001DE09C;
__asm__(".extern D_L28_001DE09C, 4");
extern f32 D_L28_001DE0A0;
__asm__(".extern D_L28_001DE0A0, 4");
extern f32 D_L28_001DE0A4;
__asm__(".extern D_L28_001DE0A4, 4");
extern f32 D_L28_001DE0A8;
__asm__(".extern D_L28_001DE0A8, 4");
extern s32 D_L28_001DE0AC;
__asm__(".extern D_L28_001DE0AC, 4");
extern s32 D_L28_001DE0B0;
__asm__(".extern D_L28_001DE0B0, 4");
extern s32 D_L28_001DE0B4;
__asm__(".extern D_L28_001DE0B4, 4");
extern s32 D_L28_001DE0B8;
__asm__(".extern D_L28_001DE0B8, 4");
extern s32 D_L28_001DE0BC;
__asm__(".extern D_L28_001DE0BC, 4");
extern s32 D_L28_001DE0C0;
__asm__(".extern D_L28_001DE0C0, 4");
extern s32 D_L28_001DE0C4;
__asm__(".extern D_L28_001DE0C4, 4");
extern s32 D_L28_001DE0C8;
__asm__(".extern D_L28_001DE0C8, 4");
extern s32 D_L28_001DE0CC;
__asm__(".extern D_L28_001DE0CC, 4");
extern s32 D_L28_001DE0D0;
__asm__(".extern D_L28_001DE0D0, 4");
extern f32 D_L28_001DE0D4;
__asm__(".extern D_L28_001DE0D4, 4");
extern f32 D_L28_001DE0D8;
__asm__(".extern D_L28_001DE0D8, 4");
extern f32 D_L28_001DE0DC;
__asm__(".extern D_L28_001DE0DC, 4");
extern f32 D_L28_001DE0E0;
__asm__(".extern D_L28_001DE0E0, 4");
extern f32 D_L28_001DE0E4;
__asm__(".extern D_L28_001DE0E4, 4");
extern f32 D_L28_001DE0E8;
__asm__(".extern D_L28_001DE0E8, 4");
extern f32 D_L28_001DE0EC;
__asm__(".extern D_L28_001DE0EC, 4");
extern f32 D_L28_001DE0F0;
__asm__(".extern D_L28_001DE0F0, 4");
extern f32 D_L28_001DE0F4;
__asm__(".extern D_L28_001DE0F4, 4");
extern f32 D_L28_001DE0F8;
__asm__(".extern D_L28_001DE0F8, 4");
extern s32 D_L28_001DE0FC;
__asm__(".extern D_L28_001DE0FC, 4");
extern s32 D_L28_001DE100;
__asm__(".extern D_L28_001DE100, 4");
extern s32 D_L28_001DE104;
__asm__(".extern D_L28_001DE104, 4");
extern s32 D_L28_001DE108;
__asm__(".extern D_L28_001DE108, 4");
extern s32 D_L28_001DE10C;
__asm__(".extern D_L28_001DE10C, 4");
extern s32 D_L28_001DE110;
__asm__(".extern D_L28_001DE110, 4");
extern s32 D_L28_001DE114;
__asm__(".extern D_L28_001DE114, 4");
extern s32 D_L28_001DE118;
__asm__(".extern D_L28_001DE118, 4");
extern f32 D_L28_001DE11C;
__asm__(".extern D_L28_001DE11C, 4");
extern s32 D_L28_001DE120;
__asm__(".extern D_L28_001DE120, 4");
extern s32 D_L28_001DE124;
__asm__(".extern D_L28_001DE124, 4");
extern f32 D_L28_001DE128;
__asm__(".extern D_L28_001DE128, 4");
extern f32 D_L28_001DE12C;
__asm__(".extern D_L28_001DE12C, 4");
extern f32 D_L28_001DE130;
__asm__(".extern D_L28_001DE130, 4");
extern f32 D_L28_001DE134;
__asm__(".extern D_L28_001DE134, 4");
extern f32 D_L28_001DE138;
__asm__(".extern D_L28_001DE138, 4");
extern f32 D_L28_001DE13C;
__asm__(".extern D_L28_001DE13C, 4");

extern u8* D_L28_001DEC9C;
__asm__(".extern D_L28_001DEC9C, 16");
extern s32 D_L28_001DE840;
extern s32 D_L28_001E8298[];
extern u8* D_001A73E8[];
extern u8 D_001A4BE0[];

extern s32 func_L28_003A0708(u8*);
extern void func_L28_003A0B60(u8*);
extern void func_L28_003A0DC0(u8*);
extern void func_003C2880(void*);
extern s32 func_00382468(s32);
extern s32 func_00382498(s32, s32);
extern f32 func_00382538(void);
extern f32 func_003824E0(f32, f32);
extern void func_L01_004450F0(void*, s32, s32);
extern s32 func_L01_004561B8(void*);
extern s32 func_L01_0045D218(void*, void*);
extern void func_003C3A10(void*, s32, s32, s32);
extern void func_0038CF68(void*, void*, f32);
extern f32 func_0038CE68(void*, void*);
extern void func_0038CE90(void*, void*, void*);
extern void func_0038CE20(void*, void*, f32);
extern f32 func_0038CF38(void*, void*);
extern s32 func_003A52A0(s32, s32, void*);
extern f32 func_0038D098(f32);
extern f32 func_0038D0B0(f32);
extern f32 func_0038D160(f32, f32);
extern f32 func_0038DBA0(f32, f32);
extern void func_0038D890(void*, void*, void*, f32);
extern void func_L01_0045BD78(void*, f32, f32, f32, f32);
extern f32 func_L01_004395E0(void*);
extern void func_L01_004468C8(u8*, s32, f32, s32, f32, f32, s32, s32, s32);
extern s32 func_L01_003FB640(void*, s32, void*, f32);
extern s32 func_L01_00454370(void*, void*);
extern void func_L01_004AA7E8(void*, s32);
extern void func_L01_00446780(u8*, void*, s32, s32, s32, s32, f32, f32, f32);
extern void func_003C4C18(void*, f32);
extern s32 func_0038DBD8(f32, u32, u32);
extern void func_L01_004739D8(void*, void*, s32, s32, s16, u8, f32);
extern s32 func_L01_00463378(void*, void*, void*, s32, s32, s32, s32, s32, s32);

static inline f32 fmin_0039F2C0_own(f32 a, f32 b) {
    if (a < b) {
        return a;
    }
    return b;
}

static inline f32 fmin2_0039F2C0_own(f32 a, f32 b) {
    return a < b ? a : b;
}

#define FRAMES_own(x) (((x) * 5 + 2) / 5)
#define U8_own(p, o)                                                                               \
    (((struct {                                                                                    \
         u8 _p[o];                                                                                 \
         u8 v;                                                                                     \
     }*)(p))                                                                                       \
         ->v)
#define U16_own(p, o)                                                                              \
    (((struct {                                                                                    \
         u8 _p[o];                                                                                 \
         u16 v;                                                                                    \
     }*)(p))                                                                                       \
         ->v)
#define S16_own(p, o)                                                                              \
    (((struct {                                                                                    \
         u8 _p[o];                                                                                 \
         s16 v;                                                                                    \
     }*)(p))                                                                                       \
         ->v)
#define S32_own(p, o)                                                                              \
    (((struct {                                                                                    \
         u8 _p[o];                                                                                 \
         s32 v;                                                                                    \
     }*)(p))                                                                                       \
         ->v)
#define F32_own(p, o)                                                                              \
    (((struct {                                                                                    \
         u8 _p[o];                                                                                 \
         f32 v;                                                                                    \
     }*)(p))                                                                                       \
         ->v)

#define BURST_0039F2C0_own(Pv, Pa, Pb, Pc, Pn)                                                     \
    (Pv) = *(V4_0039F2C0*)(self + 0xE0);                                                           \
    for (n8 = 0; n8 < D_L28_001DE080; n8++) {                                                      \
        f32 ang, r, z, s, g;                                                                       \
        s32 c1, c2;                                                                                \
        ang = func_00382538();                                                                     \
        r = func_003824E0(D_L28_001DE090, D_L28_001DE094);                                         \
        z = func_003824E0(D_L28_001DE098, D_L28_001DE09C);                                         \
        qzero(&(Pb));                                                                              \
        (Pb).x += func_0038D098(ang) * (r * 0.01666666753590107f);                                 \
        (Pb).y += func_0038D0B0(ang) * (r * 0.01666666753590107f);                                 \
        func_0038CF68(&(Pn), &(Pv), z * 0.01666666753590107f);                                     \
        vec_add_ba(&(Pb), &(Pb), &(Pn));                                                           \
        (Pc) = (Pb);                                                                               \
        func_0038CF68(                                                                             \
            &(Pn),                                                                                 \
            &(Pv),                                                                                 \
            -(D_L28_001DE0A0 * 0.00027777778450399637f) * (f32)(((D_L28_001DE0C0) * 5 + 2) / 5)    \
        );                                                                                         \
        vec_add_ab(&(Pc), &(Pc), &(Pn));                                                           \
        s = func_003824E0(0.5f, 1.5f);                                                             \
        (Pb).w = s * D_L28_001DE0A4;                                                               \
        (Pc).w = s * D_L28_001DE0A8;                                                               \
        func_0038CF68(&(Pa), &(Pv), D_L28_001DE084);                                               \
        vec_add_ba(&(Pa), &(Pa), self + 0x10);                                                     \
        func_003C4C18(&(Pa), D_L28_001DE088);                                                      \
        func_003C4C18(&(Pc), D_L28_001DE08C * 0.01666666753590107f);                               \
        c1 = func_0038DBD8(func_003824E0(0.0f, 1.0f), D_L28_001DE0AC, D_L28_001DE0B4);             \
        c2 = func_0038DBD8(func_003824E0(0.0f, 1.0f), D_L28_001DE0B0, D_L28_001DE0B8);             \
        g = func_003824E0((f32)D_L28_001DE0C4, (f32)D_L28_001DE0C8);                               \
        func_L01_00463378(                                                                         \
            &(Pa),                                                                                 \
            &(Pb),                                                                                 \
            &(Pc),                                                                                 \
            c1,                                                                                    \
            c2,                                                                                    \
            (((D_L28_001DE0BC) * 5 + 2) / 5),                                                      \
            (((D_L28_001DE0C0) * 5 + 2) / 5),                                                      \
            (s32)((g * 1.0f + 0.0f) / 1.0f),                                                       \
            -1                                                                                     \
        );                                                                                         \
    }

void func_L28_0039F2C0(u8* self) {
    V4_0039F2C0 v;
    V4_0039F2C0 a;
    V4_0039F2C0 b;
    V4_0039F2C0 c;
    V4_0039F2C0 n;
    V4_0039F2C0 w;
    u8* st = *(u8**)(self + 0x68);
    u8* m;
    s32 idx;
    s32 i, j, k, n6, r8;
    f32 f, g, f6, f9, save;

    if (func_L28_003A0708(self) != 0) {
        func_L28_003A0B60(self);
        func_003C2880(self);
        return;
    }

    switch (self[0x20]) {
        case 1:
            if (S32_own(st, 0x2FC) == 2) {
                func_L01_004450F0(self, 2, -1);
                break;
            }
            idx = S32_own(st, 0x2F0);
            if (idx != -1) {
                m = D_L28_001DEC9C + (idx << 8);
                if (m == 0 || m[0x20] == 0xFE || m[0x20] == 0xFD) {
                    if (func_00382468(0x3c) == 0) {
                        func_L01_004450F0(self, 2, -1);
                        break;
                    }
                }
            } else if (S32_own(st, 0x2F8) != idx) {
                m = D_L28_001DEC9C + (S32_own(st, 0x2F8) << 8);
                if (m == 0 || m[0x20] == 0xFE || m[0x20] == 0xFD) {
                    if (func_00382468(0x3c) == 0) {
                        func_L01_004450F0(self, 2, -1);
                        break;
                    }
                }
            } else if (S16_own(st, 0x234) == 1) {
                if (func_00382468(0x3c) == 0) {
                    func_L01_004450F0(self, 2, -1);
                    break;
                }
            }
            break;
        case 2:
            if (func_L01_004561B8(self) != 0) {
                u8* o = *(u8**)(self + 0x24);
                U16_own(self, 0x34) &= ~0x41;
                U16_own(self, 0x34) |= U16_own(o, 0x44) & 0x1000;
                S32_own(self, 0x98) = S32_own(o, 0x10);
                if (self[0x43] != 2) {
                    func_003C3A10(self, 2, 0, 10);
                }
                S16_own(st, 0x36) = 0x28;
                S32_own(self, 0xE0) = 0;
                S32_own(self, 0xE4) = 0;
                F32_own(self, 0xE8) = 1.0f;
                F32_own(self, 0xC0) = 1.0f;
                S32_own(self, 0xC4) = 0;
                S32_own(self, 0xC8) = 0;
                vec_sub_ba(&v, st + 0x220, self + 0x10);
                func_0038CF68(&v, &v, 1.0f);
                if (abs_asm(func_0038CE68(&v, self + 0xE0) < 0.9f)) {
                    *(q_0039F2C0*)(self + 0xC0) = *(q_0039F2C0*)&v;
                }
                func_0038CE90(self + 0xD0, self + 0xE0, self + 0xC0);
                func_0038CF68(self + 0xD0, self + 0xD0, 1.0f);
                func_0038CE90(self + 0xC0, self + 0xD0, self + 0xE0);
                func_0038CF68(self + 0xC0, self + 0xC0, 1.0f);
                F32_own(st, 0x308) = F32_own(self, 0x2C);
                func_003A52A0(6, 0, self);
            }
            func_L01_0045D218(self, self + 0x10);
            F32_own(self, 0x2C) = fmin2_0039F2C0_own(
                F32_own(st, 0x308) * (f32)U16_own(self, 0x96) / 30.0f, F32_own(st, 0x308)
            );
            if (self[0x60] & 2) {
                func_L01_004450F0(self, 3, -1);
                if (self[0x43] != 1) {
                    func_003C3A10(self, 1, 0, 10);
                }
                F32_own(self, 0x2C) = F32_own(st, 0x308);
            }
            break;
        case 3:
            if (func_L01_004561B8(self) != 0) {
                if (self[0x42] != 1 && self[0x43] != 1) {
                    func_003C3A10(self, 1, 0, 10);
                }
            }
            func_L01_0045D218(self, self + 0x10);
            if (S16_own(st, 0x234) == 1
                && (func_00382468(0x3c) == 0 || U16_own(self, 0x96) > 0x3c)) {
                func_L01_004450F0(self, 6, -1);
                break;
            }
            if (S32_own(st, 0x300) != 0
                && (func_00382468(0x1e) == 0 || U16_own(self, 0x96) > 0x1e)) {
                func_L01_004450F0(self, 5, -1);
                S32_own(st, 0x300) = 0;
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
                qzero(st + 0x2E0);
                F32_own(st, 0x2E0) = func_0038D098(ang4) * r4;
                F32_own(st, 0x2E4) = func_0038D0B0(ang4) * r4;
                vec_add_ab(st + 0x2E0, st + 0x2E0, st + 0x2D0);
                func_L01_0045BD78(
                    self,
                    D_L28_001DE044 * 0.5f * 0.000277777785f,
                    D_L28_001DE040 * 0.5f * 0.0166666675f,
                    0.00698131742f,
                    0.209439531f
                );
            }
            func_0038CF68(&a, self + 0xC0, 3.0f);
            vec_add_ba(&v, self + 0x10, &a);
            func_L01_0045D218(self, &v);
            f = func_0038D160(
                F32_own(st, 0x2E0) - F32_own(self, 0x10), F32_own(st, 0x2E4) - F32_own(self, 0x14)
            );
            if (func_0038DBA0(F32_own(self, 0xF8), f) > 0.17453292f) {
                func_0038D890(self + 0xC0, self + 0xC0, self + 0xE0, 0.0756309405f);
                func_0038D890(self + 0xD0, self + 0xD0, self + 0xE0, 0.0756309405f);
                F32_own(self, 0xF8) = func_0038D160(F32_own(self, 0xC0), F32_own(self, 0xC4));
            }
            if (func_0038CF38(self + 0x10, st + 0x2E0) < 0.75f) {
                func_L01_004450F0(self, 4, -1);
            }
            if (S16_own(st, 0x234) == 1 || (((D_L28_001DE074) * 5 + 2) / 5) < U16_own(self, 0x96)) {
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
            if (S16_own(st, 0x234) == 1) {
                func_L01_004450F0(self, 6, -1);
                break;
            }
            if ((((D_L28_001DE078) * 5 + 2) / 5) < U16_own(self, 0x96)
                && func_00382468(0x64) == 0) {
                func_L01_004450F0(self, 3, -1);
            }
            break;
        case 6:
            if (func_L01_004561B8(self) != 0) {
                if (self[0x43] != 0) {
                    func_003C3A10(self, 0, 0, 10);
                }
                self[0xBC] = 0;
                func_L01_0045BD78(
                    self,
                    D_L28_001DE044 * 0.000277777785f,
                    D_L28_001DE040 * 0.0166666675f,
                    0.00698131742f,
                    0.209439531f
                );
            }
            if (self[0xBC] == 0) {
                func_L01_0045D218(self, st + 0x220);
                F32_own(self, 0xF8) = func_0038D160(F32_own(self, 0xC0), F32_own(self, 0xC4));
                if (func_00382468((((D_L28_001DE07C) * 5 + 2) / 5)) == 0) {
                    func_L01_004450F0(self, 7, -1);
                }
                vec_sub_ba(&v, st + 0x220, self + 0x10);
                func_0038CF68(&v, &v, 1.0f);
                f6 = func_0038CE68(&v, self + 0xC0);
                if (func_0038CF38(self + 0x10, st + 0x220) < D_L28_001DE048
                    && D_L28_001DE04C < f6) {
                    self[0xBC] = 1;
                    if (self[0x43] != 4) {
                        func_003C3A10(self, 4, 0, 10);
                    }
                    func_L01_0045BD78(
                        self,
                        D_L28_001DE054 * 0.000277777785f,
                        D_L28_001DE050 * 0.0166666675f,
                        0.00698131742f,
                        0.209439531f
                    );
                }
            } else if (self[0xBC] == 1) {
                if (func_L01_004395E0(self) > 11.0f && func_L01_004395E0(self) < 18.0f
                    && self[0x42] == 4 && func_0038CF38(self + 0x10, st + 0x220) > 1.75f) {
                    save = F32_own(st, 0xA4);
                    S32_own(st, 0xA4) = 0;
                    for (n6 = 0; n6 < D_L28_001DE058; n6++) {
                        vec_sub_ba(&v, st + 0x220, self + 0x10);
                        func_0038CE20(&v, &v, 1.0f / (f32)D_L28_001DE058);
                        vec_add_ba(&a, self + 0x10, &v);
                        func_L01_0045D218(self, &a);
                        S32_own(st, 0x12C) = D_L28_001DE840 - 1;
                    }
                    F32_own(st, 0xA4) = save;
                    {
                        u8* h = D_001A4BE0;
                        func_L01_004468C8(
                            self,
                            0,
                            1.1f,
                            S32_own(st, 0x230) == S32_own(h, 0x25C0) ? 1 : 0x10001,
                            9.0f,
                            1.5f,
                            0,
                            1,
                            0
                        );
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
            if (S16_own(st, 0x234) != 1) {
                func_L01_004450F0(self, 4, -1);
            }
            break;
        case 7:
            if (func_L01_004561B8(self) != 0 && self[0x43] != 3) {
                func_003C3A10(self, 3, 0, 6);
            }
            func_L01_0045D218(self, self + 0x10);
            if (self[0x60] & 2) {
                func_L01_004450F0(self, self[0x94], -1);
            }
            break;
        case 8:
            if (func_L01_004561B8(self) != 0) {
                if (self[0x43] != 5) {
                    func_003C3A10(self, 5, 0, 3);
                }
                {
                    s32 n8;
                    BURST_0039F2C0_own(v, a, b, c, n);
                }
            }
            r8 = func_L01_00454370(self, st + 0x160);
            if ((r8 & 1) || F32_own(st, 0x30) <= 0.0f) {
                func_L01_004450F0(self, 9, -1);
                break;
            }
            if (r8 & 2) {
                *(q_0039F2C0*)&v = 0;
                v.z = 1.0f;
                if (func_0038CE68(self + 0xE0, &v) < 0.7f) {
                    {
                        s32 n8;
                        BURST_0039F2C0_own(a, b, c, n, w);
                    }
                    S32_own(self, 0x98) = 0;
                    U16_own(self, 0x34) = (U16_own(self, 0x34) | 0x41) & ~0x1000;
                    func_L01_004AA7E8(self, 1);
                    func_L01_004450F0(self, 2, 0);
                } else {
                    func_L01_004450F0(self, 6, 0);
                }
            }
            break;
        case 9:
            func_L28_003A0B60(self);
            v = *(V4_0039F2C0*)(self + 0xE0);
            for (i = 0; i < D_L28_001DE118; i++) {
                func_0038CF68(
                    &a, &v, func_003824E0(D_L28_001DE128, D_L28_001DE12C) * 0.0166666675f
                );
                func_003C4C18(&a, D_L28_001DE13C * 0.0166666675f);
                func_0038CF68(&b, &v, D_L28_001DE11C);
                vec_add_ab(&b, &b, self + 0x10);
                func_003C4C18(&b, D_L28_001DE138);
                f9 = func_003824E0(D_L28_001DE130, D_L28_001DE134) * 210000.0f;
                func_L01_004739D8(
                    &b,
                    &a,
                    D_L28_001DE120,
                    D_L28_001DE124,
                    (((func_00382498(0x78, 0xF0)) * 5 + 2) / 5),
                    0,
                    f9
                );
            }
            for (j = 0; j < D_L28_001DE0CC; j++) {
                f32 ang, r, z;
                a = *(V4_0039F2C0*)(self + 0x10);
                func_003C4C18(&a, D_L28_001DE0D4);
                ang = func_00382538();
                r = func_003824E0(D_L28_001DE0E0, D_L28_001DE0E4);
                z = func_003824E0(D_L28_001DE0E8, D_L28_001DE0EC);
                qzero(&b);
                b.x += func_0038D098(ang) * (r * 0.0166666675f);
                b.y += func_0038D0B0(ang) * (r * 0.0166666675f);
                b.z += z * 0.0166666675f;
                c = b;
                c.z -= D_L28_001DE0F0 * 0.000277777785f * (f32)(((D_L28_001DE110) * 5 + 2) / 5);
                for (k = 0; k < D_L28_001DE0D0; k++) {
                    f32 s, g;
                    s32 c1, c2;
                    s = func_003824E0(0.5f, 1.5f);
                    b.w = s * D_L28_001DE0F4;
                    c.w = s * D_L28_001DE0F8;
                    func_003C4C18(&a, D_L28_001DE0D8);
                    func_003C4C18(&c, D_L28_001DE0DC * 0.0166666675f);
                    c1 = func_0038DBD8(func_003824E0(0.0f, 1.0f), D_L28_001DE0FC, D_L28_001DE104);
                    c2 = func_0038DBD8(func_003824E0(0.0f, 1.0f), D_L28_001DE100, D_L28_001DE108);
                    g = (f32)D_L28_001DE114;
                    g = func_003824E0(g * 0.5f, g * 2.5f);
                    func_L01_00463378(
                        &a,
                        &b,
                        &c,
                        c1,
                        c2,
                        (((D_L28_001DE10C) * 5 + 2) / 5),
                        (((D_L28_001DE110) * 5 + 2) / 5),
                        (s32)((g * 1.0f + 0.0f) / 1.0f),
                        -1
                    );
                }
            }
            func_003C2880(self);
            return;
    }
    func_L28_003A0DC0(self);
}
