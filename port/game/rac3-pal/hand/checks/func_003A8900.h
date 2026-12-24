// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// The bind succeeds and the server is there; the answers come at once or after a poll or two. The other two ways are
// a failed bind, which stops the console for good, and a server not there yet, which binds again.
#define SEED(a) W32(0x001D4B2C, 1 + rnd(1000))
#define RETURNS(at, n, kind) ((at) == 0x00122A10u ? rnd(3) == 0 : 0)
