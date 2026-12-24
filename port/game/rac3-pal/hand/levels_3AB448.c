/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's setting of an object's place and turn, whose matching C takes the two vectors
 * by value: the console passes the addresses of copies, and the callers' calls are written so
 * (hostgen.json "signatures"). They are addresses here. */
#include "common.h"

typedef struct {
    u32 w[4];
} __attribute__((aligned(16))) Quad_003AB448;

void func_L01_003AB448(u8 *obj, u64 place, u64 turn) {
    Quad_003AB448 first = *(Quad_003AB448 *)((u32)place & ~15u);
    Quad_003AB448 second = *(Quad_003AB448 *)((u32)turn & ~15u);

    *(Quad_003AB448 *)((u32)(obj + 0x80) & ~15u) = first;
    *(Quad_003AB448 *)((u32)(obj + 0x90) & ~15u) = second;
}
