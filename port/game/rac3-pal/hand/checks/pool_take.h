// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#include "pool.h"

static void seed_(uint32_t*) {
    pool_seed();
}

#define SEED(a) seed_(a)
