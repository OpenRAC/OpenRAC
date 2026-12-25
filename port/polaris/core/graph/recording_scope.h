// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Scopes native work to a compiled graph pass on the recording thread.
#pragma once

#include <stdexcept>

#include "polaris/core/graph/frame_graph.h"

namespace openrac::renderer::graph {
namespace detail {
// Returns how many RecordingScopes are open on this thread.
inline unsigned& recording_depth() {
    thread_local unsigned depth = 0;

    return depth;
}
}  // namespace detail

// Executors enter this only while recording a compiled work pass. Native GPU
// work requires this boundary; an export cannot authorize work of its own.
class RecordingScope {
public:
    // Opens a scope for `pass`; throws std::logic_error unless it is a named work pass.
    explicit RecordingScope(const PlannedPass& pass) {
        // Native GPU work is only recorded inside a named work pass of the graph.
        if (pass.kind != PassKind::Work || pass.name.empty()) {
            throw std::logic_error("native GPU work requires a named graph work pass");
        }

        ++detail::recording_depth();
    }

    // Closes the scope.
    ~RecordingScope() { --detail::recording_depth(); }

    RecordingScope(const RecordingScope&) = delete;
    RecordingScope& operator=(const RecordingScope&) = delete;
};

// True while a RecordingScope is open on this thread.
[[nodiscard]] inline bool recording_active() {
    return detail::recording_depth() != 0;
}

// Throws std::logic_error when no RecordingScope is open on this thread.
inline void require_recording() {
    // Native GPU work must run inside a RecordingScope, so the graph knows of it.
    if (!recording_active()) {
        throw std::logic_error("native GPU work bypassed the render graph");
    }
}
}  // namespace openrac::renderer::graph
