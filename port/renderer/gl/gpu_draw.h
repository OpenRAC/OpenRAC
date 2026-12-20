// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The inputs of the GPU instance culling the Vulkan backend runs: each instance's bounds, the view
// they are culled against, and the CPU reference of the cull shader's zero-coverage test
// (gpu_draw.inc). Geometry and materials stay in the scene renderer; the Vulkan backend allocates
// and submits.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace openrac::renderer {

// Native GPU instance-culling inputs. Geometry and material policy stay in
// the scene renderer; the Vulkan backend owns allocation and submission.
//
// GpuCullBounds is one instance's entry: its world box and its visibility word, 32 bytes as the
// cull shader reads them.
struct GpuCullBounds {
    // The instance's world box, least and greatest corner.
    std::array<float, 3> low{}, high{};
    // The instance's occlusion word (OcclusionBits in world/draw_data.h); 0x7f80 is always visible.
    std::uint32_t occlusion = 0x7f80;
    std::uint32_t flags = 0;  // 1: valid box, 2: UI (bypass world visibility)
};

static_assert(sizeof(GpuCullBounds) == 32);

// The view the GPU culls a batch's instances against: its frustum planes, the frame's
// visibility mask, and the zero-coverage test's inputs.
struct GpuCullView {
    std::array<std::array<float, 4>, 6> planes{};  // The frustum planes; plane_count are used.
    std::array<std::uint8_t, 128> pvs{};           // The frame's 1,024-bit visibility mask.
    unsigned plane_count = 0;                      // How many of `planes` the test uses.
    bool use_pvs = false;   // True to test each occlusion word against `pvs`.
    bool bypass_ui = true;  // True to let UI instances skip the world visibility tests.
    // The zero-coverage cull (cull-zero-coverage, docs/port/RENDER_PERF.md, R-19): an instance
    // whose projected bounds hold no sample position of the view is not drawn. The caller sets
    // `coverage` once it has filled in what the view's draws rasterise with.
    bool coverage = false;
    std::array<float, 16> clip{};     // The draws' view-projection, column-major.
    std::array<float, 4> viewport{};  // The draws' viewport: x, y, width, height in pixels.
    unsigned samples = 1;             // The target's samples a pixel; above 1 nothing is culled.
};

// The sub-pixel margin around projected bounds: the rasteriser snaps vertices to at least a
// sixteenth of a pixel (Vulkan's 4 bits, documented), doubled for the projection's float error.
inline constexpr float kCoverageMargin = 0.125f;

// The smallest clip-space w a bounds corner may have for the test to be made: a corner on or
// behind the eye's plane projects without limit, so such bounds are always kept.
inline constexpr float kCoverageMinimumW = 1.0e-6f;

// Returns whether an instance whose world bounds are `low` to `high` may light a sample of
// `view`: the CPU reference of the cull shader's zero-coverage test (gpu_draw.inc, which computes
// the same in the same order). Its triangles lie inside the box, so with every corner in front of
// the eye their fragments lie inside the projected corners' rectangle; with one sample a pixel
// the samples are the pixel centres (k + 0.5), so a rectangle, widened by kCoverageMargin, that
// holds no centre in x or none in y lights nothing. True whenever the test cannot be made.
inline bool covers_a_sample(
    const GpuCullView& view, const std::array<float, 3>& low, const std::array<float, 3>& high
) {
    // Off, or multisampled: samples may sit anywhere in a pixel, so every overlap could light one.
    if (!view.coverage || view.samples != 1) {
        return true;
    }

    std::array<float, 2> least{1.0e30f, 1.0e30f};
    std::array<float, 2> most{-1.0e30f, -1.0e30f};

    // The eight corners, projected to the viewport's pixels.
    for (int corner = 0; corner < 8; ++corner) {
        const float x = (corner & 1) != 0 ? high[0] : low[0];
        const float y = (corner & 2) != 0 ? high[1] : low[1];
        const float z = (corner & 4) != 0 ? high[2] : low[2];
        const auto& m = view.clip;
        const float cx = ((m[0] * x + m[4] * y) + m[8] * z) + m[12];
        const float cy = ((m[1] * x + m[5] * y) + m[9] * z) + m[13];
        const float cw = ((m[3] * x + m[7] * y) + m[11] * z) + m[15];

        // A corner at or behind the eye: the projection is unbounded, the instance kept.
        if (!(cw > kCoverageMinimumW)) {
            return true;
        }

        const std::array<float, 2> ndc{cx / cw, cy / cw};

        // Each axis to the viewport's pixels.
        for (int k = 0; k < 2; ++k) {
            const float pixel = view.viewport[k] + (ndc[k] * 0.5f + 0.5f) * view.viewport[k + 2];

            least[k] = std::min(least[k], pixel);
            most[k] = std::max(most[k], pixel);
        }
    }

    // A pixel centre k + 0.5 inside the widened rectangle, on each axis.
    for (int k = 0; k < 2; ++k) {
        const float first = std::ceil(least[k] - kCoverageMargin - 0.5f);
        const float last = std::floor(most[k] + kCoverageMargin - 0.5f);

        // None on this axis: no sample is inside.
        if (!(last >= first)) {
            return false;
        }
    }

    return true;
}

// A handle to instances the Vulkan backend culls on the GPU (vkgl::gpu_instances), valid only
// in the recording it was made in. An empty batch (recording 0) when GPU-driven drawing is off.
struct GpuInstanceBatch {
    // The recording the batch belongs to; 0 for an empty batch.
    std::uint64_t recording = 0;
    // The frame's GPU-driven page and the instance group within it.
    std::uint32_t page = 0, group = 0;

    // Returns whether the batch holds instances.
    explicit operator bool() const { return recording != 0; }
};

// A run of indices to draw for one instance group of a GPU-driven page.
struct GpuIndexRange {
    unsigned first, count;  // The first index and the index count.
    std::uint32_t group;    // The instance group in the page.
};

}  // namespace openrac::renderer
