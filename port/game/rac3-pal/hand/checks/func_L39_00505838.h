// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A list of up to 5 items with data of their own, not over one another as random memory has them. */
/* As rnd: the generator's words of one trial are alike from call to call, these are not. */
static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

static void seed_(uint32_t* a) {
    const uint32_t list = a[0] = 0x01810000u, items = 0x01811000u, n = rnd(6);
    W32(list + 4, n), W32(list + 0xC, items), W32(list + 0x10, rnd(2) ? arena() : 0);
    for (uint32_t i = 0; i < 6; i++) {
        const uint32_t item = 0x01812000u + 0x20 * i;
        W32(items + 4 * i, item);
        W32(item + 0xC, rnd(4) ? arena() : 0), W32(item + 0x10, rnd(4) ? rnd(100) : 0), W32(item + 0x14, rnd(8));
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (mixed_(6) ? 0x01830000u : 0)
