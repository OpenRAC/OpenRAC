// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#include "frontbin_3CE780_common.h"

static void s(uint32_t* a) {
    sky_seed(a);
    a[2] = rnd(40);
}

#define SEED(a) s(a)
