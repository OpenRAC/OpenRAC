// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The clock of a movie the native player plays (program/movie.cpp): how much of its sound the
// device is handed on each pass of the player's loop, how much of it has been heard, and how many
// vertical blanks of the movie that makes. The sound is the clock, so it must not run dry: a loop
// that handed over one blank's sound a pass left gaps whenever a pass took longer than a blank
// (a Mac drawing 43 to 53 frames a second), and the picture, which follows the sound, slowed too.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "game/common/program/field_rate.h"

namespace openrac::program {

// The sound kept queued on the device, in milliseconds: how long one pass of the loop may take
// before the sound breaks off. It delays nothing, as the picture shown is that of the sound heard.
inline constexpr std::size_t kMovieReserveMs = 150;

// Counts a movie's sound, in frames (one left and one right sample), from handed over to heard.
//
// A value of the player's loop, used by the game's thread only.
class MovieClock {
public:
    // A clock for sound of `rate` frames a second and `blanks` a second.
    MovieClock(int rate, FieldRate blanks)
        : m_rate(rate),
          m_blank_rate(blanks),
          m_reserve(static_cast<std::size_t>(rate) * kMovieReserveMs / 1000) {}

    // Returns the most frames wanted() asks for.
    [[nodiscard]] std::size_t reserve() const { return m_reserve; }

    // Returns the frames to hand the device now, which still holds `queued`: what the reserve
    // lacks.
    [[nodiscard]] std::size_t wanted(std::size_t queued) const {
        return m_reserve - std::min(queued, m_reserve);
    }

    // Counts `handed` frames given to the device, which now holds `queued`: the rest was heard.
    void played(std::size_t handed, std::size_t queued) {
        m_handed += handed;
        // Never backwards, should the device count what it holds a little differently.
        m_heard = std::max(m_heard, m_handed - std::min<std::uint64_t>(queued, m_handed));
    }

    // Counts a pass with no device to hear the sound on: the movie goes on by one blank.
    void silent_blank() {
        m_heard += static_cast<std::uint64_t>(m_blank_rate.samples(m_silent++, m_rate));
        m_handed = m_heard;
    }

    // Returns the frames of the movie heard so far.
    [[nodiscard]] std::uint64_t heard() const { return m_heard; }

    // Returns the movie's vertical blanks since the last call, by the sound heard: 1 on the first
    // call at the movie's start, then one a call at the full frame rate (0 or 2 now and then, as
    // the device takes its sound in pieces) and more when the calls come slower.
    int take_blanks() {
        // The blank the sound heard falls in, counted from 1.
        const auto second = static_cast<std::uint64_t>(m_rate * m_blank_rate.seconds);
        const auto fields = static_cast<std::uint64_t>(m_blank_rate.fields);

        const std::uint64_t now =
            std::max<std::uint64_t>(1, (m_heard * fields + second - 1) / second);
        const auto passed = static_cast<int>(now - m_blanks);

        m_blanks = now;

        return passed;
    }

private:
    int m_rate;                  // The sound frames of a second.
    FieldRate m_blank_rate;      // The blanks of a second.
    std::size_t m_reserve;       // The sound frames kept queued on the device.
    std::uint64_t m_handed = 0;  // Frames handed to the device.
    std::uint64_t m_heard = 0;   // Frames the device has played.
    std::int64_t m_silent = 0;   // The blanks silent_blank() has counted.
    std::uint64_t m_blanks = 0;  // The blanks take_blanks() has returned in all.
};

}  // namespace openrac::program
