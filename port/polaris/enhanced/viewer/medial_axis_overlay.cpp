// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The medial axis overlay (medial_axis_overlay.h): reads the baker's report and draws it as lines.

#include "polaris/enhanced/viewer/medial_axis_overlay.h"

#include <algorithm>
#include <cmath>
#include <fstream>

#include "common/json.h"

namespace openrac::lighting {
namespace {
// Orange keeps floor connectivity distinct from reflection coverage and room markers.
constexpr renderer::Vec3 kAxisColour{1, .45f, .05f};
// World-space dash lengths remain stable as the camera moves closer to the graph.
constexpr double kDashLength = .45;
constexpr double kDashPeriod = .75;
// Baked jump arcs are subdivided; reject malformed segments before expanding them into dashes.
constexpr float kMaximumJumpSegmentLength = 128;

// Returns an endpoint on the original line, keeping dashed geometry on the baked trajectory.
renderer::Vec3 line_point(renderer::Vec3 start, renderer::Vec3 delta, float fraction) {
    return {
        start[0] + delta[0] * fraction,
        start[1] + delta[1] * fraction,
        start[2] + delta[2] * fraction
    };
}

// Splits a checked jump arc segment into visible dashes without changing its trajectory.
void jump_segment(
    std::vector<DebugLineVertex>& vertices, renderer::Vec3 start, renderer::Vec3 end, double& phase
) {
    const renderer::Vec3 delta{end[0] - start[0], end[1] - start[1], end[2] - start[2]};
    const double length = std::sqrt(renderer::dot(delta, delta));

    // Repeated endpoints have no visible segment and cannot define a direction.
    if (length <= 0) {
        return;
    }

    // Lay dashes along the jump, continuing the phase from the last one.
    for (double distance = -phase; distance < length; distance += kDashPeriod) {
        const double first = std::max(0., distance);
        const double last = std::min(length, distance + kDashLength);

        // Gaps are omitted geometry, so hidden-line rendering preserves the dashed pattern too.
        if (last > first) {
            vertices.push_back(
                {line_point(start, delta, static_cast<float>(first / length)), kAxisColour}
            );
            vertices.push_back(
                {line_point(start, delta, static_cast<float>(last / length)), kAxisColour}
            );
        }
    }

    phase = std::fmod(phase + length, kDashPeriod);
}

// Appends the vertices of one `row` of the kind `name` (`width` values a row) to `vertices`, with
// jump dashes continuing from `phase`. Returns why the row is bad, or nullptr.
const char* append_row(
    std::vector<DebugLineVertex>& vertices,
    const json::Value& row,
    std::string_view name,
    unsigned width,
    double& phase
) {
    // A row of the wrong width is a bad report.
    if (!row.is_array() || row.items().size() != width) {
        return "invalid medial axis point";
    }

    // Every value must be a finite coordinate in range.
    for (const auto& v : row.items()) {
        // A non-finite or huge value is a bad report.
        if (!v.is_number() || !std::isfinite(v.number()) || std::abs(v.number()) > 1e7) {
            return "invalid medial axis coordinate";
        }
    }

    renderer::Vec3 p{float(row[0].number()), float(row[1].number()), float(row[2].number())};

    // Six values are a segment; three are a point.
    if (width == 6) {
        const renderer::Vec3 end{
            float(row[3].number()), float(row[4].number()), float(row[5].number())
        };

        // Airborne traversal is dashed; the supported medial axis remains continuous.
        if (name == "jump_paths") {
            const renderer::Vec3 delta{end[0] - p[0], end[1] - p[1], end[2] - p[2]};

            // Report coordinates can be valid while a corrupt link spans the entire level.
            if (renderer::dot(delta, delta)
                > kMaximumJumpSegmentLength * kMaximumJumpSegmentLength) {
                return "medial jump segment too long";
            }

            jump_segment(vertices, p, end, phase);
        } else {
            vertices.push_back({p, kAxisColour});
            vertices.push_back({end, kAxisColour});
        }

        return nullptr;
    }

    const renderer::Vec3 colour =
        name == "junctions" ? renderer::Vec3{1, .2f, .8f} : renderer::Vec3{1, 1, 1};

    // A point is drawn as a cross along each axis.
    for (unsigned axis = 0; axis < 3; ++axis) {
        // One arm each way.
        for (const float sign : {-1.f, 1.f}) {
            auto q = p;

            q[axis] += .4f * sign;
            vertices.push_back({q, colour});
        }
    }

    return nullptr;
}
}  // namespace

Result<std::vector<DebugLineVertex>> medial_axis_debug_vertices(std::string_view report) {
    json::Value document;
    std::string error;

    // Only version 1 reports are read.
    if (!json::parse(report, document, error) || document["version"].number() != 1) {
        return unexpected(Error{"invalid medial axis report"});
    }

    std::vector<DebugLineVertex> vertices;
    double phase = 0;

    // Each kind of row is drawn its own way.
    for (const char* name : {"paths", "jump_paths", "junctions", "centres"}) {
        const auto& rows = document[name];
        const bool jumps = std::string_view(name) == "jump_paths";
        const unsigned width = jumps || std::string_view(name) == "paths" ? 6 : 3;

        // Reports baked before typed jump paths contain only solid floor paths.
        if (jumps && rows.is_null()) {
            continue;
        }

        // A missing or huge array is a bad report.
        if (!rows.is_array() || rows.items().size() > 100000) {
            return unexpected(Error{"invalid medial axis array"});
        }

        // Every row must have the kind's width.
        for (const auto& row : rows.items()) {
            const char* why = append_row(vertices, row, name, width, phase);

            // A bad row is a bad report.
            if (why != nullptr) {
                return unexpected(Error{why});
            }
        }
    }

    return vertices;
}

Result<std::size_t> MedialAxisOverlay::load(const std::filesystem::path& path) {
    release();

    // File errors are returned as a report error.
    try {
        // A missing report draws nothing.
        if (!std::filesystem::exists(path)) {
            return std::size_t{0};
        }

        const auto bytes = std::filesystem::file_size(path);

        // Reports are capped at 16 MiB.
        if (bytes > std::uintmax_t{16} * 1024 * 1024) {
            return unexpected(Error{"medial axis report too large"});
        }

        std::ifstream file(path, std::ios::binary);
        std::string text(static_cast<std::size_t>(bytes), '\0');

        // A short read is an error.
        if (!file.read(text.data(), static_cast<std::streamsize>(bytes))) {
            return unexpected(Error{"cannot read medial axis report"});
        }

        auto vertices = medial_axis_debug_vertices(text);

        // A bad report is passed on.
        if (!vertices) {
            return unexpected(vertices.error());
        }

        const auto count = vertices->size() / 2;

        m_lines.set_vertices(std::move(*vertices));
        return count;
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

bool MedialAxisOverlay::draw(
    const renderer::FrameInput& input, renderer::RenderState& state, std::string& error
) {
    return m_lines.draw(input, state, error);
}

void MedialAxisOverlay::release() {
    m_lines.release();
}
}  // namespace openrac::lighting
