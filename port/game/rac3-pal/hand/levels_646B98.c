/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's multiplayer hero's turn, with the numbers of the 60 Hz patch (tables/pal60.tsv) in the
 * helper it inlines. */
#include "common.h"

static __inline__ void Move_00646B98_60(u8 *o, f32 t) {
    func_003C41A0(o + 0x132C, t, 0.00888888910f, 0.00888888910f, 1.06666672f, o + 0x1330);
    func_0038CF68(o + 0x1180, *(s32 *)(o + 0x1288) + 0x20, *(f32 *)(o + 0x132C));
    __asm__ __volatile__(
        "lqc2 $vf1, 0x1180(%0)\n"
        "lqc2 $vf2, 0xA0(%0)\n"
        "vadd.xyz $vf1, $vf1, $vf2\n"
        "sqc2 $vf1, 0x1180(%0)\n"
        : : "r"(o) : "memory");
}

void func_L39_00646B98(u8 *o) {
    f32 t;
    f32 d;

    if (*(f32 *)(o + 0x132C) == 0.0f) {
        *(f32 *)(o + 0x132C) = 1.15f;
    }
    if (*(s32 *)(o + 0x1310) == 1) {
        t = 2.0f;
    } else {
        if (((DecEq_00646B98(o + 0x19E4, 4) || DecEq_00646B98(o + 0x19E4, 0x15)) && *(s32 *)(o + 0x1310) == 2) ||
            o[0x24FD] != 0) {
            t = 0.6f;
        } else {
            t = 1.15f;
        }
        if (DecEq_00646B98(o + 0x19E6, 3)) {
            t = 1.75f;
        }
    }
    *(vu0_q *)(o + 0x1170) = *(vu0_q *)(o + 0x140);
    if (*(s32 *)(o + 0x1310) == 1) {
        if (!DecEq_00646B98(o + 0x19E6, 4)) {
            *(s32 *)(o + 0x1334) = 0;
        } else if (!DecEq_00646B98(o + 0x19E4, 0x83)) {
            if (*(f32 *)(o + 0x2AC) < 3.0f && *(s32 *)(o + 0x1334) == 0) {
                func_L39_00632558(o, o + 0x1170, o + 0x140, 0.0f);
                *(f32 *)(o + 0x132C) -= func_L39_00632678(o, (f32 *)(o + 0x140));
                d = func_0038CF00(o + 0x260, o + 0xA0);
                if (d > 1.0f) {
                    d = *(f32 *)(o + 0x2AC);
                }
                t = 2.0f - d;
            } else {
                *(s32 *)(o + 0x1334) = 1;
            }
        } else {
            *(s32 *)(o + 0x1334) = 0;
        }
    }
    Move_00646B98_60(o, t);
    if (DecEq_00646B98(o + 0x19E6, 0x19) || DecEq_00646B98(o + 0x19E4, 0x68)) {
        f32 f = *(f32 *)(o + 0x2C4) + 0.75f;
        if (*(f32 *)(o + 0x1188) < f) {
            *(f32 *)(o + 0x1188) = f;
        }
    }
}
