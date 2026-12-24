/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Three vector routines of the multiplayer program that nothing calls, in C: the decompilation has them
 * as inline VU0 assembly. Each stores registers it never set, the caller's leftovers (zeros here), and
 * goes on into the routine that the levels do call. */
#include "common.h"
#include "vu0.h"

extern void func_0013D528(void* dst, void* src);
extern void func_0013D590(void* dst, void* src, f32 scale);
extern void func_0013D5C0(void* matrix);

/* Writes src's direction to dst (mp_core_13D528.c). */
void func_0013D508(void* dst, void* src) {
    qzero((u32)dst & ~15u);
    func_0013D528(dst, src);
}

/* Writes src times scale to dst, and zeros 0x30 bytes further on. */
void func_0013D568(void* dst, void* src, f32 scale) {
    qzero(((u32)dst + 0x30) & ~15u);
    qzero((u32)dst & ~15u);
    func_0013D590(dst, src, scale);
}

/* Writes the identity to a matrix, over all it stored first. */
void func_0013D5A8(void* matrix) {
    func_0013D5C0(matrix);
}
