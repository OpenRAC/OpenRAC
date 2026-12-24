/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's joint subset matrices of frontbin (the front end's program), in C:
 * hand-written assembly in the decompilation (ASM_FUNC in src/frontbin/3C6FB0.c). Written from
 * what the routine's instructions do, in the same order; handdiff.py checks it against hostgen's
 * translation of the retail routine. */
#include "common.h"

typedef struct {
    u32 w[4];
} Quad;

typedef struct {
    Quad row[4];
} JointMatrix;

/* The marks of the wanted joints (bytes 0 to 127) and then the wanted joints themselves. */
extern u8 D_002DA200[];
extern s32 func_003CA608(void *obj, u8 *marks);

/* For each entry of `list` it marks the joints of that entry's chain, has func_003CA608 compute
 * them into the scratchpad, and copies the matrix of the last joint of each chain to `out`.
 * Returns the address of the last matrix written. */
s32 func_003CA4A0(u8 *obj, s32 count, s32 *list, u8 *out) {
    u8 *table = *(u8 **)(*(u8 **)(obj + 36) + 28);
    u8 *marks = D_002DA200;
    u32 *clear = (u32 *)((u32)marks & ~15);
    s32 *next = list;
    u32 max = 0;
    s32 left;
    u8 *last;
    u8 *wanted;
    int i;

    for (i = 0; i < 32; i++) {
        clear[i] = 0;
    }

    left = count;
    wanted = marks + 0x80;
    do {
        u8 *chain = *(u8 **)(table + (*next++ << 2) + 4);
        s32 n = *(u16 *)chain;
        u32 joint;

        do {
            joint = chain[4];
            chain++;
            n--;
            marks[joint] = 1;
        } while (n > 0);
        *wanted++ = joint;
        left--;
        if (joint > max) {
            max = joint;
        }
    } while (left > 0);

    marks[127] = max + 1;
    marks[max] = 0xFF;
    func_003CA608(obj, marks);

    wanted = D_002DA200 + 0x80;
    left = count;
    last = out - 64;
    do {
        u32 joint = *wanted++;
        JointMatrix matrix;

        left--;
        matrix = *(JointMatrix *)((0x70000000 + (joint << 6)) & ~15);
        last += 64;
        *(JointMatrix *)((u32)last & ~15) = matrix;
    } while (left > 0);
    return (s32)last;
}
