// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// A hit on a moby of level 40: its state, its health and what hit it.
inline uint32_t hit_at, hit_class;

inline void a_hit(uint32_t* a) {
    const uint32_t m = a[0], r = a[1], state = arena(), health = arena(), owner = arena();
    const uint32_t ids[] = {0x1B39, 0x19DB, 0x1843, 0x47, 5};
    const uint32_t anims[] = {0, 255, 3, 4};
    const auto id = [&] { return ids[rnd(5)]; };
    const auto anim = [&] { return anims[rnd(4)]; };
    hit_at = arena();
    hit_class = arena();
    a[1] = rnd(40) ? a[1] : 0;
    a[2] = rnd(2);
    a[3] = rnd(2);
    a[4] = rnd(2);
    W16(m + 0x34, rnd(40) ? 0x20 : 0);
    W32(m + 0x68, state);
    W32(m + 0x90, rnd(4) ? arena() : 0);
    W16(m + 0xAA, id());
    WF(m + 0x18, rndf(0, 100));
    W8(m + 0x95, anim());
    W8(m + 0x20, anim());
    W32(state, rnd(40) ? health : 0);
    W32(state + 0x20, rnd(2) ? arena() : 0);
    WF(health, rndf(-4, 20));
    W16(health + 4, rnd(20));
    W8(health + 0x17, rnd(16));
    W16(health + 0x1C, rnd(2) ? 8 : rnd(12));
    W8(r + 0x10, anim());
    W8(r + 0x1A, rnd(4));
    W16(r + 0x38, rnd(8) ? 0 : rnd(4));
    WF(r + 0x40, rndf(-100, 8));
    W32(0x0024112C, 5000);
    W32(r + 0x44, rnd(8) ? 5000 - rnd(700) : 5000 + rnd(700));
    W8(r + 0x48, anim());
    WF(r + 0x58, rndf(-0.2f, 1));
    WF(r + 0x5C, rndf(0, 2));
    W8(r + 0x75, rnd(2));
    W8(r + 0x77, rnd(2));
    WF(r + 0xA8, rnd(2) ? 0 : rndf(0, 2));
    WF(r + 0xAC, rndf(0, 2));
    W32(r + 0xB4, rnd(4));
    W32(r + 0xB8, rnd(2));
    W32(r + 0xBC, rnd(3) ? 0 : 5);
    W32(hit_at + 0x20, rnd(6) ? owner : 0);
    W8(hit_at + 0x28, rnd(3) ? rnd(9) : 10);
    WF(hit_at + 0x2C, rnd(4) ? rndf(0, 10) : 0);
    W32(hit_at + 0x30, rnd(4));
    W16(owner + 0xAA, id());
    W32(owner + 0xB8, rnd(2) ? hit_class : 0);
    const uint32_t next = arena();
    W32(hit_class + 0xB8, rnd(2) ? next : 0);
    W32(next + 0xB8, 0);
    W32(next + 4, 0x00100100);
    W32(hit_class + 4, 0x00100100);
    W32(hit_class + 0x14, hit_class);
    W32(hit_class + 0x1C, 0x00100200);
    W32(0x0024845C, kArena);
    W32(0x00248600, rnd(3) ? 0 : m);
    W32(0x00248604, rnd(3) ? 0 : m);
}

inline uint32_t hit_returns(uint32_t at, char kind) {
    switch (at) {
        case 0x00483608:  // what hit it
            return rnd(6) ? hit_at : 0;
        case 0x00100100:  // its object
            return rnd(4) ? hit_class : 0;
        case 0x00100200:  // whether it is a friend
            return rnd(3) == 0;
        case 0x0045D3D8:  // the timer
            return rnd(6) != 0;
        case 0x0048C510:  // killed at once
            return rnd(8) == 0;
        default:
            return kind == 'f' ? fbits(rnd(6) ? rndf(0, 12) : 0.0f) : kind == 'w' && rnd(3) == 0 ? 0 : hit_class;
    }
}

#define SEED(a) a_hit(a)
#define RETURNS(at, n, kind) hit_returns(at, kind)
