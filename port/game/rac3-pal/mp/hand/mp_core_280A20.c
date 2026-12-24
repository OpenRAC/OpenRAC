/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The multiplayer program's difference of two angles (hand-written assembly), in C. */
#include "common.h"

#define PI 3.1415927f

/* How far apart two angles are, the shorter way round: both are within a turn. */
f32 func_00280A20(f32 a, f32 b) {
    f32 apart = __builtin_fabsf(a - b);

    return apart < PI ? apart : PI + PI - apart;
}
