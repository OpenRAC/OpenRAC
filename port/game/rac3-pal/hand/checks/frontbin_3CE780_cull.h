// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#include "frontbin_3CE780_common.h"

static void s(uint32_t* a) {
    sky_seed(a);
    a[1] = 1 + rnd(30);
}

#define SEED(a) s(a)
// The routine changes registers of the sky the C has no use for.
#undef AFTER_DISC
