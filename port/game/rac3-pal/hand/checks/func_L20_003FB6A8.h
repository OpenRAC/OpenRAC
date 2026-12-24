// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The boss's two mobys, their own data, a target, paths and spots; every mode and state. */
/* As rnd: the generator's words of one trial are alike from call to call, these are not. */
static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

static void seed_(uint32_t* a) {
    const uint32_t m = a[0] = 0x01810000u, pv = 0x01811000u, twin = 0x01812000u, target = 0x01813000u;
    const uint32_t other = 0x01814000u, mobys = 0x01820000u, paths = 0x01830000u, spots = 0x01840000u;
    const uint32_t areas = 0x01850000u, lists = 0x01860000u, classes = 0x01870000u;
    const float unset = rndf(-9, 9);
    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        WF(p, unset);
    }
    for (uint32_t p = 0x1DF5C0; p < 0x1DF674; p += 4) {
        WF(p, rndf(0, 3));
    }
    W32(0x1DF668, mixed_(200)), W32(0x1DF66C, mixed_(200));
    W32(0x1DEBEC, mixed_(40) != 0), W32(0x1DEBF0, mixed_(40) == 0), W32(0x1DFD40, mixed_(4) ? 3 : mixed_(3));
    W32(0x1E029C, mobys), W32(0x1E0380, spots), W32(0x1DFE4C, areas), W32(0x1E02D8, mixed_(5) ? 4 : 0);
    for (uint32_t i = 0; i < 4; i++) {
        const uint32_t path = paths + 0x100 * i, list = lists + 0x40 * i, n = 1 + mixed_(4);
        W32(0x21E880 + 4 * i, path), W32(path, n);
        W32(0x21CFE0 + 4 * i, mixed_(4) ? list : 0);
        for (uint32_t k = 0; k < 4; k++) W16(list + 2 * k, mixed_(8) | (k == 3 ? 0x8000 : 0));
        W16(areas + 0x30 * i + 0x32, mixed_(4)), W32(areas + 0x30 * i + 0x40, lists + 0x400 + 0x20 * i);
        for (uint32_t k = 0; k < 4; k++) W32(lists + 0x400 + 0x20 * i + 4 * k, mixed_(8));
    }
    for (uint32_t i = 0; i < 8; i++) {
        W32(mobys + 0x100 * i + 0x68, 0x01880000u + 0x400 * i), W8(mobys + 0x100 * i + 0x20, mixed_(3) ? mixed_(9) : 0xFD + mixed_(2));
    }
    for (const uint32_t p : {m, twin, other}) {
        W32(p + 0x68, pv), W32(p + 0x24, classes), W8(p + 0x60, mixed_(4)), W16(p + 0x34, mixed_(65536));
    }
    W8(m + 0x20, 1 + mixed_(18)), W8(m + 0x21, mixed_(4)), W8(m + 0x95, mixed_(6)), W8(m + 0xBC, mixed_(3) == 0);
    W8(m + 0x94, mixed_(19)), W8(m + 0x42, mixed_(2) ? mixed_(0x15) : 7), W8(m + 0x43, mixed_(0x15));
    W16(m + 0x96, mixed_(200));
    W32(pv + 0x3C8, mixed_(20) == 0), WF(pv + 0x30, mixed_(12) ? rndf(0, 50) : rndf(-5, 0));
    W32(pv + 0x3EC, twin), W32(pv + 0x3F0, mixed_(3) ? other : 0), W32(pv + 0x230, target);
    W32(pv + 0x2A0, mixed_(2) ? target : other), W16(pv + 0x234, mixed_(3)), W32(pv + 0x3A0, mixed_(2));
    for (const uint32_t at : {0x380u, 0x384u, 0x388u, 0x390u, 0x3A4u, 0x38Cu}) W32(pv + at, mixed_(4));
    if (mixed_(2)) W32(pv + 0x390, ~0u);
    if (mixed_(4) == 0) W32(pv + 0x38C, ~0u);
    if (mixed_(3) == 0) W32(pv + 0x3A4, 0);
    for (const uint32_t at : {0x3BAu, 0x3D6u, 0x3D8u, 0x3DAu, 0x3F4u, 0x3F6u}) W16(pv + at, mixed_(3) == 0);
    W16(pv + 0x3F6, mixed_(3) != 0), W32(pv + 0x3E0, mixed_(8)), W32(pv + 0x3E4, mixed_(4)), W32(pv + 0x3DC, mixed_(12));
    W32(pv + 0x394, mixed_(4)), W32(pv + 0x39C, mixed_(3)), W32(pv + 0x3F8, mixed_(2)), W32(pv + 0x3FC, mixed_(2));
    WF(pv + 0x3B0, rndf(0, 1.2f)), W8(pv + 0x5F, mixed_(3) == 0);
    WF(m + 0x18, rndf(-3, 3)), WF(pv + 0x100, rndf(-3, 3)), WF(pv + 0xA0, rndf(0, 2)), WF(pv + 0xA4, rndf(0, 2));
    if (mixed_(30) == 0) {
        /* no twin, in the state that asks for one */
        W8(m + 0x20, 8), W8(m + 0x95, 4), WF(pv + 0x3B0, 2), W32(pv + 0x3EC, 0);
    } else if (mixed_(30) == 0) {
        /* what the code writes to the twin at 0x48 is the hit points it looks at again: none are left */
        W32(pv + 0x3EC, pv + 0x30 - 0x48), W8(m + 0x95, 3), W8(m + 0x42, 0x10), WF(0x1DF664, -1), WF(pv + 0x30, 5);
        W32(pv + 0x30 - 0x48 + 0x24, classes);
    } else if (mixed_(8) == 0) {
        W8(m + 0x20, 10), W32(pv + 0x3E0, 2 + mixed_(2)); /* along a path */
    }
}

static uint32_t returns_(char kind) {
    if (kind == 'f') {
        return fbits(mixed_(3) ? rndf(0, 3) : rndf(-3, 3));
    }
    return mixed_(2) ? 0 : 1 + mixed_(3);
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(kind)
