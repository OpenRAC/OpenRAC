// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Textures the game changes while it runs: noticed, and the cycle of an animated one found.

#include <algorithm>
#include <optional>

#include "polaris/assets/textures/texture_pack.h"

namespace openrac::renderer::texture_pack {

LiveWatch::Seen LiveWatch::see(std::uint64_t place, std::uint64_t hash, std::uint64_t tick) {
    Place& at = m_places[place];

    // A pause: what came before is forgotten (a tick counted back, as after a load, is one too).
    if (at.ticks != 0 && (tick < at.last_tick || tick - at.last_tick > kMaxGap)) {
        at = Place{};
    }

    Seen seen;

    // A live place stays live; its textures are not dumped.
    if (at.live) {
        at.last_tick = tick;
        seen.live = true;
        return seen;
    }

    // One shown before in this run: a cycle's frame again, made again after it was dropped.
    if (!at.hashes.insert(hash).second) {
        return seen;
    }

    // A new tick counts once, however many new textures it shows.
    if (at.ticks == 0 || tick != at.last_tick) {
        ++at.ticks;
    }

    at.last_tick = tick;

    // New textures on kLiveTicks ticks make the place live; what it dumped is taken back.
    if (at.ticks >= kLiveTicks) {
        at.live = true;
        seen.live = true;
        seen.undump.assign(at.hashes.begin(), at.hashes.end());
        at.hashes.clear();
    }

    return seen;
}

namespace {

// Whether every change of `ticks` from `first` on was at an animation's pace.
bool paced(const std::vector<std::uint64_t>& ticks, std::size_t first) {
    // Check every change in the two repeats was at an animation's pace.
    for (std::size_t i = first + 1; i < ticks.size(); ++i) {
        // A frame shown under kMinFrameGap ticks: two things taking turns in the slot.
        if (ticks[i] - ticks[i - 1] < CycleWatch::kMinFrameGap) {
            return false;
        }
    }

    return true;
}

// The cycle the last changes `h` (shown at `ticks`) repeat twice over, from its lowest hash.
std::optional<std::vector<std::uint64_t>> find_cycle(
    const std::vector<std::uint64_t>& h, const std::vector<std::uint64_t>& ticks
) {
    // Try each cycle length that fits twice in the changes kept.
    for (std::size_t length = 2; length * 2 <= h.size(); ++length) {
        const auto tail = h.end() - static_cast<std::ptrdiff_t>(length);
        const auto before = tail - static_cast<std::ptrdiff_t>(length);

        // The last `length` changes repeat the `length` before them, at an animation's pace.
        if (!std::equal(tail, h.end(), before) || !paced(ticks, ticks.size() - length * 2)) {
            continue;
        }

        std::vector<std::uint64_t> cycle(before, tail);

        // One texture alternating with itself is no cycle.
        if (std::all_of(cycle.begin(), cycle.end(), [&](std::uint64_t f) {
                return f == cycle[0];
            })) {
            continue;
        }

        // The cycle starts at its lowest hash, so that the folder's name is the same whichever
        // frame the game was on when the watch began.
        std::rotate(cycle.begin(), std::min_element(cycle.begin(), cycle.end()), cycle.end());
        return cycle;
    }

    return std::nullopt;
}

}  // namespace

std::optional<std::vector<std::uint64_t>> CycleWatch::see(
    std::uint64_t slot, std::uint64_t hash, std::uint64_t frame
) {
    Slot& at = m_slots[slot];

    // The same texture again is no change.
    if (!at.hashes.empty() && at.hashes.back() == hash) {
        at.last_frame = frame;
        return std::nullopt;
    }

    // Another texture in the same tick: two things drawn in the slot, never an animation's frame.
    if (!at.ticks.empty() && at.ticks.back() == frame) {
        at.hashes.back() = hash;
        return std::nullopt;
    }

    // A long pause between changes is not a cycle's pace: what came before is forgotten.
    if (!at.ticks.empty() && frame - at.ticks.back() > kMaxFrameGap) {
        at.hashes.clear();
        at.ticks.clear();
    }

    at.hashes.push_back(hash);
    at.ticks.push_back(frame);
    at.last_frame = frame;
    constexpr std::size_t kKept = kMaxCycle * 2;

    // Two whole cycles of the longest are all a test needs.
    if (at.hashes.size() > kKept) {
        at.hashes.erase(at.hashes.begin());
        at.ticks.erase(at.ticks.begin());
    }

    // Reported once: the dump writes each cycle once.
    if (at.reported) {
        return std::nullopt;
    }

    auto cycle = find_cycle(at.hashes, at.ticks);

    // A cycle is reported once: the dump writes each cycle once.
    if (cycle) {
        at.reported = true;
    }

    return cycle;
}

}  // namespace openrac::renderer::texture_pack
