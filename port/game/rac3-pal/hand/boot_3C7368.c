/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's joint selection and volume lookup of the boot program's game code, in C: hand-written assembly
 * (ASM_FUNC in src/boot_elf/text/3C7368.c). handdiff.py checks each against hostgen's translation
 * of the retail routine. */
#include "common.h"
#include "vu0.h"

extern u8 D_002FE000[];  /* 16-byte spheres: centre, squared radius in w */
extern u8 D_002FE200[];  /* a matrix for each, 128 bytes apart */
extern s32 D_001DA6A8;   /* the index of the last one */

/* A VU0 result: a value with exponent 0 becomes a zero of the same sign. */
static float vu_result(float x) {
    union {
        float f;
        u32 u;
    } v;

    v.f = x;
    if ((v.u & 0x7F800000) == 0) {
        v.u &= 0x80000000;
    }

    return v.f;
}

extern u8 D_002DA200[]; /* work area: a mark per joint, the chosen joints from 128 on */
extern s32 func_003CA9C0(s32, void *);

/* Marks every joint of the chains named by `list`, has func_003CA9C0 compute them into the
 * scratchpad, and copies the matrix of each chain's last joint to `out`. */
void func_003CA858(s32 object, s32 count, s32 *list, u32 out) {
    u8 *chains = *(u8 **)(*(u8 **)(object + 36) + 28);
    u8 *work = D_002DA200;
    s32 highest = 0;
    s32 left;
    s32 i;

    for (i = 0; i < 8; i++) {
        u64 *quad = (u64 *)((u32)(work + i * 16) & ~15);

        quad[0] = 0;
        quad[1] = 0;
    }

    left = count;
    i = 0;
    do {
        u8 *chain = *(u8 **)(chains + list[i] * 4 + 4);
        s32 length = *(u16 *)chain;
        s32 joint;

        do {
            joint = chain[4];
            chain++;
            length--;
            work[joint] = 1;
        } while (length > 0);
        work[128 + i] = joint;
        i++;
        left--;
        if (joint > highest) {
            highest = joint;
        }
    } while (left > 0);

    work[127] = highest + 1;
    work[highest] = 0xFF;
    func_003CA9C0(object, work);

    work = D_002DA200;
    left = count;
    i = 0;
    do {
        u64 *from = (u64 *)((0x70000000 + (work[128 + i] << 6)) & ~15);
        u64 *to = (u64 *)((out + i * 64) & ~15);
        u64 row[8];
        s32 k;

        for (k = 0; k < 8; k++) {
            row[k] = from[k];
        }
        for (k = 0; k < 8; k++) {
            to[k] = row[k];
        }
        i++;
        left--;
    } while (left > 0);
}

/* Finds the first sphere that holds the point and takes the point into that volume's space. When it
 * lies in the unit box there, writes its x mapped to 0..1 and the volume's index, and returns 1. */
s32 func_003CD1D8(void *point, f32 *u, s32 *volume) {
    u32 at = (u32)D_002FE000;
    u32 last = at + (D_001DA6A8 << 4);
    vu0_v4 p = *(vu0_v4 *)((u32)point & ~15);
    s32 index = -1;
    vu0_v4 m0;
    vu0_v4 m1;
    vu0_v4 m2;
    vu0_v4 m3;
    u32 matrix;
    float x;
    float y;
    float z;

    for (;;) {
        vu0_v4 sphere = *(vu0_v4 *)(at & ~15);
        float dx = vu_result(p.x - sphere.x);
        float dy = vu_result(p.y - sphere.y);
        float dz = vu_result(p.z - sphere.z);
        union {
            float f;
            u32 u;
        } gap;
        float sum;

        dx = vu_result(dx * dx);
        dy = vu_result(dy * dy);
        dz = vu_result(dz * dz);
        sum = vu_result(dx + dy);
        sum = vu_result(sum + dz);
        gap.f = vu_result(sum - vu_result(0.0f + sphere.w));
        index++;
        if (gap.u >> 31) {
            break;
        }
        if (at == last) {
            return 0;
        }
        at += 16;
    }

    matrix = (u32)D_002FE200 + index * 128;
    m0 = *(vu0_v4 *)(matrix & ~15);
    m1 = *(vu0_v4 *)((matrix + 16) & ~15);
    m2 = *(vu0_v4 *)((matrix + 32) & ~15);
    m3 = *(vu0_v4 *)((matrix + 48) & ~15);
    x = vu_result(m0.x * p.x);
    y = vu_result(m0.y * p.x);
    z = vu_result(m0.z * p.x);
    x = vu_result(x + m1.x * p.y);
    y = vu_result(y + m1.y * p.y);
    z = vu_result(z + m1.z * p.y);
    x = vu_result(x + m2.x * p.z);
    y = vu_result(y + m2.y * p.z);
    z = vu_result(z + m2.z * p.z);
    x = vu_result(x + m3.x * p.w);
    y = vu_result(y + m3.y * p.w);
    z = vu_result(z + m3.z * p.w);
    if (x > 1.0f || x < -1.0f || y > 1.0f || y < -1.0f || z > 1.0f || z < -1.0f) {
        return 0;
    }

    x = vu_result(x + 1.0f);
    x = vu_result(0.5f * x);
    *volume = index;
    *u = x;

    return 1;
}
