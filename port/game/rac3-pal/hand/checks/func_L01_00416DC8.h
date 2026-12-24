// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A dialog of each kind at each of its steps, the buttons pressed and the game's state it waits for. */
static uint32_t count_(void) {
    static const uint32_t near[] = {0, 1, 2, 29, 30, 31, 89, 90, 91, 119, 120, 121, 600, 0xFFFFFFFFu};
    return near[rnd(14)];
}

static void seed_(void) {
    static const uint32_t buttons[] = {0, 0x10, 0x20, 0x40, 0x50, 0x100, 0x400, 0x70};
    static const uint32_t states[] = {6, 6, 14, 15, 19, 20, 21, 21, 22, 24, 26, 8};
    const uint32_t d = 0x001EA6C0u, pad = 0x01810000u, objects = 0x01820000u, count = rnd(4);
    const uint32_t kind = rnd(3) == 0 ? 1 : rnd(3) == 0 ? 6 : 1 + rnd(12);
    W32(d + 0x40, kind), W32(d + 0x44, rnd(2) ? 0 : 1 + rnd(3)), W32(d + 0x54, rnd(9));
    W32(d + 0x58, kind == 8 ? rnd(5) - 1 : rnd(kind == 11 ? 7 : 5)), W32(d + 0x5C, count_()), W32(d + 0x60, rnd(3) ? 0 : 1 + rnd(2));
    W32(d + 0x68, rnd(2) ? 0 : 1 + rnd(2)), WF(d + 0x6C, rnd(2) ? 1.0f : rndf(0, 2)), WF(d + 0x70, rndf(0, 1));
    W16(d + 0x7C, rnd(3)), W32(d + 0x84, rnd(4) - 1), W32(d + 0x8C, buttons[rnd(8)]), W32(d + 0x90, buttons[rnd(8)]), W32(d + 0x94, rnd(9));
    W32(0x001D52FCu, pad), W32(pad + 0x1A4, buttons[rnd(8)]), W32(pad + 0x1C0, buttons[rnd(8)]), W32(pad + 0x1C4, buttons[rnd(8)]);
    WF(pad + 0x148, rnd(2) ? 0.0f : rndf(-1, 1)), WF(pad + 0x14C, rnd(2) ? 0.0f : rndf(-1, 1));
    W32(0x001D4CE8u, rnd(2) ? 1 + rnd(34) : states[rnd(12)]), W32(0x001D4CECu, rnd(2) ? 0 : rnd(0x800)), W32(0x001D5520u, rnd(2));
    W32(0x001D545Cu, rnd(3) ? 22 + rnd(2) : rnd(2) ? 11 : rnd(30)), W32(0x001D6690u, rnd(9) ? 0xFFFFFFFEu : rnd(3));
    W8(0x001D672Cu, rnd(2)), W8(0x001D672Du, rnd(2)), W8(0x001DFF18u, rnd(2)), W8(0x001A71C4u, rnd(3));
    W32(0x00142438u, rnd(2) ? 2 : rnd(4)), W32(0x00142440u, rnd(4) - 2), W16(0x001A7E18u + 0x120, rnd(2));
    W32(0x001D6540u, rnd(4) - 1), W32(0x001D6544u, rnd(9)), W32(0x001D6560u, rnd(4) - 1);
    W32(0x001D6574u, rnd(200)), WF(0x001D6578u, rndf(0, 90)), WF(0x001DFC50u, rnd(2) ? 200.0f : rndf(-300, 300));
    WF(0x001DFC54u, rndf(-300, 300)), WF(0x001DFC58u, rndf(-300, 300));
    for (uint32_t i = 0; i < 24; i++) {
        WF(0x001E29C0u + 4 * i, rndf(-300, 300)), WF(d + 4 * (i % 16), rndf(-300, 300));
    }
    W32(0x001E001Cu, objects), W32(0x001E0020u, objects + 0x100 * count);
    for (uint32_t i = 0; i < 4; i++) {
        W16(objects + 0x100 * i + 0xAA, rnd(2) ? 0xD3D : rnd(9)), W32(objects + 0x100 * i + 0x64, 0);
    }
}
#define SEED(a) seed_()
#define RETURNS(at, n, kind) ((kind) == 'f' ? (rnd(3) ? fbits(rndf(0, 0.02f)) : fbits(rndf(0, 300))) : rnd(3))
