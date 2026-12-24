// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A player in a channel of each kind of name, and a lobby. The words the call reads the name's numbers into
 * hold one number over the whole dead stack: often the own clan's. */
/* As rnd: the generator's words of one trial are alike from call to call, these are not. */
static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

static void seed_(uint32_t* a) {
    static const char kinds[][3] = {"CY", "CR", "CC", "CX", "HR", "XY"};
    const uint32_t lobby = 0x01810000u, name = 0x01820000u, clan = rnd(5), number = rnd(3) ? clan : rnd(5);
    const char* kind = kinds[rnd(6)];
    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        W32(p, number);
    }
    W32(0x24D760, lobby);
    W32(lobby + 0x38, 0x01811000u), W32(0x01811000u, clan);
    W32(lobby + 0x3C, 0x01812000u);
    W32(lobby + 0x4C, 0x01813000u), W32(0x01813000u, rnd(4));
    W32(a[0] + 0x2AC, rnd(2) ? 3 : rnd(5));
    W32(a[0] + 0x2B0, rnd(6) ? rnd(8) : ~0u);
    W8(a[0] + 0x2B4, rnd(6) != 0);
    W8(name + 0x1C, kind[0]), W8(name + 0x1D, kind[1]);
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (at == 0x6DB750 ? (mixed_(6) ? 0x01820000u : 0) : mixed_(4) ? mixed_(100) : 0)
