// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* 0 or 1 strings (of 7: rnd(8)), some null, of up to 99 characters; memory runs out now and then. */
/* As rnd: the generator's words of one trial are alike from call to call, these are not. */
static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

#ifndef MOST
#define MOST 1
#endif
#define SEED(a)                                                     \
    do {                                                            \
        a[0] = rnd(MOST + 1);                                       \
        for (int i = 1; i <= MOST; i++) a[i] = rnd(4) ? arena() : 0; \
    } while (0)
#define RETURNS(at, n, kind) (at == 0x120884 ? mixed_(100) : mixed_(6) ? arena() : 0)
