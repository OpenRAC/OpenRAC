// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A debug overlay of the baker's medial axis report.

#pragma once
#include <filesystem>

#include "common/result.h"
#include "polaris/enhanced/viewer/debug_lines.h"

namespace openrac::lighting {
// Optional baker diagnostics. Missing reports leave ordinary rendering unaffected.
Result<std::vector<DebugLineVertex>> medial_axis_debug_vertices(std::string_view report);

// Draws the medial axis from a bake report. Only the render thread uses it.
class MedialAxisOverlay {
public:
    // Loads the report at `path`. Returns the number of line vertices, or why it failed.
    Result<std::size_t> load(const std::filesystem::path& path);
    // Draws the lines. False with `error` set when it fails.
    bool draw(const renderer::FrameInput& input, renderer::RenderState& state, std::string& error);
    // Frees the lines.
    void release();

private:
    DebugLines m_lines;  // The loaded lines.
};
}  // namespace openrac::lighting
