/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The levels' explosion, by hand: its matching C, with the times and speeds of the 60 Hz patch
 * (tables/pal60.tsv). */
#include "common.h"
#include "vu0.h"

void func_L01_0044AF78(u8 *owner, void *direction, f32 *position, f32 radius, f32 damage, s32 sparks,
                       s32 flashes, s32 smoke, f32 glow, f32 white, f32 cutoff, f32 scale, s32 sound,
                       f32 blast, s32 shake, s32 debris, s32 quality, u8 channels, s32 flags) {
    vu0_v4 drift;
    vu0_v4 delta;
    f32 distance;
    f32 load = D_L01_001DFB50 + D_L01_001DFB4C;

    *(vu0_q *)&drift = 0;
    drift.z = scale * 0.13333334f;
    if (quality == -1 && load > 1.7f) {
        quality = 1;
    }
    if (position == 0) {
        if (owner == 0) {
            return;
        }
        position = (f32 *)(owner + 0x10);
    }
    if (radius > 0.0f) {
    {
        BlastDamageRecord msg;
        func_L01_00446748(&msg, owner, flags, damage);
        msg.kind = 2;
        msg.enabled = 1;
        msg.uid = *(u16 *)(owner + 0xAA);
        func_003D4D00(radius, position, 16, owner, &msg);
        }
    }
    {
        s32 i;
        for (i = 0; i < sparks; i++) {
        {
            vu0_v4 vector;
            f32 angle;
            f32 azimuth;
            f32 speed;
            s32 c1;
            s32 c2;
            s32 life;
            angle = func_003824E0(0.2617994f, 1.39626336f);
            azimuth = func_00382538();
            speed = func_003824E0(7.0f, 10.5f);
            func_00382760(&vector, scale * (speed * 0.0166666675f), azimuth, angle);
            vector.z += 0.0500000045f;
            c1 = func_L01_00448D88(0x4F007FFF, channels);
            c2 = func_L01_00448D88(0x1F00007F, channels);
            life = func_00382498(60, 120);
            func_L01_00465738(position, &vector, c1, c2, life - quality * 10, 1, -1, -1, 0, scale * 40000.0f);
            }
        }
    }
    vec_sub_ba(&delta, D_L01_001E29C0, position);
    distance = func_0038CEA8(&delta);
    if (debris) {
    {
        BlastDebrisVectors v;
        s32 i;
        *(vu0_q *)v.random = 0;
        v.random[0] = func_003824E0(-1.0f, 1.0f);
        v.random[1] = func_003824E0(-1.0f, 1.0f);
        v.random[2] = func_003824E0(-1.0f, 1.0f);
        *(vu0_q *)v.vector = *(vu0_q *)v.random;
        if (distance < 14.0f) {
            delta.z += distance * 0.5f;
            func_0038CF68(v.vector, v.vector, distance / 5.0f * 0.0166666675f);
            func_0038CF68(&delta, &delta, (distance + distance) * 0.0166666675f);
            vec_add_ab(v.vector, v.vector, &delta);
            func_L01_0040E6B8(v.vector, v.vector, 0.166666672f);
            func_L01_002FB660(position, v.vector, func_00382498(60, 90), 0, 0, 0);
        }
        debris--;
        for (i = 0; i < debris; i++) {
            s32 special;
            f32 angle;
            f32 azimuth;
            f32 speed;
            s32 life;
            angle = func_003824E0(0.2617994f, 1.30899692f);
            azimuth = func_00382538();
            speed = func_003824E0(7.0f, 10.5f);
            func_00382760(v.random, scale * (speed * 0.0166666675f), azimuth, angle);
            v.random[2] += 0.0333333351f;
            {
                s32 rem = i % 3;
                s32 one = 1;
                s32 zero = 0;
                special = zero;
                if (rem == 0) {
                    special = one;
                }
            }
            life = func_00382498(60, 90);
            func_L01_002FB660(position, v.random, life, special, 0, 0);
        }
        }
    }
    {
        s32 count;
        f32 under;
        s32 i;
        if (distance < (f32)flashes * 2.0f) {
            count = (s32)distance / 2;
        } else {
            count = flashes;
        }
        under = 0.0f;
        if (distance < 7.0f) {
            under = 7.0f - distance;
        }
        for (i = 0; i < count; i++) {
        {
            SmallBlastColors colors1;
            SmallBlastColors colors2;
            f32 size;
            f32 big;
            s32 c1;
            s32 c2;
            size = func_003824E0(8.0f, 10.0f) * 0.0166666675f;
            colors1 = D_L01_001D7BF8;
            colors2 = D_L01_001D7C10;
            size = size - under * 0.0166666675f;
            c1 = func_00382468(6);
            size *= scale;
            c1 = func_L01_00448D88(colors1.v[c1], channels);
            c2 = func_L01_00448D88(colors2.v[func_00382468(6)], channels);
            big = scale * 400000.0f;
            {
                s32 life = func_00382498(15, 20) - quality * 3;
                s32 life2 = func_00382498(30, 45) - quality * 5;
                func_L01_00464690((u8 *)position, &drift, c1, c2, big, life, life2, 0, 0, size);
            }
            {
                s32 life = func_00382498(5, 10) - quality * 2;
                s32 life2 = func_00382498(15, 20) - quality * 3;
                func_L01_00464690((u8 *)position, &drift, 0x7FFFFFFF, 0xFFFFFF, big, life, life2, 0, 0, size * 0.5f);
            }
            }
        }
    }
    {
        s32 i;
        for (i = 0; i < smoke; i++) {
        {
            SmallBlastColors colors1;
            SmallBlastColors colors2;
            BlastDebrisVectors v;
            f32 speed;
            s32 c1;
            s32 c2;
            colors1 = D_L01_001D7BF8;
            colors2 = D_L01_001D7C10;
            *(vu0_q *)v.random = 0;
            v.random[0] = func_003824E0(-1.0f, 1.0f);
            v.random[1] = func_003824E0(-1.0f, 1.0f);
            v.random[2] = func_003824E0(-1.0f, 1.0f);
            *(vu0_q *)v.vector = *(vu0_q *)v.random;
            speed = func_003824E0(0.0f, 3.0f);
            func_0038CF68(v.vector, v.vector, scale * (speed * 0.0166666675f));
            c1 = func_L01_00448D88(colors1.v[func_00382468(6)], channels);
            c2 = func_L01_00448D88(colors2.v[func_00382468(6)], channels);
            func_L01_00464210(position, v.vector, c1, c2, func_00382498(30, 45) - quality * 5, 200000.0f);
            }
        }
    }
    if (owner && glow > 0.0f) {
        s32 r = 150, g = 150, b = 150, r2 = 127, g2 = 127, b2 = 0;
        if (channels) {
            if (!(channels & 4)) {
                r = 70;
                b = 70;
                r2 = 60;
            } else {
                r = 35;
                g = 0;
                b = 250;
                r2 = 32;
                g2 = 0;
                b2 = 100;
            }
        }
        if (D_L01_001DFB4C < 0.95f && cutoff < distance) {
            func_L01_002F9578(owner, (u8 *)position, &drift, glow, 16, r, g, b, 32);
            func_L01_002F9578(owner, (u8 *)position, &drift, glow, 22, r2 & 255, g2 & 255, b2 + 80, 32);
        }
        func_L01_002F9578(owner, (u8 *)position, &drift, glow, 30, r2 & 255, g2 & 255, b2, 48);
    }
    if (owner && white > 0.0f) {
        func_L01_002F9578(owner, (u8 *)position, &drift, white, 27, 255, 255, 255, 32);
    }
    if (shake) {
    {
        vu0_v4 vector;
        *(vu0_q *)&vector = *(vu0_q *)position;
        vector.w = 2.0f;
        if (func_0038DC20(&vector, 10.0f) != -1) {
            BlastCameraShake *camera = &D_L01_001E2A40;
            if (distance < 20.0f) {
                camera->shake = 0.4f - distance * 0.0175f;
            } else {
                camera->shake = 0.050000012f;
            }
            {
                BlastCameraShake *state = &D_L01_001E2A40;
                state->timer = 25;
                state->phase = 0;
            }
        }
        }
    }
    if (owner && sound != -1) {
        s32 h = func_003A52A0(sound, 0, owner);
        if (h != -1) {
            u8 *e;
            *(vu0_q *)(D_001A3190 + (h << 7)) = *(vu0_q *)position;
            e = D_001A3190 - 0xE0 + (h << 7);
            *(s32 *)(e + 0x118) = 0;
            *(s32 *)(e + 0xDC) = 0;
        }
    }
    if (blast != 0.0f && quality == 0) {
    {
        vu0_v4 vector;
        *(vu0_q *)&vector = *(vu0_q *)position;
        vector.w = blast;
        if (func_0038DC20(&vector, 100.0f) != -1) {
            if (blast > 0.0f) {
                SmallBlastLight *effect = &D_L01_002E9C40;
                effect->g = blast;
                effect->b = blast;
                effect->r = blast;
            } else {
                SmallBlastLight *effect = &D_L01_002E9C40;
                effect->g = 15.0f;
                effect->b = 15.0f;
                effect->r = 15.0f;
            }
            if (channels) {
                func_L01_003006C0((u8 *)&D_L01_002E9C90, (u8 *)position, 0, 0);
            } else {
                func_L01_003006C0((u8 *)&D_L01_002E9C40, (u8 *)position, 0, 0);
            }
        }
        }
    }
}
