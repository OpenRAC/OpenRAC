// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* As rnd: the generator's words of one trial are alike from call to call, these are not. */
static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

static void seed_(uint32_t* a) {
    const uint32_t self = a[0], sub = 0x01810000u, ents = 0x01811000u, kind = rnd(4);
    const float unset = rnd(2) ? rndf(-1, 1) : rndf(-3, 3);
    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        WF(p, unset);
    }
    W32(self + 8, sub), W32(0x24BB6C, ents);
    for (uint32_t i = 0; i < 4; i++) {
        const uint32_t ent = ents + 32 * i;
        WF(ent, rndf(0, 2)), WF(ent + 4, rndf(3, 8)), W32(ent + 0xC, rnd(1000)), W8(ent + 0x18, rnd(2));
        W32(0x1FE020 + (i << 7) + 0x100, rnd(4) ? self : 0), W8(0x1FE020 + (i << 7) + 0xD0, rnd(4) != 0);
    }
    W32(sub, rnd(8) ? kind : ~0u), W32(sub + 4, rnd(10)), W32(sub + 8, rnd(3) ? rnd(100) : 0);
    W32(sub + 0x10, rnd(4) ? rnd(4) : ~0u), W32(sub + 0x14, rnd(4) ? rnd(4) : ~0u), W32(sub + 0x18, rnd(8));
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (kind == 'f' ? fbits(rndf(0, 9)) : mixed_(4) ? mixed_(4) : at == 0x5F35D8 ? ~0u : 0)
