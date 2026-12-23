// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The map behind a menu. The game chooses a map or lets the window tour the available maps.

#pragma once

#include <algorithm>
#include <cstdint>

namespace openrac::frontend {

// What the one outstanding read can give the next frame.
enum class MapRead {
    Waiting,
    Missing,
    Ready
};

// A tour of up to 64 consecutive levels. A negative level leaves the flat picture in place.
struct BackdropCycle {
    // Duration in seconds, including the fade at each end.
    static constexpr float kSeconds = 23.0f;
    static constexpr float kFade = 0.8f;
    // Read ahead in the last three seconds so the read normally ends before the fade.
    static constexpr float kLead = 3.0f;

    int level = -1;             // The scene on screen.
    float elapsed = 0;          // Seconds along its path.
    float light = 0;            // Fade in seconds, zero while changing scene.
    std::uint64_t missing = 0;  // Failed reads this visit, one bit per level.

    // The fraction of the frame covered by black, eased at both ends.
    [[nodiscard]] float shade() const {
        const float x = light / kFade;

        return 1 - x * x * (3 - 2 * x);
    }

    // Returns a candidate only after its files have been read. A missing selection goes back
    // to the flat image. A tour skips absent maps and tries each at most once per visit.
    template <class Poll>
    [[nodiscard]] int candidate(int first, int last, int selected, Poll poll) {
        const bool tour = selected < 0;
        int next = selected;

        // Rotate over the exported range in level order.
        if (tour) {
            next = level < first || level == last ? first : level + 1;
        }

        for (int n = first; n <= last; ++n) {
            // The current scene can restart its flight without another upload.
            if (next == level) {
                return level;
            }

            const auto bit = std::uint64_t{1} << static_cast<unsigned>(next - first);

            // Skip earlier failures without touching the filesystem.
            if ((missing & bit) == 0) {
                const auto read = poll(next);

                // The old picture stays bright until a read finishes.
                if (read != MapRead::Missing) {
                    return read == MapRead::Ready ? next : kWaiting;
                }

                missing |= bit;
            }

            // A missing selection never substitutes another map.
            if (!tour) {
                return -1;
            }

            next = next == last ? first : next + 1;
        }

        return -1;
    }

    // Advances one tick. Only fade out once a new picture is ready, including a restart of
    // a chosen map. At the end of a slow read the old map holds its last view.
    template <class Poll>
    void advance(int first, int last, int selected, float dt, Poll poll) {
        elapsed = std::min(kSeconds, elapsed + dt);
        const bool change = selected >= 0 && selected != level;
        const bool ending = elapsed >= kSeconds - kFade;
        int next = kWaiting;

        // Only the start, a new choice or an approaching cut needs a read.
        if (level < 0 || change || elapsed >= kSeconds - kLead) {
            next = candidate(first, last, selected, poll);
        }

        // Use the intervening dark frame for the synchronous upload.
        if (next != kWaiting && (level < 0 || change || ending)) {
            light = std::max(0.0f, light - dt);

            // Start the next flight from rest under a fully black fade.
            if (light == 0) {
                level = next;
                elapsed = 0;
            }
        } else if (level >= 0) {
            light = std::min(kFade, light + dt);
        }
    }

private:
    // Distinct from -1, which selects the menu's flat picture.
    static constexpr int kWaiting = -2;
};

}  // namespace openrac::frontend
