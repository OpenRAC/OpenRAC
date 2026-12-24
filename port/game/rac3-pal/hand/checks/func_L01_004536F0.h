// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A creature and its record, with plain vectors and each way it can be hit. */
/* As rnd: the generator's words of one trial are alike from call to call, these are not. */
static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

static void seed_(uint32_t* a) {
    const uint32_t obj = 0x01810000u, e = 0x01820000u, v = 0x01830000u, own = 0x01840000u, t = 0x01850000u;
    a[0] = obj, a[1] = e, a[2] = v, a[3] = rnd(8), a[4] = rnd(3) ? 0xFFFFFFFFu : rnd(6);
    W32(obj + 0x68, own), W32(own + 0x1C, rnd(2) ? t : 0), WF(t, rndf(0, 9));
    for (uint32_t i = 0; i < 4; i++) {
        WF(obj + 0x10 + 4 * i, rndf(-90, 90)), WF(v + 4 * i, rndf(-2, 2)), WF(e + 0x80 + 4 * i, rndf(-9, 9));
    }
    for (uint32_t i = 0x1C; i <= 0x34; i += 4) {
        WF(e + i, rndf(-2, 2));
    }
    W8(e + 0x11, rnd(2) ? 0xFF : rnd(9)), W8(e + 0x12, rnd(2) ? 0xFF : rnd(9)), W8(e + 0x16, rnd(2) ? 0xFF : rnd(9));
    W8(e + 0x17, rnd(2) ? 0xFF : rnd(9)), W8(e + 0x76, rnd(2)), W32(0x001D673Cu, rnd(2));
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) ((kind) == 'f' ? fbits(rndf(-1, 3)) : mixed_(2))
