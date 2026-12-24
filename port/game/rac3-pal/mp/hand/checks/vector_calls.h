// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// The levels' vector helpers write what their first argument points at, most often a variable of the caller's own
// (func_L39_005AB7C8, a joint's place, what its third does): numbers that go by the vectors they read, so that a
// vector that is not the same shows further on.
#pragma once

inline void vector_out(uint32_t at, size_t n, const std::vector<uint32_t>& args, uint8_t* ram) {
    static const uint32_t out[] =
        {0x590490,
         0x5904A8,
         0x5904C0,
         0x5904D0,
         0x5904E0,
         0x590508,
         0x590520,
         0x590538,
         0x590550,
         0x590598,
         0x590760,
         0x5907B0,
         0x5908D0,
         0x590940,
         0x590968,
         0x5B4868,
         0x5AB7C8};
    // Level 40 has them 0x132D90 lower, and the last one 0x133748.
    at += at == 0x481120 ? 0x133748 : at >= 0x45D5D0 && at < 0x45DC08 ? 0x132D90 : 0;
    const size_t to = at == 0x5AB7C8 ? 2 : 0;
    const auto memory = [](uint32_t a) {
        return a >= 0x100000 && a < kRam - 64;
    };

    if (at == 0x590360 && memory(args[0]) && memory(args[1])) {
        memmove(ram + args[0], ram + args[1], args[2] & 63);
    } else if (std::find(std::begin(out), std::end(out), at) != std::end(out) && memory(args[to])) {
        uint64_t read = trial_seed ^ (n * 0x9E3779B97F4A7C15ull);

        for (size_t k = 0; k < args.size(); ++k) {
            for (uint32_t i = 0; k != to && memory(args[k]) && i < 12; i += 4) {
                uint32_t word;
                memcpy(&word, ram + args[k] + i, 4);
                read = (read ^ word) * 0xD1342543DE82EF95ull;
                read ^= read >> 29;
            }
        }

        for (uint32_t i = 0; i < 12; i += 4) {
            const float f = static_cast<float>(read >> (48 - 4 * i) & 0xFFFF) / 2048 - 16;
            memcpy(ram + args[to] + i, &f, 4);
        }
    }
}

#define WRITES(at, n, args, ram) vector_out(at, n, args, ram)
