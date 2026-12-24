// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A verify context with a chain of 1 to 5 certificates, a store and callbacks (or none). */
/* As rnd: the generator's words of one trial are alike from call to call, these are not. */
static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

static void seed_(uint32_t* a) {
    const uint32_t c = a[0], store = 0x01810000u, chain = 0x01811000u, items = 0x01812000u, n = 1 + rnd(5);
    const uint32_t unset = rnd(16);
    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        W32(p, unset);
    }
    W32(store + 0xC, rnd(2) ? 0x00100100u : 0), W32(store + 0x10, rnd(3) ? 0x00100200u : 0);
    W32(chain, n), W32(chain + 4, items);
    for (uint32_t i = 0; i < 16; i++) {
        W32(items + 4 * i, 0x01820000u + 0x100 * i), W32(0x01820010u + 0x100 * i, rnd(3) == 0);
    }
    W32(c, store), W32(c + 8, rnd(12) ? arena() : 0), W32(c + 0xC, rnd(3) ? arena() : 0);
    W32(c + 0x10, rnd(9)), W32(c + 0x18, rnd(6)), W32(c + 0x1C, rnd(4) ? chain : 0);
    if (NAME[13] == '8') {
        W32(c + 0x1C, chain);
    }
}

static uint32_t returns_(uint32_t at) {
    switch (at) {
        case 0x4CC228: return mixed_(6) ? 0x01811000u : 0;
        case 0x4F16C0: return mixed_(3) != 0;
        case 0x4F1BB8: return mixed_(2) ? 1 : mixed_(4) - 1;
        case 0x4F20E0:
        case 0x5060F8: return mixed_(3) - 1;
        default: return mixed_(6) ? arena() : 0;
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at)
