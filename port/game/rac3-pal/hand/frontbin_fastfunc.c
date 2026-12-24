/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's small number and memory routines of frontbin (the front end's program), in C:
 * hand-written FPU and MMI assembly in the decompilation (ASM_FUNC in src/frontbin/system/timer_tick.c), which
 * no C compiles to. They are the boot program's routines (boot_fastfunc.c) at frontbin's addresses,
 * and this file is that one's C under frontbin's names. Each function was written from what the
 * routine's instructions do, operation for operation and in the same order: loads before the stores
 * that follow them, so that overlapping buffers come out as on the console, and the float routines
 * in hostgen.json "ps2_float", so that the EE FPU's rounding agrees. handdiff.py checks each against
 * hostgen's translation of the retail routine.
 *
 * The frame-time factors are the small-data globals at $gp - 0x75A8 .. - 0x7598 (D_001D5308 ..
 * D_001D5318). The routines that round to an integer add 0.5 in the accumulator (adda.s of 0.25 to
 * itself, then madd.s) before cvt.w.s, which truncates: x * factor + 0.5, truncated.
 *
 * The functions frontbin's C declares nowhere return what the routine leaves in $v0, as hostgen's
 * translation of it does: 0 where the routine never writes it (the port's registers start at 0).
 * Not here: func_0038CD80, which starts a scratchpad transfer (hostgen writes those instructions as
 * the port's copy). */
#include "common.h"

extern f32 D_001D5308;
extern f32 D_001D530C;
extern f32 D_001D5310;
extern f32 D_001D5314;
extern f32 D_001D5318;

/* lq and sq: the quadword the address lies in (the low four bits are ignored). */
static void quad_copy(u32 to, u32 from) {
    u64 lo = ((u64 *)(from & ~15))[0];
    u64 hi = ((u64 *)(from & ~15))[1];
    ((u64 *)(to & ~15))[0] = lo;
    ((u64 *)(to & ~15))[1] = hi;
}

static void quad_zero(u32 to) {
    ((u64 *)(to & ~15))[0] = 0;
    ((u64 *)(to & ~15))[1] = 0;
}

f32 func_0038CA08(f32 x) {
    return D_001D5308 * x;
}

/* x times the first frame-time factor, rounded to an integer. */
s32 func_0038CA18(s32 x) {
    return (s32)((f32)x * D_001D5308 + 0.5f);
}

f32 func_0038CA40(f32 x) {
    return D_001D530C * x;
}

s32 func_0038CA50(s32 x) {
    return (s32)((f32)x * D_001D530C + 0.5f);
}

f32 func_0038CA78(f32 x) {
    return D_001D5310 * x;
}

s32 func_0038CA88(s32 x) {
    return (s32)((f32)x * D_001D5310 + 0.5f);
}

f32 func_0038CAB0(f32 x) {
    return D_001D5314 * x;
}

f32 func_0038CAC0(f32 x) {
    return D_001D5318 * x;
}

/* A countdown word: 1 when it is already 0 (left as it is), else it goes down by one (from at
 * least 1: pmaxw) and the result is 0 while it stays above zero and 2 when it reaches it. */
s32 func_0038CAD0(void *counter) {
    s32 v = *(s32 *)counter;

    if (v == 0) {
        return 1;
    }
    if (v < 1) {
        v = 1;
    }
    v = v - 1;
    *(s32 *)counter = v;
    if (v > 0) {
        return 0;
    }
    return 2;
}

/* The same countdown on a halfword. */
s32 func_0038CB00(void *counter) {
    s32 v = *(s16 *)counter;

    if (v == 0) {
        return 1;
    }
    if (v < 1) {
        v = 1;
    }
    v = v - 1;
    *(s16 *)counter = v;
    if (v > 0) {
        return 0;
    }
    return 2;
}

/* The float register's bits read as an integer, times 2^-23, less 127: log2 of x, roughly (the
 * exponent and the mantissa as its fraction). */
f32 func_0038CB30(f32 x) {
    union {
        f32 f;
        s32 i;
    } u;

    u.f = x;
    return -127.0f + (f32)u.i * 1.1920929e-7f;
}

/* A delay loop: n goes down by two until it is no longer above zero. */
s32 func_0038CB50(s32 n) {
    while (n > 0) {
        n -= 2;
    }
    return 0;
}

/* Fills n bytes with a word (at least one word, two per pass). */
void func_0038CB78(void *dst, s32 value, s32 n) {
    s32 *p = dst;

    for (;;) {
        *p = value;
        n -= 4;
        p++;
        if (n <= 0) {
            return;
        }
        *p = value;
        n -= 4;
        p++;
        if (n <= 0) {
            return;
        }
    }
}

/* Clears n bytes a quadword at a time (at least one). */
void func_0038CBA0(void *dst, s32 n) {
    u32 p = (u32)dst;

    for (;;) {
        quad_zero(p);
        n -= 16;
        p += 16;
        if (n <= 0) {
            return;
        }
        quad_zero(p);
        n -= 16;
        p += 16;
        if (n <= 0) {
            return;
        }
    }
}

/* Clears n bytes from p: a halfword, a word and a doubleword to reach a quadword boundary, the
 * quadwords, then a doubleword, a word and a halfword to the end. p is even. */
s32 func_0038CBC8(s32 dst, s32 n) {
    u32 p = (u32)dst;
    u32 end = p + n;
    u32 end16 = end & ~15;
    u32 end8 = end & ~7;
    u32 end4 = end & ~3;

    if (p & 2) {
        *(u16 *)p = 0;
        p += 2;
    }
    if (p & 4) {
        *(u32 *)p = 0;
        p += 4;
    }
    if (p & 8) {
        *(u64 *)p = 0;
        p += 8;
    }
    while (p != end16) {
        quad_zero(p);
        p += 16;
    }
    if (p != end8) {
        *(u64 *)p = 0;
        p += 8;
    }
    if (p != end4) {
        *(u32 *)p = 0;
        p += 4;
    }
    if (p != end) {
        *(u16 *)p = 0;
    }
    return 0;
}

/* memcpy: quadwords when the destination, the source and the end are all 16-byte aligned, words
 * when they are 4-byte aligned, bytes otherwise. */
void func_0038CC88(void *dst, void *src, s32 n) {
    u32 d = (u32)dst;
    u32 s = (u32)src;
    u32 end = d + n;
    u32 align;

    if (n == 0) {
        return;
    }
    align = d | s | end;
    if ((align & 15) == 0) {
        do {
            quad_copy(d, s);
            s += 16;
            d += 16;
        } while (d != end);
        return;
    }
    if ((align & 3) == 0) {
        do {
            s32 w = *(s32 *)s;
            s += 4;
            *(s32 *)d = w;
            d += 4;
        } while (d != end);
        return;
    }
    do {
        s8 b = *(s8 *)s;
        s += 1;
        *(s8 *)d = b;
        d += 1;
    } while (d != end);
}

/* Copies n bytes a quadword at a time (at least one). */
void func_0038CD28(void *dst, void *src, s32 n) {
    u32 d = (u32)dst;
    u32 s = (u32)src;

    do {
        u64 lo = ((u64 *)(s & ~15))[0];
        u64 hi = ((u64 *)(s & ~15))[1];
        s += 16;
        d += 16;
        n -= 16;
        ((u64 *)((d - 16) & ~15))[0] = lo;
        ((u64 *)((d - 16) & ~15))[1] = hi;
    } while (n > 0);
}

/* dst = a | b, n bytes a quadword at a time (at least one). The routine also moves 0 into VU0's
 * $vf0, which is fixed: nothing. */
void func_0038CD50(s32 dst, s32 a, s32 b, s32 n) {
    u32 d = (u32)dst;
    u32 s1 = (u32)a;
    u32 s2 = (u32)b;

    do {
        u64 lo1 = ((u64 *)(s1 & ~15))[0];
        u64 hi1 = ((u64 *)(s1 & ~15))[1];
        u64 lo2;
        u64 hi2;
        s1 += 16;
        lo2 = ((u64 *)(s2 & ~15))[0];
        hi2 = ((u64 *)(s2 & ~15))[1];
        s2 += 16;
        d += 16;
        n -= 16;
        ((u64 *)((d - 16) & ~15))[0] = lo1 | lo2;
        ((u64 *)((d - 16) & ~15))[1] = hi1 | hi2;
    } while (n > 0);
}
