// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A sky object with up to three parts, the level it is in and where the player is. */
static void seed_(uint32_t* a) {
    static const uint32_t levels[] = {11, 11, 12, 18, 3};
    const uint32_t obj = 0x01810000u, player = 0x001A4BE0u, list = 0x0023AC70u, parts = 0x01820000u, count = rnd(4);
    a[0] = obj, a[1] = rnd(2);
    for (uint32_t p = 0; p < 4; p++) {
        const uint32_t o = p ? parts + 0x200 * p : obj;
        for (uint32_t i = 0; i < 0x20; i += 4) {
            WF(o + i, rndf(-90, 90));
        }
        for (uint32_t i = 0xC0; i < 0x100; i += 4) {
            WF(o + i, rndf(-3, 3));
        }
        W32(o + 0x24, o + 0x140), W32(o + 0x68, o + 0x180), W16(o + 0x34, rnd(0x10000)), W32(o + 0x98, rnd(2)), W8(o + 0xBC, rnd(2));
        W32(list + 4 * p, p < count ? parts + 0x200 * (p + 1) : 0);
    }
    W32(parts + 0x624, parts + 0x740), W32(parts + 0x668, parts + 0x780);
    for (uint32_t i = 0; i < 4; i++) {
        WF(player + 0x80 + 4 * i, rndf(-90, 90)), WF(player + 0xB0 + 4 * i, rndf(-90, 90)), WF(player + 0xE0 + 4 * i, rndf(-90, 90));
        WF(0x001EAA20u + 4 * i, rndf(-90, 90)), WF(0x001D9930u + 4 * i, rndf(-9, 9)), WF(0x0023ACC0u + 4 * i, rndf(-9, 9));
    }
    W32(player + 0x360, rnd(4)), W32(player + 0x35C, parts + 0x200 * (1 + rnd(3))), W32(player + 0x25C0, arena());
    WF(0x001D991Cu, rndf(-3, 3)), WF(0x001D9920u, rndf(-90, 90)), W32(0x001D545Cu, levels[rnd(5)]);
    W32(0x001D6694u, rnd(2) ? 0 : 2 * rnd(4)), W32(0x001D673Cu, rnd(2));
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) ((kind) == 'f' ? fbits(rnd(4) ? rndf(-10, 150) : 0.0f) : rnd(5) - 1)
