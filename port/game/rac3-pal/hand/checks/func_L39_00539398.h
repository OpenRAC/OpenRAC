// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A multiplayer mine: falling, on the ground, stuck to a wall or to what it hit, armed and after a target.
   The players' hidden bytes are written as the code reads them back. */
#include "called.h"

static uint32_t ground_;  // what the ground under the mine is, the same all trial
static bool lands_;       // a mine that comes down on the ground or on something that is no target

/* Hides a value in the byte at `at`, as column n of the table the code reads it back through. */
static void hide_(uint32_t at, uint32_t n, uint32_t value) {
    const uint32_t k = (at - n) & 7, low = static_cast<uint32_t>(next64());
    const uint32_t w[2] = {low, value ^ low ^ at};
    for (uint32_t i = 0; i < 8; i++) {
        W8(0x4997E0 + n + 1 + ((k + 5 * i) & 7) * 255, w[i / 4] >> (i % 4 * 8));
    }
    W8(at, n);
}

static uint32_t moby_(uint32_t i) {
    return 0x01820000u + 0x100 * i;
}

static uint32_t target_(uint32_t i) {
    return 0x01840000u + 0x3000 * i;
}

static void seed_(uint32_t* a) {
    const uint32_t place = mixed_(4), mine = 0x01810000u + 0x100 * place, vars = 0x01811000u, player = 0x01814000u, kind = 0x01813000u, hit = 0x25F740;
    const uint32_t stuck = mixed_(2) * 4, type = 0x1234, frame = 4 * mixed_(1024) + (mixed_(4) ? place : mixed_(4));
    const float unset = rndf(-1, 1);
    ground_ = one_of_({0, 2, 2, 2, 0xB, 0xD, 5});
    lands_ = mixed_(3) == 0;
    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        WF(p, unset);
    }
    for (uint32_t i = 0; i < 12; i++) {  // the other mobys, the first a vehicle
        const uint32_t m = moby_(i), state = mixed_(5) ? 1 : 0xFD + mixed_(3);
        W8(m + 0x20, state), W16(m + 0x34, mixed_(4) ? 0x1000 : mixed_(4096)), W32(m + 0x68, vars + 0x800), W32(m + 0x98, mixed_(4) != 0);
        W16(m + 0xAA, i == 0 ? 0x1098 : one_of_({0x1098, type, type, 0x363, 0x1099, 0x458, 0x365, 0x367, 7, 8, 9}));
        for (uint32_t c = 0; c < 3; c++) {
            WF(m + 0x10 + 4 * c, rndf(-20, 20));
        }
        W32(0x292C20 + 4 * i, i < 6 ? moby_(6 + mixed_(6)) : 0), W32(0x2637C0 + 4 * i, moby_(mixed_(12)));
    }
    W32(0x292C20 + 4 * mixed_(7), 0);
    for (uint32_t i = 0; i < 3; i++) {  // the players the mobys are
        const uint32_t t = target_(i);
        W8(t + 3, one_of_({0, 0, 0, 3, 3, 5})), W32(t + 0x2D8, mixed_(3) ? target_(mixed_(3)) : 0), W8(t + 0x1A06, mixed_(2)), W8(t + 0x1A14, mixed_(4));
        W8(t + 0x19E4, 0), W8(t + 0x19E6, 0);
        if (mixed_(2)) {
            hide_(t + 0x19E4, 1 + i, mixed_(3) ? 1 : 0x7A), hide_(t + 0x19E6, 4 + i, mixed_(3) ? 1 : 0x14);
        }
    }
    for (uint32_t i = 0; i < 4; i++) {
        WF(mine + 0x10 + 4 * i, rndf(-20, 20)), WF(mine + 0xF0 + 4 * i, rndf(-3, 3)), WF(player + 0xE0 + 4 * i, rndf(-20, 20));
        WF(vars + 4 * i, rndf(-0.4f, 0.4f)), WF(vars + 0x20 + 4 * i, rndf(-1, 1)), WF(player + 0x23A0 + 4 * i, rndf(-20, 20));
        WF(hit + 0x20 + 4 * i, rndf(-20, 20)), WF(hit + 0x30 + 4 * i, rndf(-20, 20)), WF(hit + 0x40 + 4 * i, rndf(-1, 1));
    }
    W32(hit + 0x18, mixed_(4) ? moby_(mixed_(12)) : 0), W32(hit + 0x1C, mixed_(3) != 0);
    W32(mine + 0x24, kind), W32(kind + 0x10, mixed_(99)), WF(kind + 0x24, rndf(0, 2)), WF(mine + 0x2C, rndf(0, 2)), W8(mine + 0x43, mixed_(2) * 2);
    W8(mine + 0x20, mixed_(10) ? stuck + one_of_({1, 2, 3, 2, stuck ? 0x10u : 1u, stuck ? 0x12u : 0u}) : 0), W16(mine + 0x34, mixed_(4096));
    W32(mine + 0x68, vars), W16(mine + 0xAA, type), W32(mine + 0xB8, mixed_(4) ? moby_(mixed_(2)) : 0), W8(mine + 0xBC, mixed_(5) == 0);
    W16(vars + 0x34, mixed_(140)), W16(vars + 0x36, one_of_({0, 1, ~0u})), WF(vars + 0x40, mixed_(3) ? rndf(0, 0.2f) : 0.0f), W32(vars + 0x48, mixed_(7));
    W32(vars + 0x4C, mixed_(3) ? moby_(mixed_(12)) : 0), W8(vars + 0x50, mixed_(4) == 0), W8(vars + 0x51, mixed_(2)), W16(vars + 0x52, mixed_(3));
    W32(vars + 0x54, mixed_(2) ? moby_(mixed_(12)) : 0), W32(vars + 0x58, mixed_(500)), W32(vars + 0x5C, mixed_(8) ? mixed_(9) : ~0u - mixed_(2));
    W32(vars + 0x68, mixed_(3) ? mixed_(4) : ~0u), WF(vars + 0x6C, mixed_(2) ? rndf(0, 0.2f) : mixed_(2) ? 0.0505f : 0.0f), WF(vars + 0x70, rndf(-3, 3));
    W32(vars + 0x74, frame - mixed_(12) + 2), W16(vars + 0x7C, mixed_(40) ? mixed_(8) : 8), W16(vars + 0x7E, mixed_(99));
    for (uint32_t i = 0; i < 4; i++) {
        W32(0x1FE020 + 128 * i + 0xDC, mixed_(4) ? mine : 0), W8(0x1FE020 + 128 * i + 0xD0, mixed_(4) != 0);
    }
    for (uint32_t i = 0; i < 8; i++) {
        W32(0x24CE20 + 4 * i, mixed_(40) ? player : 0);
    }
    W32(player + 0x450, mixed_(6) ? moby_(0) : mixed_(2) ? moby_(3) : 0), W32(player + 0x1310, mixed_(3)), W32(player + 0x1A08, mixed_(3) == 0 ? 0x10000 : 1);
    W32(player + 0x1A0C, 0), W16(player + 0x2488, mixed_(3) == 0), W8(player + 0x1A14, mixed_(2)), W8(player + 0x24C9, mixed_(2)), W32(player + 0x2524, moby_(1));
    W32(player + 0x2544, mixed_(8)), W32(player + 0x2548, mixed_(2)), W32(0x24112C, frame), W32(0x2412DC, mixed_(2) ? 0x30 : 1), W32(0x1A5E40, mixed_(3) == 0);
    if (lands_) {
        ground_ = mixed_(2) ? 2 : 5;
        W8(mine + 0x20, 1 + mixed_(3)), WF(vars + 8, rndf(-0.2f, 0.02f)), W8(vars + 0x50, 0), W16(vars + 0x7C, 0), W32(0x24CE20, player);
        W32(hit + 0x18, mixed_(3) ? moby_(9) : 0), W32(hit + 0x1C, 1), W16(moby_(9) + 0xAA, 7), W32(player + 0x450, moby_(0));
    }
    a[0] = mine;
}

static uint32_t returns_(uint32_t at, char kind) {
    switch (at) {
        case 0x584508: return mixed_(12) ? ground_ : one_of_({0, 2, 0xB});
        case 0x590570:  // a cosine, or how fast it goes into the ground
            return fbits(mixed_(2) ? rndf(0.7f, 1) : lands_ ? rndf(-0.2f, 0) : rndf(-1, 0.1f));
        case 0x5905B0: return fbits(mixed_(6) ? rndf(0, 0.03f) : 0.0f);                            // a length
        case 0x590628: return fbits(mixed_(4) ? rndf(0, 6) : rndf(0, 20));                         // distances
        case 0x590660: return fbits(mixed_(2) ? rndf(0, 2) : rndf(0, 15));
        case 0x53C248: return fbits(rndf(-3.5f, 3.5f));
        case 0x539268: return !lands_ && mixed_(4) != 0;
        case 0x582FA8: return mixed_(5);
        case 0x51C218:
        case 0x5B4278: return mixed_(3) ? 0x01812000u : 0;
        case 0x5B6AD0: return mixed_(4) ? 0 : 0x01850000u + 16 * mixed_(4096);
        case 0x61BF38: return 0x01814000u;
        case 0x61D7B0: return mixed_(5) ? target_(mixed_(3)) : 0;
        case 0x590168: return mixed_(4) == 0;
        default: return kind == 'f' ? fbits(rndf(-3, 3)) : mixed_(2);
    }
}
/* What the calls write: vectors, most of them local variables. */
static void called_(uint32_t at, const std::vector<uint32_t>& a) {
    switch (at) {
        case 0x590760:
        case 0x590508: vector_out_(a[0], a[1], a[2]); break;
        case 0x590598:
        case 0x5908D0: vector_out_(a[0], a[1], read_now_(a[2])); break;
        case 0x53C110: vector_out_(a[1], a[2]); break;
        case 0x53C1E8: vector_out_(a[1], a[1], a[2]); break;
        case 0x5B6398: vector_out_(a[1], a[0]); break;
        case 0x632868:  // the one of its arguments that is a local variable
            for (const uint32_t to : a) {
                if (is_local(to)) {
                    vector_out_(to, to);
                }
            }
            break;
        case 0x5B5E58: vector_out_(a[0], a[4], a[3]); break;
        default: break;
    }
}

#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at, kind)
