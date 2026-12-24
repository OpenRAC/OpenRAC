// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#include "frontbin_3CE780_common.h"

static void s(uint32_t* a) {
    sky_seed(a);
    a[0] = rnd(20);
    idx_seed(a[1], a[3], 24);
    a[4] = rnd(3) ? rnd(4) : (uint32_t)-1;
}

#define SEED(a) s(a)
