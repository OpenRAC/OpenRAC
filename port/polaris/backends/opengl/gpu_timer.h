// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// How long the graphics card takes for each timed section of a frame (stats::GpuHooks).

#pragma once

#include <cstdint>
#include <deque>
#include <vector>

#include "polaris/backends/opengl/calls.h"

namespace openrac::renderer::gpu::opengl {

class GpuTimer {
public:
    // Returns whether the context of `calls` can time.
    [[nodiscard]] static bool works(const Calls& calls);

    // Starts to time what is drawn from now, for section `section` of frame `serial`. False while
    // another section is timed: OpenGL times one at a time.
    bool begin(const Calls& calls, std::uint64_t serial, int section);

    // Ends the section that begin() started.
    void end(const Calls& calls);

    // Hands the times that came back to stats, without waiting for the others.
    void poll(const Calls& calls);

    // Frees the queries.
    void release(const Calls& calls);

private:
    // A section whose time is not back yet.
    struct Pending {
        GLuint query = 0;
        std::uint64_t serial = 0;
        int section = 0;
    };

    std::deque<Pending> m_pending;  // The oldest first.
    std::vector<GLuint> m_free;     // Queries that can be used again.
    bool m_running = false;         // Whether the newest of m_pending is still timed.
};

}  // namespace openrac::renderer::gpu::opengl
