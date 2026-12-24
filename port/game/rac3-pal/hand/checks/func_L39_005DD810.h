// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A player's HUD in a match: eight players, eight vehicles, mobys and hidden bytes that say what they hold. */
/* As rnd: the generator's words of one trial are alike from call to call, these are not. */
static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

/* Hides a value in the byte at `at`, as column n of the table the code reads it back through. */
static uint32_t hidden_(uint32_t at, uint32_t n, uint32_t value, int step) {
    const uint32_t k = (at - n) & 7, low = static_cast<uint32_t>(next64());
    const uint32_t w[2] = {low, value ^ low ^ at};
    for (int i = 0; i < 8; i++) {
        W8(0x4997E0 + n + 1 + ((k + step * i) & 7) * 255, w[i / 4] >> (i % 4 * 8));
    }
    return n;
}

static void seed_(uint32_t* a) {
    const uint32_t g = 0x01810000u, state = 0x01814000u, e = 0x01816000u, obj = 0x01817000u, vt = 0x01818000u;
    const uint32_t vehicles = 0x01820000u, mobys = 0x01830000u;
    const float unset = rndf(-1, 1);
    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        WF(p, unset);
    }
    for (uint32_t i = 0; i < 2; i++) {
        W32(0x2438D8 + 4 * i, mixed_(4) ? 0 : mixed_(3)), W8(0x2438E8 + i, mixed_(6) == 0);
        W8(0x24C3F8 + i, mixed_(5) != 0), W32(0x24C400 + 4 * i, mixed_(2) ? 0 : mixed_(9));
        W32(0x24C420 + 4 * i, mixed_(2) ? 7 : ~0u - 6), W32(0x24C430 + 4 * i, mixed_(2) ? 7 : ~0u - 6);
    }
    W32(g + 0x2558, state);
    W32(state + 0xC60, mixed_(2) ? ~0u : mixed_(8)), W32(state + 0xC64, mixed_(2) ? ~0u : mixed_(8));
    if (mixed_(4) == 0) {
        W32(state + 0xC60, ~0u), W32(state + 0xC64, ~0u);
    }
    W8(g + 0x19E4, mixed_(4) ? hidden_(g + 0x19E4, 1, mixed_(2) ? 0x90 : mixed_(200), 5) : 0);
    W8(g + 0x31C, mixed_(6) ? hidden_(g + 0x31C, 2, (mixed_(2) ? mixed_(2000) : mixed_(2) ? 0 : mixed_(65536)) * 0x10001u, 3) : 0);
    W32(g + 0x2524, mobys), W32(g + 0x2528, mixed_(3) ? 0 : vehicles), W32(g + 0x2548, mixed_(2));
    W32(0x24CD54, mixed_(2)), W32(obj + 8, vt), W32(vt + 0x10, 0x00100100u), W8(obj + 0x3B, mixed_(3) ? mixed_(256) : 0);
    W32(0x245D00, mixed_(3)), W32(0x24112C, mixed_(64)), W32(0x241120, 0x01819000u), W32(0x01819000u, 1 + mixed_(4));
    W32(0x352B4C, e), W32(0x24BF5C, mobys);
    for (uint32_t i = 0; i < 8; i++) {
        const uint32_t p = 0x01840000u + 0x3000 * i, v = vehicles + 0x1000 * i, m = mobys + 0x100 * i;
        static const uint16_t models[] = {0x107C, 0x107E, 0x10C2, 0x1000, 0x2000};
        W32(e + 0x40 + 4 * i, mixed_(8)), W32(e + 0x60 + 4 * i, mixed_(8)), W32(e + 0xA8 + 4 * i, mixed_(3));
        W32(0x24CE20 + 4 * i, mixed_(5) ? p : 0);
        W32(p + 0x2524, m), W32(p + 0x2528, mixed_(3) ? 0 : v), W32(p + 0x2548, mixed_(2));
        W8(p + 0x19E6, mixed_(5) ? hidden_(p + 0x19E6, 3 + i, mixed_(3) ? 0x14 : 3 + mixed_(4), 5) : 0);
        W32(v + 0x2D0, m), W32(v + 0x2D8, mixed_(2) ? p : 0), W32(v + 0x2DC, mixed_(2) ? p : 0);
        W16(m + 0xAA, models[mixed_(5)]), W8(m + 0xBC, mixed_(3) ? 0 : 6 + mixed_(3));
    }
    (void)a;
}

static uint32_t returns_(uint32_t at, char kind) {
    switch (at) {
        case 0x611F88: return mixed_(2);
        case 0x610490: return mixed_(10) != 0;
        case 0x61BF38: return 0x01810000u;
        case 0x60F850: return mixed_(5) ? 0x01817000u : 0;
        case 0x666F80: return mixed_(9);
        case 0x666F88: return mixed_(6) ? 0x01820000u + 0x1000 * mixed_(8) : 0;
        case 0x5DC4C0:
        case 0x5DC508: return mixed_(4) != 0;
        case 0x61CFC0: return mixed_(3) == 0;
        default: return kind == 'f' ? fbits(rndf(-3, 3)) : mixed_(6) ? 0x01850000u + 16 * mixed_(99) : 0;
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at, kind)
