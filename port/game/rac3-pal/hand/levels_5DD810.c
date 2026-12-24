/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's map on a multiplayer player's screen, whose matching C names four globals after their
 * addresses under the story's $gp (D_001D81C8_sda, D_001D81D8_sda, D_001DA5F0_sda, D_001D5A1C_sda), where level
 * 39 has another $gp, and holds in an s32 the double func_001321C8 makes for the text of the seconds left.
 * The 60 of `/ 60.0f` is the 60 Hz one (tables/pal60.tsv; the disc has 50). */
#include "common.h"

extern u8 D_L39_004997E0[];
extern s32 D_L39_002438D8[];
extern u8 D_L39_002438E8[];
extern s32 D_L39_00245D00;
extern s32 D_L39_0024112C;
extern u8 D_L39_0024C3F8[8];
extern u32 D_L39_0024C420[2];
extern u32 D_L39_0024C430[2];
extern MpMapGuiManager D_L39_0024CD50;
extern s32 *D_L39_00241120;
extern u8 D_L39_0049A000[];
extern u8 D_L39_0049A008[];
extern u8 D_L39_0049A010[];
extern u8 D_L39_00499FF0[];
extern u8 D_L39_00499FF8[];
extern u8 D_L39_002B58B0[];
extern u8 D_L39_002438F8[];
extern u8 *D_L39_0024BF5C;
extern MpMapHero *D_L39_0024CE20[];

extern void func_L39_005DD3C0(u8 *);
extern s32 func_L01_00517688(void);
extern void func_L39_005DBF90(s32);
extern s32 func_L01_0047C368(s32);
extern s32 func_L39_00610490(void *);
extern MpMapHero *func_L39_0061BF38(s32);
extern f32 func_L39_005DD370(void *);
extern s32 func_L39_005DC4C0(s32, s32 *, s32 *);
extern s32 func_0038CAD0(void *);
extern void *func_003E6C08(void *);
extern s32 func_003E6DE8(void *);
extern s32 func_003E6378(s32, s32);
extern s32 func_L01_00516AA0(s32, s32, s32);
extern s32 func_L01_00516FD8(s32, s32);
extern s32 func_L01_00517538(s32, f32, f32);
extern s32 func_L01_00516470(s32, f32, f32);
extern s32 func_L01_005170B8(s32, s32);
extern s32 func_L01_005168F0(s32, f32);
extern s32 func_L01_00517190(s32, s32);
extern s32 func_00381FF0(s32);
extern f64 func_001321C8(f32);
extern s32 func_00120048(u8 *, u8 *, ...);
extern s32 func_L39_005DC508(void *, s32, s32);
extern MpMapHero *func_L39_00666F88(s32);
extern s32 func_L01_004D5DE8(void);
extern s32 func_L06_004F7AC8(s32);

void func_L39_005DD810(void) {
    s32 i;
    MpMapHero *g;
    MpMapHero *g2;
    MpMapHero *e;
    MpMapHero *e2;
    MpMapHero *nv;
    s32 id;
    s32 k;
    s32 c;
    s32 idx;
    s32 fp;
    f32 f;
    f32 v10, v14, v18, v1C, v20, v24, v28, v2C, v30, v34, v38, v3C;

    i = func_L01_00517688();
    if (D_L39_002438D8[i] != 0) {
        D_L39_002438D8[i]--;
    } else {
        func_L39_005DBF90(-1);
        D_L39_002438E8[i] = 1;
    }
    if (D_L39_002438E8[i] != 0) {
        return;
    }
    if (func_L39_00610490((void *)func_L01_0047C368(i)) != 1) {
        return;
    }
    g = func_L39_0061BF38(i);
    if (*(long *)&g->f2558->fC60 == -1) {
        g->f2558->fC60 = ((s32 (*)(u8 *))func_L39_005DD258)((u8 *)g);
    }
    if (D_L39_0024C3F8[i] != 0) {
        func_0038CAD0(&D_L39_0024C400[i]);
        if (D_L39_0024C400[i] == 0) {
            func_L39_005DD3C0((u8 *)g);
        }
        if ((Dec_005DD810(&g->b19E4) ^ 0x90) == 0) {
            func_L01_00516AA0(0x50023, 1, 1);
            if (Dec16_005DD810(&g->b31C) <= 0) {
                func_L01_00516FD8(0x50023, func_00381FF0(0x12A5));
                Size_005DD810(0x50023);
            } else {
                s16 y = Dec16_005DD810(&g->b31C);
                u8 *buf = D_L39_002B58B0 + (i << 6);
                f64 v = func_001321C8((f32)y / 60.0f);
                func_00120048(buf, D_L39_002438F8, v, func_00381FF0(0x12BD));
                func_L01_00516FD8(0x50023, (s32)buf);
                Size_005DD810(0x50023);
            }
        } else {
            func_L01_00516AA0(0x50023, 1, 0);
        }
        {
        MpMapGuiElement *o = Find_005DD810(0x50007);
        if (o != 0) {
            u32 b = o->f3B;
            if (b == 0) {
                D_L39_0024C420[i] = 7;
            } else if (b >= 0x80) {
                D_L39_0024C420[i] = -7;
            }
            b += D_L39_0024C420[i];
            func_L01_005170B8(0x50007, (b << 24) | (D_L39_0049A008[2] << 16) |
                                           (D_L39_0049A008[1] << 8) | D_L39_0049A008[0]);
        }
        }
        idx = g->f2558->fC64;
        if (idx != -1) {
            func_L01_004512E8(D_L39_0024BF5C + (D_L39_00352940.f20C->f60[idx] << 8), (s32 *)&v10, (s32 *)&v14);
            Mark_005DD810(0x50007, v10, v14);
        } else {
            c = g->f2558->fC60;
            if (c != -1) {
                func_L01_004512E8(D_L39_0024BF5C + (D_L39_00352940.f20C->f40[c] << 8), (s32 *)&v18, (s32 *)&v1C);
                Mark_005DD810(0x50007, v18, v1C);
            }
        }
    } else {
        func_L01_00516AA0(0x50023, 1, 0);
        func_L01_00516AA0(0x50007, 1, 0);
    }
    {
    MpMapGuiElement *o = Find_005DD810(0x50008);
    if (o != 0) {
        u32 b = o->f3B;
        if (b == 0) {
            D_L39_0024C430[i] = 7;
        } else if (b >= 0x80) {
            D_L39_0024C430[i] = -7;
        }
        b += D_L39_0024C430[i];
        func_L01_005170B8(0x50008, (b << 24) | (D_L39_0049A010[2] << 16) |
                                       (D_L39_0049A010[1] << 8) | D_L39_0049A010[0]);
    }
    }
    for (id = 0x5000B; id <= 0x50012; id++) {
        s32 j = id - 0x5000B;
        u32 col;

        if (func_L39_005DC4C0(D_L39_00352940.f20C->f60[j], (s32 *)&v20, (s32 *)&v24)) {
            col = 0x60000000 | (D_L39_0049A000[2] << 16) | (D_L39_0049A000[1] << 8) | D_L39_0049A000[0];
            if (func_L06_004F7AC8(j)) {
                if (D_L39_0024112C & 0x10) {
                    col = 0x60000000 | (D_L39_00499FF0[2] << 16) | (D_L39_00499FF0[1] << 8) | D_L39_00499FF0[0];
                } else {
                    col = 0x60000000 | (D_L39_00499FF8[2] << 16) | (D_L39_00499FF8[1] << 8) | D_L39_00499FF8[0];
                }
            } else if (D_L39_00352940.f20C->fA8[j] == 0) {
                col = 0x60000000 | (D_L39_00499FF0[2] << 16) | (D_L39_00499FF0[1] << 8) | D_L39_00499FF0[0];
            } else if (D_L39_00352940.f20C->fA8[j] == 1) {
                col = 0x60000000 | (D_L39_00499FF8[2] << 16) | (D_L39_00499FF8[1] << 8) | D_L39_00499FF8[0];
            }
            func_L01_00516470(id, v20, v24);
            func_L01_00516AA0(id, 1, 1);
            func_L01_00517538(id, 0.05f, 0.062000003f);
            func_L01_005170B8(id, col);
        } else {
            func_L01_00516AA0(id, 1, 0);
        }
    }
    g2 = func_L39_0061BF38(i);
    if (g2->f2528 == 0) {
        func_L01_004512E8(g2->f2524, (s32 *)&v28, (s32 *)&v2C);
    } else {
        func_L01_004512E8((u8 *)g2->f2528->f2D0, (s32 *)&v28, (s32 *)&v2C);
    }
    func_L01_00516470(0x50008, v28 + 0.0035f, v2C + 0.002f);
    func_L01_00516AA0(0x50008, 1, 1);
    func_L01_00517538(0x50008, 0.05f, 0.062000003f);
    fp = g2->f2548;
    for (id = 0x50013; id <= 0x5001A; id++) {
        s32 j = id - 0x50013;
        s32 t = 0;
        u32 col;

        e = D_L39_0024CE20[j];
        if (e != 0 && e->f2528 == 0) {
            t = func_L39_005DC508((u8 *)e + 0xA0, e->f2548, fp);
            if (D_L39_0024CE20[j]->f2548 != g2->f2548) {
                if (Dec_005DD810(&D_L39_0024CE20[j]->b19E6) == 3) {
                    t = 0;
                }
            }
            if (t != 0) {
                u32 alpha = 0x70000000;
                if (D_L39_0024CE20[j]->f2548 == 0) {
                    col = (D_L39_00499FF0[2] << 16) | (alpha | (D_L39_00499FF0[1] << 8)) | D_L39_00499FF0[0];
                } else {
                    u8 g = D_L39_00499FF8[1]; u8 b = D_L39_00499FF8[2]; col = (b << 16) | (alpha | (g << 8)) | D_L39_00499FF8[0];
                }
                func_L01_004512E8(D_L39_0024CE20[j]->f2524, (s32 *)&v30, (s32 *)&v34);
                func_L01_00516470(id, v30, v34);
                func_L01_00517538(id, 0.035f, 0.0434f);
                func_L01_005170B8(id, col);
                f = func_L39_005DD370(D_L39_0024CE20[j]->f2524);
                if ((Dec_005DD810(&D_L39_0024CE20[j]->b19E6) ^ 0x14) == 0) {
                    func_L01_00517190(id, 0xED3B);
                    func_L01_005168F0(id, 0.0f);
                } else {
                    func_L01_00517190(id, 0xED35);
                    func_L01_005168F0(id, f);
                }
            }
        }
        func_L01_00516AA0(id, 1, t);
    }
    for (id = 0x5001B; id <= 0x50022; id++) {
        s32 j = id - 0x5001B;
        s32 t = 0;
        u32 col;

        if (j < func_L01_004D5DE8()) {
            e = func_L39_00666F88(j);
            nv = e;
            if (nv != 0 && nv->f2D0->fBC != 8 && nv->f2D0->fBC != 7) {
                k = -1;
                e2 = nv->f2D8;
                if (e2 == 0) {
                    e2 = nv->f2DC;
                }
                if (e2 != 0) {
                    k = e2->f2548;
                }
                t = func_L39_005DC508((u8 *)nv->f2D0 + 0x10, k, fp);
                if (t != 0) {
                    col = 0x70000000 | (D_L39_0049A000[2] << 16) | (D_L39_0049A000[1] << 8) | D_L39_0049A000[0];
                    if (k == 0) {
                        col = 0x70000000 | (D_L39_00499FF0[2] << 16) | (D_L39_00499FF0[1] << 8) | D_L39_00499FF0[0];
                    } else if (k == 1) {
                        col = 0x70000000 | (D_L39_00499FF8[2] << 16) | (D_L39_00499FF8[1] << 8) | D_L39_00499FF8[0];
                    }
                    func_L01_004512E8((u8 *)nv->f2D0, (s32 *)&v38, (s32 *)&v3C);
                    func_L01_00516470(id, v38, v3C);
                    func_L01_00517538(id, 0.05f, 0.062000003f);
                    func_L01_005170B8(id, col);
                    f = func_L39_005DD370(nv->f2D0);
                    func_L01_005168F0(id, f);
                    switch (nv->f2D0->fAA) {
                    case 0x107C:
                        func_L01_00517190(id, 0xED36);
                        break;
                    case 0x107E:
                        func_L01_00517190(id, 0xED37);
                        break;
                    case 0x10C2:
                        func_L01_00517190(id, 0xED4B);
                        break;
                    }
                }
            }
        }
        func_L01_00516AA0(id, 1, t);
    }
}
