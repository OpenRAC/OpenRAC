// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// When to ask the GPU again for an image it had no memory for. A refused allocation can hold the
// frame up, so an effect that goes without its images asks for them once in a while, not at every
// frame, and comes back when there is memory again.

#pragma once

#include <chrono>

namespace openrac::renderer::gpu {

// The state of one owner's optional images: whether the last allocation was refused, and when.
class AllocationRetry {
public:
    using Clock = std::chrono::steady_clock;

    // How long the owner goes without before it asks again.
    static constexpr std::chrono::seconds kDelay{2};

    // Returns whether an allocation may be tried at `now`.
    [[nodiscard]] bool due(Clock::time_point now) const {
        return !m_refused || now - m_refused_at >= kDelay;
    }

    // Notes that an allocation was refused at `now`. True for the first of a run of them, the one
    // worth a log line.
    bool refused(Clock::time_point now) {
        const bool first = !m_refused;

        m_refused = true;
        m_refused_at = now;

        return first;
    }

    // Notes that the images were made. True when an allocation had been refused before.
    bool made() {
        const bool recovered = m_refused;

        m_refused = false;

        return recovered;
    }

private:
    Clock::time_point m_refused_at{};  // The last refusal, while m_refused.
    bool m_refused = false;            // The last allocation was refused.
};

}  // namespace openrac::renderer::gpu
