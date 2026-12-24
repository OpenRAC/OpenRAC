/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's frame-time scaling routines of the levels' shared code, in C: hand-written FPU
 * assembly in the decompilation (ASM_FUNC in src/levels/shared/render/sky_build_gif_gouraud.c, one copy in each
 * level), which no C compiles to. They are the boot program's (boot_fastfunc.c) at the levels'
 * addresses. Each function here was written from what the routine's instructions do, operation for
 * operation and in the same order, and is in hostgen.json "ps2_float", so that the EE FPU's
 * rounding agrees; handdiff.py checks each against hostgen's translation of the retail routine.
 *
 * The frame-time factors are the small-data globals at $gp - 0x75A8 .. - 0x7598 (D_001D5308 ..
 * D_001D5318). The routines that round to an integer add 0.5 in the accumulator (adda.s of 0.25 to
 * itself, then madd.s) before cvt.w.s, which truncates: x * factor + 0.5, truncated.
 *
 * Not here: the unit's packet builders (func_L01_0040D9E8 .. func_L01_0040DD74), which read VU0's
 * clipping flags, and func_L01_0040DEF4, which no level reaches. */
#include "common.h"

extern f32 D_001D5308;
extern f32 D_001D530C;
extern f32 D_001D5310;
extern f32 D_001D5314;
extern f32 D_001D5318;

/* x times the first frame-time factor, rounded to an integer. */
s32 func_L01_0040DF08(s32 x) {
    return (s32)((f32)x * D_001D5308 + 0.5f);
}

f32 func_L01_0040DF30(f32 x) {
    return D_001D530C * x;
}

s32 func_L01_0040DF40(s32 x) {
    return (s32)((f32)x * D_001D530C + 0.5f);
}

f32 func_L01_0040DF68(f32 x) {
    return D_001D5310 * x;
}

s32 func_L01_0040DF78(s32 x) {
    return (s32)((f32)x * D_001D5310 + 0.5f);
}

f32 func_L01_0040DFA0(f32 x) {
    return D_001D5314 * x;
}

f32 func_L01_0040DFB0(f32 x) {
    return D_001D5318 * x;
}
