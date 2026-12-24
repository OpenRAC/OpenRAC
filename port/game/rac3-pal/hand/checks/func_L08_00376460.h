// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* An aim at the things of a list: some of a class to pass over, each of which may be near, in sight and named by the
 * aim before; the ray between hits nothing, one to pass through, or the thing itself. */
#include "called.h"
static const uint32_t hero_ = 0x01838000u, things_ = 0x01840000u, infos_ = 0x01850000u, hit_ = 0x001E8A98u;
static bool plain_;
static void seed_(uint32_t* a) {
    static const uint32_t passed[] = {0x1BC3, 0x189B, 0x1D3E, 0x1A90};
    const uint32_t self = 0x01830000u, aim = 0x01831000u, count = 1 + rnd(8);
    plain_ = rnd(3) == 0;
    a[0] = self, a[1] = 0x01832000u, a[2] = 0x01832100u, a[3] = 0x01832200u;
    WF(a[2], rndf(-3, 3)), WF(a[3], rndf(-1, 1));
    W32(self + 0x68, aim), W32(aim + 0x10, things_ + 0x100 * rnd(16));
    W32(0x001A4BE0u + 0x25C0, hero_), W16(0x001A4BE0u + 0x368, rnd(2)), WF(0x001A4BE0u + 0x344, rndf(0, 1));
    WF(0x001A4BE0u + 0x80, rndf(-3, 3)), WF(0x001A4BE0u + 0x84, rndf(-3, 3));
    W32(0x001D673Cu, 0), W32(0x001D6740u, 0), WF(0x001DD874u, rndf(5, 40)), WF(0x001DD870u, rndf(5, 90));
    for (uint32_t i = 0; i < 4; i++) {
        WF(a[1] + 4 * i, rndf(-3, 3)), WF(hit_ + 8 + 4 * i, rndf(-3, 3));
        WF(hero_ + 0x10 + 4 * i, rndf(-3, 3)), WF(hero_ + 0xC0 + 4 * i, rndf(-1, 1)), WF(hero_ + 0xE0 + 4 * i, rndf(-1, 1));
    }
    WF(hero_ + 0xF8, rndf(-3, 3));
    for (uint32_t i = 0; i < 16; i++) {
        const uint32_t m = things_ + 0x100 * i, v = infos_ + 0x80 * i;
        for (uint32_t j = 0; j < 16; j += 4) {
            WF(m + 0x10 + j, rndf(-3, 3)), WF(m + 0xE0 + j, rndf(-1, 1));
        }
        W8(m + 0x20, rnd(8) ? 1 : 0xFC + rnd(3)), W32(m + 0x24, rnd(12) ? v : 0), W8(v + 0x46, rnd(10) ? 5 : 4);
        W16(m + 0xAA, rnd(3) ? 100 + i : passed[rnd(4)]), W32(v + 0x10, 1 + rnd(1000));
        W8(infos_ + 0x1000 + 0x80 * i + 0xE, rnd(10) ? 1 : 3), W8(infos_ + 0x1000 + 0x80 * i + 0xA, rnd(64));
        WF(infos_ + 0x1000 + 0x80 * i + 0x10, rndf(0, 2));
        W32(0x0021C2E0u + 4 * i, i < count ? m : 0);
    }
    W32(hit_, rnd(5) ? things_ + 0x100 * rnd(16) : 0);
}
static void called_(uint32_t at, const std::vector<uint32_t>& args) {
    if (at == 0x003F1B40u) {
        vector_out_(args[0], args[1], args[2]);
    }
    if (at == 0x00426780u) {   // from two angles and a length
        vector_out_(args[0], hero_ + 0xE0, args[1]);
    }
}
static uint32_t returns_(uint32_t at, size_t n, char kind) {
    if (at == 0x00426198u) {
        return mixed_(15) ? infos_ + 0x1000 + 0x80 * mixed_(16) : 0;
    }
    if (kind == 'f') {
        return fbits(mixed_(3) ? rndf(0, 2.4f) * (mixed_(2) ? 1.0f : 0.2f) : rndf(-1, 12));
    }
    return n > 1 ? mixed_(plain_ ? 5 : 2) == 0 : rnd(9) == 0;
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at, n, kind)
