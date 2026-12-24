// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* a layer, its class, joint list and two keyframes with scale and translation entries */
static void seed_frame(uint32_t at, uint32_t joints) {
    uint32_t scales = rnd(5) == 0 ? 0 : 1 + rnd(8);
    uint32_t moves = rnd(5) == 0 ? 0 : 1 + rnd(8);
    for (uint32_t i = 0; i < joints * 4; i++) {
        W16(at + 16 + i * 2, rnd(0x10000));
    }
    for (uint32_t i = 0; i < scales + moves; i++) {
        uint32_t e = at + 16 + joints * 8 + i * 8;
        W16(e, rnd(0x10000));
        W16(e + 2, rnd(0x10000));
        W16(e + 4, rnd(0x10000));
        W8(e + 6, rnd(joints));
        W8(e + 7, rnd(256));
    }
    W16(at + 6, (joints * 8 + (scales + moves) * 8 + 15) / 16);
    W16(at + 0xA, scales);
    W16(at + 0xE, moves);
}

static void s_e8d0(uint32_t* a) {
    uint32_t base = 0x00300000 + rnd(64) * 16, layer = base, cls = base + 0x1000,
             list = base + 0x2000, rest = base + 0x3000;
    uint32_t from = base + 0x4000, to = base + 0x5000;
    uint32_t joints = 2 + rnd(40);
    uint32_t count = 1 + rnd(joints);
    uint32_t first = rnd(joints);
    a[0] = layer;
    W16(layer + 2, count);
    W32(layer + 0xC, list);
    W32(layer + 0x10, rnd(5) == 0 ? 0 : base + 0x6000);
    W32(layer + 0x14, cls);
    W8(cls + 8, joints);
    W32(cls + 0x18, rest);
    for (uint32_t i = 0; i < count; i++) {
        W8(list + i, (first + i) % joints);
    }
    uint32_t kf = rnd(10);
    W8(layer + 0x20, kf);
    W8(layer + 0x21, rnd(2) ? kf + 1 : rnd(10));
    W8(layer + 0x22, rnd(2));
    W8(layer + 0x23, rnd(3) == 0 ? rnd(2) : 0);
    W32(layer + 0x24, rnd(4) == 0 ? 0 : fbits(rndf(0, 1)));
    W32(layer + 0x38, from);
    W32(layer + 0x3C, to);
    seed_frame(from, joints);
    seed_frame(to, joints);
}

#define SEED(a) s_e8d0(a)
