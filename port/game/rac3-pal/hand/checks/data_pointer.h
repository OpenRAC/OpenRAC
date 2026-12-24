// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// A moby: its own data is at the pointer at 0x68.
#define SEED(a) W32(a[0] + 0x68, arena())
