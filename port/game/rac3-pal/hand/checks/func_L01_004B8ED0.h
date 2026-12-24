// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The frame's state: the hero's, the menus', the buttons and the level, near the numbers it is compared with. */
static uint32_t mixed_(uint32_t n) {
    uint64_t x = next64() * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 32)) * 0xD1342543DE82EF95ull;
    return static_cast<uint32_t>((x >> 33) % n);
}

static void seed_(void) {
    static const uint32_t states[] = {0, 0x16, 0x1C, 0x31, 0x39, 0x58, 0x5C, 0x5F, 0x74, 0xB0, 1, 2};
    static const uint32_t kinds[] = {0x905, 0x85C, 0xEEF, 0x10EE, 0x1A17, 3};
    static const uint32_t levels[] = {0x1A, 0x1D, 0x1E, 0x23, 0x24, 3, 11, 20};
    const uint32_t hero = 0x001A4BE0u, pad = 0x01810000u, held = 0x01820000u;
    W32(0x001D6694u, mixed_(6) == 0), W8(0x001D672Du, mixed_(2)), W32(0x001D4CECu, mixed_(4) ? 0 : mixed_(0x800));
    W32(hero + 0x25C4, mixed_(3) ? states[10 + mixed_(2)] : states[mixed_(12)]), W32(hero + 0x25CC, mixed_(9) ? 0 : 0x16);
    W32(hero + 0x19E0, mixed_(3) ? held : 0), W16(held + 0xAA, kinds[mixed_(6)]);
    W8(hero + 0x25F2, mixed_(5) == 0), W8(hero + 0x25E4, mixed_(5)), W8(hero + 0x121C, mixed_(4)), W32(hero + 0x1228, mixed_(2) ? 9 : 0);
    W16(hero + 0x1E0, mixed_(5) == 0), W32(0x001D52FCu, pad);
    W32(pad + 0x1B0, mixed_(2) ? 0x10 : 0), W32(pad + 0x1A4, (mixed_(4) ? 0 : 0x10) | (mixed_(3) ? 0 : 0x800) | (mixed_(2) ? 0x100 : 0) | (mixed_(3) ? 0 : 0x200));
    W32(0x001DFB48u, mixed_(6) ? 8 + mixed_(3) : mixed_(8)), WF(0x001DF950u, mixed_(3) ? 0.0f : rndf(0, 1)), W32(0x002D15F0u, mixed_(5) == 0);
    W8(0x00143A06u, mixed_(5) != 0), W32(0x001DAB2Cu, mixed_(4)), W32(0x001DAB30u, mixed_(3) == 0), W32(0x001D4CF4u, mixed_(5) == 0);
    W32(0x001D673Cu, mixed_(2)), W32(0x001D6740u, mixed_(3) == 0), W32(0x001D545Cu, levels[mixed_(8)]), W32(0x001D4C38u, mixed_(5000));
    W16(0x001A7C10u + 0x1A4, mixed_(2) ? 0xFFFE + mixed_(2) : mixed_(99)), W16(0x001A7C10u + 0x6C, mixed_(2) ? 0xFFFE + mixed_(2) : mixed_(99));
    W32(0x001A7C10u + 0x1A8, mixed_(5000)), W32(0x001A7C10u + 0x70, mixed_(5000)), W32(0x001DFC28u, mixed_(4) == 0), W32(0x001D6698u, mixed_(2));
    W32(0x00142660u, mixed_(2) ? 99999998 + mixed_(4) : mixed_(9999));
}
#define SEED(a) seed_()
/* func_L01_00432F50 returns a byte. */
#define RETURNS(at, n, kind) ((at) == 0x432F50u || (at) == 0x4B8EC8u || (at) == 0x45A520u ? mixed_(4) == 0 : mixed_(3) == 0)
