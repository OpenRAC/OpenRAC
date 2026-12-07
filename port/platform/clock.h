// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Time: a monotonic clock, and the frame pacer that holds the game loop to its
// tick rate. The port runs every game at 60 Hz (the PAL game in its own 60 Hz
// mode); the game's own timing (animation steps, the frame skip it applies when
// a frame runs long) assumes that rate, so the port paces the loop to it
// whatever the monitor's refresh. Vsync, when on, only
// keeps the picture from tearing.

#pragma once

#include <cstdint>
#include <functional>

namespace openrac::platform {

using Nanoseconds = std::uint64_t;

// Nanoseconds since some fixed point (SDL's tick counter); never goes back.
Nanoseconds now_ns();

// Sleep for about this long; SDL's precise delay spins the last stretch.
void sleep_ns(Nanoseconds duration);

// The TV standard a game was made for, which sets its field rate.
enum class VideoStandard {
    Pal,  // 50 fields a second
    Ntsc  // 60000/1001 fields a second
};

// A rate as an exact fraction, so a long run does not drift: PAL 50/1,
// NTSC 60000/1001.
struct Rate {
    std::uint64_t numerator;    // Fields counted over `denominator` seconds.
    std::uint64_t denominator;  // Seconds the numerator is counted over.

    // The rate in fields a second, for display and logs.
    [[nodiscard]] double hz() const {
        return static_cast<double>(numerator) / static_cast<double>(denominator);
    }
};

// The field rate of a TV standard.
Rate field_rate(VideoStandard standard);

// Holds a loop to a fixed rate: each wait() sleeps to the next field's deadline, counted from the
// start of the schedule so small delays do not add up.
class FramePacer {
public:
    // The clock the pacer reads and sleeps on; tests pass a fake one.
    struct Clock {
        std::function<Nanoseconds()> now;        // The time now.
        std::function<void(Nanoseconds)> sleep;  // Sleep for about this long.
    };

    // The real clock: now_ns() and sleep_ns().
    static Clock system_clock();

    // A pacer at `rate` whose schedule starts now.
    explicit FramePacer(Rate rate, Clock clock = system_clock());

    // Wait until the next field is due, then return how many fields have
    // passed since the previous call: 1 when the frame was on time, more when
    // it ran long (the game's vsync counter advances by that much). A frame
    // late by more than kResyncFields starts the schedule again from now
    // rather than racing to catch up.
    int wait();

    // Start the schedule again from now (after a load or a pause).
    void reset();

    // The rate the pacer holds to.
    [[nodiscard]] Rate rate() const { return m_rate; }

    // The deadline of field `index` after the start of the schedule.
    [[nodiscard]] Nanoseconds deadline(std::uint64_t index) const;

    // How many fields late a frame may be before the schedule starts again from now.
    static constexpr std::uint64_t kResyncFields = 8;

private:
    Rate m_rate;                // The rate the pacer holds to.
    Clock m_clock;              // The clock it reads and sleeps on.
    Nanoseconds m_start = 0;    // When the schedule started.
    std::uint64_t m_index = 0;  // fields since m_start
};

}  // namespace openrac::platform
