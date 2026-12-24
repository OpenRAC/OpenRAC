/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's matrix copies of frontbin (the front end's program), in C: hand-written assembly
 * in the decompilation (ASM_FUNC in src/frontbin/math/set_scale_matrix.c) that moves a matrix's rows as quadwords
 * (lq, sq, the MMI word interleaves); the boot program's routines (boot_matrix.c) at frontbin's
 * addresses. Each function was written from what the routine's instructions do and in their order
 * (every row loaded before the first store); handdiff.py checks each against hostgen's translation
 * of the retail routine. A matrix is four rows of four floats; the routines read and write whole
 * quadwords, so the low four bits of each address are ignored.
 *
 * The functions frontbin's C declares nowhere return what the routine leaves in $v0, as hostgen's
 * translation of it does: the low word of the second row (lq into $v0) for the copies, 0 for the
 * transpose. func_0038D58C is the store of the fourth row in func_0038D570's delay slot, which the
 * catalogue lists as an entry of its own: it goes on into func_0038D590.
 *
 * Not here: the unit's routines that compute with VU0 (func_0038D5F0 and the rest), whose results
 * the translation leaves in VU0's registers too. */
#include "common.h"

typedef struct {
    u32 w[4];
} Row;

static Row load_row(u32 at) {
    return *(Row *)(at & ~15);
}

static void store_row(u32 at, Row r) {
    *(Row *)(at & ~15) = r;
}

/* sqc2 of $vf0, the vector unit's constant (0, 0, 0, 1). */
static void store_unit_w(u32 at) {
    u32 *w = (u32 *)(at & ~15);

    w[0] = 0;
    w[1] = 0;
    w[2] = 0;
    w[3] = 0x3F800000;
}

/* Copies the three rows of a matrix and makes the fourth (0, 0, 0, 1). */
s32 func_0038D570(s32 dst, s32 src) {
    u32 d = (u32)dst;
    u32 s = (u32)src;
    Row r0 = load_row(s);
    Row r1 = load_row(s + 16);
    Row r2 = load_row(s + 32);

    store_row(d, r0);
    store_row(d + 16, r1);
    store_row(d + 32, r2);
    store_unit_w(d + 48);
    return r1.w[0];
}

/* The fourth row (0, 0, 0, 1) first, then the three rows copied (func_0038D590). */
s32 func_0038D58C(s32 dst, s32 src) {
    u32 d = (u32)dst;
    u32 s = (u32)src;
    Row r0;
    Row r1;
    Row r2;

    store_unit_w(d + 48);
    r0 = load_row(s);
    r1 = load_row(s + 16);
    r2 = load_row(s + 32);
    store_row(d, r0);
    store_row(d + 16, r1);
    store_row(d + 32, r2);
    return r1.w[0];
}

/* Copies the three rows of a matrix. */
void func_0038D590(void *dst, void *src) {
    u32 d = (u32)dst;
    u32 s = (u32)src;
    Row r0 = load_row(s);
    Row r1 = load_row(s + 16);
    Row r2 = load_row(s + 32);

    store_row(d, r0);
    store_row(d + 16, r1);
    store_row(d + 32, r2);
}

/* Transposes the 3x3 part of a matrix (pextlw, pextuw, pcpyld, pcpyud): each new row is a column
 * with 0 as its fourth word; the fourth row becomes (0, 0, 0, 1), stored before the others. */
s32 func_0038D5B0(s32 dst, s32 src) {
    u32 d = (u32)dst;
    u32 s = (u32)src;
    Row a = load_row(s);
    Row b = load_row(s + 16);
    Row c = load_row(s + 32);
    Row r0;
    Row r1;
    Row r2;

    store_unit_w(d + 48);
    r0.w[0] = a.w[0];
    r0.w[1] = b.w[0];
    r0.w[2] = c.w[0];
    r0.w[3] = 0;
    r1.w[0] = a.w[1];
    r1.w[1] = b.w[1];
    r1.w[2] = c.w[1];
    r1.w[3] = 0;
    r2.w[0] = a.w[2];
    r2.w[1] = b.w[2];
    r2.w[2] = c.w[2];
    r2.w[3] = 0;
    store_row(d, r0);
    store_row(d + 16, r1);
    store_row(d + 32, r2);
    return 0;
}
