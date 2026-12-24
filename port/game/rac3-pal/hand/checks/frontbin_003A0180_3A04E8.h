// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* sensible input: 1..24 vertices, bone indices inside the scratchpad's 128 matrices */
static void sk(uint32_t* a, int stride) {
    a[2] = 1 + rnd(24);
    for (uint32_t i = 0; i <= a[2]; i++) {
        if (stride == 16) {
            W16(a[0] + i * 16 + 6, rnd(128));
        }
    }
}

#define SEED(a) sk(a, 16)
