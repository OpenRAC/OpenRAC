// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The memory card's state machine (0x1A43E0): each state and step in turn, with an answer to the last request
   that is an error, a length or the one asked for. The card's directory has the ten files of a save, or not. */
#include "live_memory.h"

/* A trial's state, step and answer (999: the length asked for). */
struct Case_ {
    uint32_t state, step;
    int answer;
};

static std::vector<Case_> cases_() {
    static const struct {
        uint32_t state, steps, errors;  // bits: the steps that tell the errors apart
    } machines[] = {{8, 6, 1 << 0 | 1 << 2 | 1 << 4}, {10, 27, 1 << 2 | 1 << 7}, {12, 5, 1 << 1 | 1 << 4}, {14, 9, 1 << 1 | 1 << 3 | 1 << 5 | 1 << 7},
                    {16, 11, 1 << 1 | 1 << 5 | 1 << 9}, {20, 4, 1 << 1 | 1 << 2}, {23, 9, 0}, {25, 21, 0}, {29, 22, 0}, {33, 4, 1 << 1 | 1 << 2}, {35, 4, 1 << 1 | 1 << 2}};
    std::vector<Case_> to;
    for (const auto& m : machines) {
        for (uint32_t step = 0; step <= m.steps; step++) {
            to.push_back({m.state, step == m.steps ? ~0u : step, 999});
            to.push_back({m.state, step, m.errors >> step & 1 ? 5 : step % 2 && step != 3 ? 0 : -4});
            for (int e = 1; e < 8 && (m.errors >> step & 1); e++) {
                to.push_back({m.state, step, -e});
            }
        }
    }
    for (uint32_t state = 0; state < 37; state++) {
        if (std::any_of(std::begin(machines), std::end(machines), [&](const auto& m) { return m.state == state; })) {
            continue;
        }
        for (int i = state == 1 ? 14 : state == 31 ? 12 : state == 27 || state == 1 ? 8 : state < 8 ? 3 : 2; i != 0; i--) {
            to.push_back({state, mixed_(4), state == 27 || state == 31 ? i == 1 ? 5 : 0x2800 + i : i % 2 ? 0 : -2});
        }
    }
    for (const uint32_t state : {25, 29}) {
        to.push_back({state, 0u - 5, 0});
    }
    to.push_back({12, 1, 1});
    to.push_back({12, 1, 1});
    for (int i = 0; i < 24; i++) {
        to.push_back({8, 0, 10});
    }
    return to;
}

static void seed_(uint32_t* a) {
    static const std::vector<Case_> cases = cases_();
    static size_t trial = 0;
    const Case_ now = cases[trial++ % cases.size()];
    const uint32_t mc = 0x1A43E0, directory = 0x268C40, unset = mixed_(8) ? 0x01810000u + 4 * mixed_(99) : 0;
    uint32_t left = (0x251 + mixed_(2)) << 10, at = 0x21E270;
    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        W32(p, unset);
    }
    for (uint32_t i = 0; i < 0xC0; i++) {
        W32(0x01810000u + 4 * i, 4 * mixed_(4000));
    }
    for (uint32_t i = 0; i < 2; i++) {
        const uint32_t c = mc + 0xA0 * i;
        W32(c, i), W32(c + 4, 0), W32(c + 0xC, mixed_(0x300)), W32(c + 0x10, mixed_(2)), W32(c + 0x14, mixed_(3) == 0);
        W16(c + 0x18, mixed_(7) - 2), W16(c + 0x1A, mixed_(6) - 1), W32(c + 0x20, mixed_(0x300)), W32(c + 0x24, mixed_(3) == 0);
        W32(c + 0x28, mixed_(4)), W32(c + 0x2C, mixed_(4));
    }
    W32(mc + 0x14C, mixed_(2)), W32(mc + 0x150, mixed_(2) ? mixed_(3) : 0x20 + mixed_(8)), W32(mc + 0x154, mixed_(30) == 0);
    W32(mc + 0x158, mixed_(4) - 1), W32(mc + 0x15C, now.state), W32(mc + 0x160, now.step);
    W32(mc + 0x164, mixed_(3) ? one_of_({3, 0x18, 9}) : ~0u), W32(mc + 0x168, mixed_(3) - 1), W32(mc + 0x178, mixed_(4));
    W32(mc + 0x180, now.state ? mixed_(3) : mixed_(4)), W32(mc + 0x184, mixed_(13)), W32(mc + 0x188, mixed_(0x258));
    const uint32_t start = R32(mc + 0x28) + 8 + R32(mc + 0x150) * R32(mc + 0x2C);
    W32(mc + 0x144, now.answer != 999                      ? now.answer
                    : now.state == 16 && now.step == 7     ? start
                    : now.state == 16 && now.step % 4 == 1 ? 2
                                                           : R32(mc + 0x178));
    for (uint32_t i = 0; i < 10; i++) {
        const uint32_t size = i == 9 && mixed_(8) ? left : mixed_(0x3C) << 10, name = '0' + (mixed_(30) ? i % 4 : mixed_(7) - 1);
        W32(directory + 0x40 * i + 0x10, size - (size ? mixed_(1024) : 0)), W8(directory + 0x40 * i + 0x24, name);
        left -= size;
    }
    for (uint32_t n = mixed_(5); n != 0; n--) {
        const uint32_t size = 0x30 + mixed_(0x20);
        W32(at, mixed_(3) ? 10 : mixed_(9)), W32(at + 4, size), W8(at + 8 + 0x1F, mixed_(2));
        for (const uint32_t mark : {0x1C, 0x1D, 0x25, 0x29, 0x2D}) {
            W8(at + 8 + mark, mixed_(2));
        }
        at += (size + 3) / 4 * 4 + 8;
    }
    W32(at, ~0u), W16(0x225664, mixed_(2));
    (void)a;
}

static uint32_t returns_(uint32_t at) {
    switch (at) {
        case 0x120B70: return mixed_(9) == 0;
        case 0x1205B0: return mixed_(4) != 0;
        case 0x5A8678: return 2;
        case 0x5A8758: return mixed_(4) != 0;
        default: return mixed_(5) == 0;
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at)
