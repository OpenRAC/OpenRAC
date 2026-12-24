/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's blend of two table vectors, of the levels' shared unit L01_0043BA48
 * (hand-written VU0 assembly, ASM_FUNC), in C. handdiff.py checks it against hostgen's
 * translation of the retail routine. */
#include "common.h"
#include "vu0.h"

extern u8 D_L01_001F1740[];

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

/* The word at source + 0x38 names two table entries (bytes 0 and 1) and a blend in sixteenths of
 * 256 (byte 2). Writes the first entry's vector, moved toward the second's by the blend; w is the
 * first's. */
void func_L01_0043BA48(s32 source, void *out) {
    u32 packed = (u32)*(u64 *)((source + 56) & ~7);
    u8 *table = D_L01_001F1740;
    u32 first = packed & 0xFF;
    u32 second = (packed >> 8) & 0xFF;
    s32 step = (packed >> 16) & 0xFF;
    vu0_v4 *to = (vu0_v4 *)((u32)out & ~15);
    vu0_v4 a;
    vu0_v4 b;
    float t;
    float rest;
    float x;
    float y;
    float z;

    if (step <= 0) {
        *to = *(vu0_v4 *)((u32)(D_L01_001F1740 + first * 64 + 16) & ~15);
        return;
    }

    a = *(vu0_v4 *)((u32)(D_L01_001F1740 + first * 64 + 16) & ~15);
    b = *(vu0_v4 *)((u32)(D_L01_001F1740 + second * 64 + 16) & ~15);
    t = (float)(step << 4) / 4096.0f;
    rest = vu_result(1.0f - t);
    x = vu_result(a.x * rest);
    y = vu_result(a.y * rest);
    z = vu_result(a.z * rest);
    a.x = vu_result(x + b.x * t);
    a.y = vu_result(y + b.y * t);
    a.z = vu_result(z + b.z * t);
    *to = a;
}
