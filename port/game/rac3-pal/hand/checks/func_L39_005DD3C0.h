// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* As rnd: the generator's words of one trial are alike from call to call, these are not. */
static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

static void seed_(uint32_t* a) {
    const uint32_t p = a[0] = 0x01810000u, pad = 0x01814000u, g = 0x01815000u, e = 0x01817000u, mobys = 0x01820000u;
    const uint32_t team = rnd(2);
    W32(p + 0x2534, pad), W32(pad + 0x1C4, rnd(3) ? static_cast<uint32_t>(next64()) & 0xF000 : 0);
    W32(p + 0x2558, g), W32(g + 0xC60, rnd(2) ? ~0u : rnd(8)), W32(g + 0xC64, rnd(8) - 1);
    W32(p + 0x2548, team), W8(p + 0x24C9, rnd(2));
    W32(0x352B4C, e), W32(0x24BF5C, mobys);
    for (uint32_t i = 0; i < 8; i++) {
        W32(e + 0x60 + 4 * i, rnd(5) ? rnd(50) : ~0u), W32(e + 0xA8 + 4 * i, rnd(4) ? team : 1 - team);
        W32(e + 0x40 + 4 * i, rnd(50));
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) \
    (kind == 'f' ? fbits(mixed_(9) ? rndf(-2, 2) : 0) : at == 0x61CFC0 ? mixed_(3) == 0 : mixed_(8))
