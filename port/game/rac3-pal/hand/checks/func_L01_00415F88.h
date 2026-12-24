// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A dialog of each kind, its number and page, and the text it works on in the scratchpad. */
static void seed_(void) {
    static const uint32_t counts[] = {0, 1, 60, 118, 119, 120, 121, 122, 360, 0xFFFFFFFFu};
    static const uint32_t states[] = {4, 5, 6, 14, 21, 21, 14, 27, 19, 3};
    const uint32_t d = 0x001EA6C0u;
    W32(d + 0x40, rnd(2) ? 1 : 1 + rnd(12)), W32(d + 0x44, rnd(2) ? 0 : rnd(40)), W32(d + 0x58, rnd(5));
    W32(d + 0x5C, rnd(3) ? counts[1 + rnd(8)] : counts[rnd(10)]), W32(d + 0x60, rnd(9)), W32(d + 0x80, rnd(2));
    W16(d + 0x7C, rnd(12) == 0), W16(d + 0x7E, rnd(2));
    W32(0x001D6690u, rnd(9) ? 0xFFFFFFFEu : rnd(3)), W32(0x001D4CE8u, rnd(2) ? 1 + rnd(34) : states[rnd(10)]);
    W32(0x001D654Cu, rnd(2) ? arena() : 0), W32(0x001D6550u, rnd(2) ? arena() : 0), W32(0x001D6554u, rnd(2) ? arena() : 0);
    W8(0x001D672Cu, rnd(2)), W8(0x001D672Du, rnd(2)), W8(0x001DFF18u, rnd(3) == 0), W8(0x001D6558u, rnd(2));
    W32(0x001DF948u, rnd(5000)), WF(0x001E11A4u, rndf(0, 1)), W32(0x001E11A0u, rnd(2));
    const uint32_t end = rnd(40), ones = rnd(5);
    for (uint32_t i = 0; i < 80; i++) {
        W8(0x70000000u + i, i < end ? 2 + rnd(200) : i < end + ones ? 1 : 0);
    }
}
#define SEED(a) seed_()
#define RETURNS(at, n, kind) ((at) == 0x0011B868u ? rnd(60) : (kind) == 'f' ? fbits(rndf(-10, 10)) : rnd(4) ? arena() : rnd(9))
