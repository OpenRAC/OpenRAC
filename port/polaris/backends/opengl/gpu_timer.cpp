// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Times sections of a frame with OpenGL's queries (gpu_timer.h).

#include "polaris/backends/opengl/gpu_timer.h"

#include <cstdint>

#include "common/stats.h"

namespace openrac::renderer::gpu::opengl {

bool GpuTimer::works(const Calls& calls) {
    return calls.GetQueryObjectui64v != nullptr;
}

bool GpuTimer::begin(const Calls& calls, std::uint64_t serial, int section) {
    // The section goes without a time.
    if (m_running) {
        return false;
    }

    GLuint query = 0;

    // One whose time was read serves again.
    if (m_free.empty()) {
        calls.GenQueries(1, &query);
    } else {
        query = m_free.back();
        m_free.pop_back();
    }

    calls.BeginQuery(GL_TIME_ELAPSED, query);
    m_pending.push_back({.query = query, .serial = serial, .section = section});
    m_running = true;

    return true;
}

void GpuTimer::end(const Calls& calls) {
    // begin() may have declined.
    if (m_running) {
        calls.EndQuery(GL_TIME_ELAPSED);
        m_running = false;
    }
}

void GpuTimer::poll(const Calls& calls) {
    // The times come back in the order of the sections.
    while (m_pending.size() > (m_running ? 1u : 0u)) {
        const Pending& oldest = m_pending.front();
        GLuint back = 0;

        calls.GetQueryObjectuiv(oldest.query, GL_QUERY_RESULT_AVAILABLE, &back);

        // Nor are those after it.
        if (back == 0) {
            return;
        }

        GLuint64 nanoseconds = 0;

        calls.GetQueryObjectui64v(oldest.query, GL_QUERY_RESULT, &nanoseconds);
        stats::gpu_result(oldest.serial, oldest.section, static_cast<double>(nanoseconds) * 1e-6);
        m_free.push_back(oldest.query);
        m_pending.pop_front();
    }
}

void GpuTimer::release(const Calls& calls) {
    end(calls);

    // Those still waited for are dropped.
    for (const Pending& pending : m_pending) {
        m_free.push_back(pending.query);
    }

    calls.DeleteQueries(static_cast<GLsizei>(m_free.size()), m_free.data());
    m_pending.clear();
    m_free.clear();
}

}  // namespace openrac::renderer::gpu::opengl
