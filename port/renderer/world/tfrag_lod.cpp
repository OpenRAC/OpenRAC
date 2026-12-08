// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-engine/src/tfrag_lod.rs and
// crates/rc-formats/src/tfrag.rs: ISC License, Copyright (c) 2026 ReRAC contributors.

#include "renderer/world/tfrag_lod.h"

#include <cmath>

namespace openrac::renderer::world {

namespace {

// Per-frame frustum, projection, and cull constants shared across all tfrag evaluations.
struct FrameConstants {
    float tan_x = 0.0f;           // Horizontal view half-angle tangent.
    float tan_y = 0.0f;           // Vertical view half-angle tangent.
    float kx = 0.0f;              // Horizontal frustum plane normal length.
    float ky = 0.0f;              // Vertical frustum plane normal length.
    float inv_tan_x_near = 0.0f;  // Precomputed 1.0f / (tan_x * kNear).
    float inv_tan_y_near = 0.0f;  // Precomputed 1.0f / (tan_y * kNear).
    float inv_near = 0.0f;        // Precomputed 1.0f / kNear.
    float clip_a = 0.0f;          // Clip-space depth scale coefficient.
    float clip_b = 0.0f;          // Clip-space depth offset coefficient.
    float far_cull = 0.0f;        // Maximum view depth before far culling.
};

// Computes frame-invariant frustum and clip-space constants from `tan_x`, `tan_y`, and `far_cull`.
FrameConstants make_frame_constants(float tan_x, float tan_y, float far_cull) {
    const float depth_denom = kNear * (kFar - kNear);
    FrameConstants frame{
        tan_x,
        tan_y,
        std::sqrt(1.0f + tan_x * tan_x),
        std::sqrt(1.0f + tan_y * tan_y),
        0.0f,
        0.0f,
        1.0f / kNear,
        (kFar + kNear) / depth_denom,
        (kNear * -2.0f * kFar) / depth_denom,
        far_cull,
    };

    // Guard against division by zero on degenerate horizontal frustum inputs.
    if (tan_x != 0.0f) {
        frame.inv_tan_x_near = 1.0f / (tan_x * kNear);
    }

    // Guard against division by zero on degenerate vertical frustum inputs.
    if (tan_y != 0.0f) {
        frame.inv_tan_y_near = 1.0f / (tan_y * kNear);
    }

    return frame;
}

// The VU's CLIP judgement of one vertex against |w|: +x, -x, +y, -y, +z, -z.
std::uint32_t clip_flags(float x, float y, float z, float w) {
    const float aw = std::fabs(w);

    return static_cast<std::uint32_t>(x > aw) | static_cast<std::uint32_t>(x < -aw) << 1

           | static_cast<std::uint32_t>(y > aw) << 2 | static_cast<std::uint32_t>(y < -aw) << 3
           | static_cast<std::uint32_t>(z > aw) << 4 | static_cast<std::uint32_t>(z < -aw) << 5;
}

}  // namespace

int tfrag_mode_list(std::uint32_t mode) {
    // MSCAL 6 draws the LOD 2 list.
    if (mode == 6) {
        return 2;
    }

    // MSCAL 8 and 0xa draw the LOD 1 lists; every other mode draws LOD 0.
    if (mode == 8 || mode == 0xa) {
        return 1;
    }

    return 0;
}

std::array<float, 3> tfrag_lod_distances(float lod_base) {
    return {lod_base * 6.0f, lod_base * 4.0f, lod_base + lod_base};
}

std::array<std::int32_t, 3> tfrag_lod_thresholds(float lod_base) {
    const auto d = tfrag_lod_distances(lod_base);

    return {
        static_cast<std::int32_t>(d[0] * 1024.0f),
        static_cast<std::int32_t>(d[1] * 1024.0f),
        static_cast<std::int32_t>(d[2] * 1024.0f),
    };
}

std::uint32_t tfrag_lod_mode(
    float centre_depth, float radius, bool base_only, const std::array<std::int32_t, 3>& thresholds
) {
    const auto far = static_cast<std::int32_t>(centre_depth + radius);
    const auto near = static_cast<std::int32_t>(centre_depth - radius);

    const auto [d0, d1, d2] = thresholds;

    // Wholly beyond D0, or a tfrag with only a base level: LOD 2, no morph.
    if (base_only || near >= d0) {
        return 6;
    }

    // Straddling D0: LOD 1 with the LOD-01 collapse.
    if (far >= d0) {
        return 8;
    }

    // Wholly between D1 and D0: LOD 1 with the LOD-01 morph.
    if (near >= d1) {
        return 0xa;
    }

    // Straddling D1: LOD 0 with both morphs and the LOD-0 collapse.
    if (far >= d1) {
        return 0xe;
    }

    // Reaching past D2: LOD 0 with the LOD-0 morph; nearer than D2, no morph.
    if (near >= d2 || far >= d2) {
        return 0x10;
    }

    return 0x14;
}

namespace {

// Evaluates TfragProc culling and LOD mode for `tfrag` using precomputed `frame` constants.
std::uint32_t eval_tfrag_proc(
    const TfragCull& tfrag,
    const Vec3& camera_int,
    const std::array<Vec3, 3>& rows,
    const std::array<std::int32_t, 3>& thresholds,
    const FrameConstants& frame
) {
    const auto& s = tfrag.sphere;
    const Vec3 d{s[0] - camera_int[0], s[1] - camera_int[1], s[2] - camera_int[2]};
    const Vec3 p{dot(rows[0], d), dot(rows[1], d), dot(rows[2], d)};
    const float r = s[3];
    const float far = r + p[2];
    const float near = -r + p[2];

    // Cull a sphere wholly beyond the far cull or wholly in front of the near plane.
    if (frame.far_cull - near < 0.0f || kNear - far >= 0.0f) {
        return kTfragCulled;
    }

    const float ax = std::fabs(p[0]);
    const float ay = std::fabs(p[1]);

    // Cull a sphere wholly outside a side plane of the view.
    if (frame.tan_x * p[2] - (ax - r * frame.kx) < 0.0f
        || frame.tan_y * p[2] - (ay - r * frame.ky) < 0.0f) {
        return kTfragCulled;
    }

    const bool inside = frame.tan_x * p[2] - (ax + r * frame.kx) >= 0.0f
                        && frame.tan_y * p[2] - (ay + r * frame.ky) >= 0.0f && far - kFar < 0.0f
                        && near - kNear >= 0.0f;

    // A sphere not wholly inside the view has its box corners CLIP-tested.
    if (!inside) {
        std::uint32_t all_out = 0x3f;
        std::uint32_t any_guard = 0;

        // Each corner as a clip-space vertex, tested as it is and against the 4x guard band.
        for (const auto& c : tfrag.corners) {
            const Vec3 dc{c[0] - camera_int[0], c[1] - camera_int[1], c[2] - camera_int[2]};
            const Vec3 v{dot(rows[0], dc), dot(rows[1], dc), dot(rows[2], dc)};
            const float cx = v[0] * frame.inv_tan_x_near;
            const float cy = v[1] * frame.inv_tan_y_near;
            const float cz = v[2] * frame.clip_a + frame.clip_b;
            const float cw = v[2] * frame.inv_near;

            all_out &= clip_flags(cx, cy, cz, cw);
            any_guard |= clip_flags(cx * 0.25f, cy * 0.25f, cz, cw);
        }

        // All corners outside one plane: the tfrag is out of view.
        if (all_out != 0) {
            return kTfragCulled;
        }

        // Any corner outside the guard band takes the clipping path.
        if (any_guard != 0) {
            return kTfragClip;
        }
    }

    return tfrag_lod_mode(p[2], r, tfrag.base_only, thresholds);
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): public API with seven inputs, kept for its callers and the pin test
std::uint32_t tfrag_proc(
    const TfragCull& tfrag,
    const Vec3& camera_int,
    const std::array<Vec3, 3>& rows,
    const std::array<std::int32_t, 3>& thresholds,
    float tan_x,
    float tan_y,
    float far_cull
) {
    return eval_tfrag_proc(
        tfrag, camera_int, rows, thresholds, make_frame_constants(tan_x, tan_y, far_cull)
    );
}

TfragLodConstants tfrag_lod_constants(float lod_base, const WorldFog& fog) {
    const auto [d0, d1, d2] = tfrag_lod_distances(lod_base);
    const float cf20 =
        (fog.far_intensity - fog.near_intensity) / ((fog.far_dist - fog.near_dist) * 0.0009765625f);
    const float f0 = d0 * cf20;
    const float f1 = d1 * cf20;
    const float f2 = d2 * cf20;
    const float a = 1.0f / (f0 - f1);
    const float b = 1.0f / (f1 - f2);
    TfragLodConstants k;

    k.k666 = {a * 0.5f, -a, 0.0f, f0};
    k.k667 = {b * 0.5f, -b, 0.0f, f1};
    k.k668 = {f1 * a * -0.5f, f0 * a, 0.0f, 0.0f};
    k.k669 = {f2 * b * -0.5f, f1 * b, 0.0f, 0.0f};
    k.w_slope = fog.terms().slope;

    return k;
}

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers and the pin test
void tfrag_modes(
    std::span<const TfragCull> tfrags,
    float lod_base,
    const WorldCamera& camera,
    std::span<const std::uint8_t> occlusion,
    float far_cull,
    std::span<std::uint32_t> out
) {
    // Nothing to evaluate when there are no tfrags or no output slots.
    if (tfrags.empty() || out.empty()) {
        return;
    }

    const auto thresholds = tfrag_lod_thresholds(lod_base);
    const auto rows = camera.vu_rows();
    const Vec3 cam{camera.eye[0] * kUnits, camera.eye[1] * kUnits, camera.eye[2] * kUnits};
    const FrameConstants frame = make_frame_constants(camera.tan_x, camera.tan_y, far_cull);

    // One mode per tfrag, up to the shorter of the two spans.
    for (std::size_t i = 0; i < tfrags.size() && i < out.size(); ++i) {
        // The occlusion mask is tested before the sphere (seen in game code: TfragProc).
        if (!tfrags[i].occlusion.visible(occlusion)) {
            out[i] = kTfragCulled;
            continue;
        }

        out[i] = eval_tfrag_proc(tfrags[i], cam, rows, thresholds, frame);
    }
}

}  // namespace openrac::renderer::world
