// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* func_L31_00412928, the same for the boot program is boot_3C7368_mobys_3C7D10.h: a moby in an 8x8 corner of the grid, listed in every cell of its box, moving to another box; block alloc/free stubbed. */
static uint32_t alloc_;

static uint32_t box_() {
    uint32_t x = rnd(4), y = rnd(4);
    return x | y << 8 | (x + rnd(3)) << 16 | (y + rnd(3)) << 24;
}

static void seed_(uint32_t* a) {
    uint32_t moby = 0x400000u + 0x100u * rnd(8), idx = (moby - 0x400000u) >> 8;
    int x, y, k;
    W32(0x1DF79C, 0x400000u);
    alloc_ = 600 + rnd(8);
    W32(moby + 164, rnd(6) ? box_() : 0xFFFFFFFFu);
    a[0] = moby;
    a[1] = rnd(8) ? box_() : 0xFFFFFFFFu;
    for (y = 0; y < 8; y++) {
        for (x = 0; x < 8; x++) {
            uint32_t c = 0x2003E0u + 4 * x + 256 * y, block = (8 * y + x) * 8;
            uint32_t o = R32(moby + 164);
            int held = !(o >> 31) && x >= (int)(o & 0xFF) && y >= (int)((o >> 8) & 0xFF)
                       && x <= (int)((o >> 16) & 0xFF) && y <= (int)(o >> 24);
            int cap = rnd(4), count;
            if (cap == 3) {
                cap = 4;
            }
            if (held && !cap) {
                cap = 1;
            }
            count = cap ? (rnd(3) == 0 ? cap * 16 : 1 + rnd(cap * 16)) : 0;
            W16(c, block);
            W8(c + 2, count);
            W8(c + 3, cap);
            for (k = 0; k < 64; k++) {
                W16(0x2003E0u + 0x4000 + 32 * block + 2 * k, 100 + rnd(100));
            }
            if (held) {
                W16(0x2003E0u + 0x4000 + 32 * block + 2 * rnd(count), idx);
            }
        }
    }
}

#define SEED(a) seed_(a)
#define RETURNS(at, n, r) (alloc_ + (uint32_t)((n) & 3))
