// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Now and then the kind (0x42) that does not move.
#define SEED(a) W8(a[0] + 0x42, rnd(6) == 0)
