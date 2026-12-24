// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* a moby, its class and keyframes, overlay poses, joint adjustments and parents; some joints not built */
static void seed_frame(uint32_t at, uint32_t joints) {
    uint32_t scales = rnd(5) == 0 ? 0 : 1 + rnd(8);
    uint32_t moves = rnd(5) == 0 ? 0 : 1 + rnd(8);
    for (uint32_t i = 0; i < joints * 4; i++) {
        W16(at + 16 + i * 2, rnd(0x10000));
    }
    moves = moves > joints ? joints : moves;
    uint32_t first = rnd(joints);
    for (uint32_t i = 0; i < scales + moves; i++) {
        uint32_t e = at + 16 + joints * 8 + i * 8;
        W16(e, rnd(0x10000));
        W16(e + 2, rnd(0x10000));
        W16(e + 4, rnd(0x10000));
        /* a joint moved twice sends the list pointer astray: the game's data has none */
        W8(e + 6, i < scales ? rnd(joints) : (first + i) % joints);
        W8(e + 7, rnd(256));
    }
    W16(at + 6, (joints * 8 + (scales + moves) * 8 + 15) / 16);
    W16(at + 0xA, scales);
    W16(at + 0xE, moves);
}

static uint32_t quat_word() {
    return fbits(rndf(-1, 1));
}

static void s_0ad8(uint32_t* a) {
    uint32_t base = 0x00300000 + rnd(64) * 16, moby = base, cls = base + 0x1000,
             rest = base + 0x3000;
    uint32_t from = base + 0x4000, to = base + 0x5000;
    uint32_t joints = 2 + rnd(40);
    a[0] = moby;
    uint32_t built = rnd(3) == 0 ? 1 + rnd(joints) : joints;
    a[1] = built;
    a[2] = rnd(3) == 0 ? 0xFFFFFFFFu : rnd(2) ? 0 : 0x00380000 + 16 * rnd(64);
    W32(moby + 0x24, cls);
    W8(cls + 8, joints);
    W32(cls + 0x18, rest);
    for (uint32_t i = 0; i < joints + 4; i++) {
        for (int k = 0; k < 3; k++) {
            WF(rest + 16 * i + 4 * k, rndf(-300, 300));
        }
        W32(rest + 16 * i + 12, rnd(4) == 0 ? 0 : 0x70000000 + 64 * rnd(i == 0 ? 1 : i));
    }
    uint32_t kf = rnd(10);
    W8(moby + 0x40, kf);
    W8(moby + 0x41, rnd(2) ? kf + 1 : rnd(10));
    W8(moby + 0x42, rnd(2));
    W8(moby + 0x43, rnd(3) == 0 ? rnd(2) : 0);
    W32(moby + 0x44, rnd(4) == 0 ? 0 : fbits(rndf(0, 1)));
    W32(moby + 0x58, from);
    W32(moby + 0x5C, to);
    seed_frame(from, joints);
    seed_frame(to, joints);
    uint32_t overlays = rnd(3), prev = moby + 0x50;
    for (uint32_t i = 0; i < overlays; i++) {
        uint32_t o = base + 0x6000 + i * 0x100, records = base + 0x7000 + i * 0x1000,
                 n = 1 + rnd(8);
        W32(prev, o);
        W16(o + 2, n);
        W32(o + 8, fbits(rndf(0, 1)));
        W32(o + 0x10, records);
        for (uint32_t k = 0; k < n; k++) {
            for (uint32_t w = 0; w < 12; w++) {
                W32(records + k * 48 + w * 4, quat_word());
            }
            W32(records + k * 48 + 0x1C, rnd(3));
            W32(records + k * 48 + 0x2C, 0x70000000 + rnd(rnd(3) == 0 ? 2 : joints) * 64);
        }
        prev = o + 0x1C;
    }
    W32(prev, 0);
    uint32_t adjusts = rnd(4);
    prev = moby + 0x54;
    for (uint32_t i = 0; i < adjusts; i++) {
        uint32_t n = base + 0x9000 + i * 0x100;
        W32(prev, n);
        W8(n + 3, rnd(2));
        W32(n + 4, 0x70000000 + rnd(joints) * 64);
        W32(n + 0xC, fbits(rndf(0, 1)));
        for (uint32_t w = 0; w < 12; w++) {
            W32(n + 0x10 + w * 4, quat_word());
        }
        prev = n + 8;
    }
    W32(prev, 0);
}

#define SEED(a) s_0ad8(a)

/* the disc's side saves t8 and t9 at 0x3700: the C has no registers to save */
#define AFTER_DISC(ram, vf)                                                                        \
    memcpy(disc.memory.scratchpad(0x70003700u), mem(kScratchpad) + 0x3700, 32)
