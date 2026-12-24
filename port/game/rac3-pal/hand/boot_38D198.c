/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The boot program's dot product, in C: hand-written assembly in the decompilation. */
#include "common.h"

/* Returns the dot product of a and b over x, y and z. */
f32 func_0038D248(f32 *a, f32 *b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
