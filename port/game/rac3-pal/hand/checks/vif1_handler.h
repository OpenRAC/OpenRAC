// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The VIF1 channel: every tag the handler knows, some it does not, and a queue that may be empty. */
static void seed_(uint32_t*) {
    static const uint32_t tags[] =
        {0x02010000,
         0x02020000,
         0x02040000,
         0x02080000,
         0x02030000,
         0x02000000,
         0x02100000,
         0x00010000};
    W32(0x10009000,
        (rnd(4) ? tags[rnd(8)] : rnd(0x04000000)) | (rnd(4) ? 0 : 0x70000000) | (rnd(8) ? 4 : 0)
            | rnd(2) | rnd(4) << 28);
    W32(0x10009030, rnd(8) ? 16 + rnd(4096) * 16 : 0);
    W32(0x1D8014, rnd(256));
}

#define SEED(a) seed_(a)
