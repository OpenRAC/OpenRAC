// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// How often the console shows a field, which is how often the game ticks: NTSC's 59.94 a second or
// PAL's 50. The game's own code calls an NTSC tick 1/60 s (program::tick_rate), as on the console,
// where game time runs 0.1 % behind the clock on the wall. Real time (the wait for the next tick,
// a movie's blanks, the sound of a tick) is counted with this rate instead.

#pragma once

#include <chrono>
#include <cstdint>

namespace openrac::program {

// A number of fields in a number of seconds, whole so that no count of them drifts.
struct FieldRate {
    std::int64_t fields = 0;
    std::int64_t seconds = 1;

    // Returns the fields a second.
    [[nodiscard]] constexpr double hz() const {
        return static_cast<double>(fields) / static_cast<double>(seconds);
    }

    // Returns how long a field lasts.
    [[nodiscard]] constexpr std::chrono::nanoseconds period() const {
        return std::chrono::nanoseconds(std::chrono::nanoseconds::period::den * seconds / fields);
    }

    // Returns how many whole samples, at `rate` a second, field `n` (from 0) has. NTSC's 800.8 at
    // 48 kHz come out as 800 or 801, and any run of fields adds up to its time.
    [[nodiscard]] constexpr std::int64_t samples(std::int64_t n, int rate) const {
        const std::int64_t second = rate * seconds;

        return (n + 1) * second / fields - n * second / fields;
    }
};

inline constexpr FieldRate kNtscFields{60'000, 1'001};
inline constexpr FieldRate kPalFields{50, 1};

}  // namespace openrac::program
