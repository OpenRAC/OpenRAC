// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Private renderer utilities shared by scene uploads, instances, lighting and shadows.
#pragma once
#include <array>
#include <cstddef>
#include <memory>
#include <string>

#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/math.h"
#include "renderer/settings/render_opt.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif
namespace openrac::scene::render_detail {
// Whether the Vulkan backend's GPU-driven path is on; always false in a GL build.
inline bool gpu_driven() {
#if defined(OPENRAC_VULKAN)
    return vkgl::gpu_driven_active();
#else
    return false;
#endif
}

// The joint palette texture: RGBA32F, four texels (columns) per matrix, this many texels a row.
inline constexpr int kPaletteWidth = 1024;
inline constexpr gl::GLenum kRgba32f = 0x8814;  // GL_RGBA32F
inline constexpr gl::GLenum kPaletteUnit = 1;   // The texture unit it is bound to.
// The ties' lit colours: RGBA8, one texel per colour, this many a row.
inline constexpr int kLightWidth = 1024;
inline constexpr gl::GLenum kLightUnit = 2;  // The texture unit it is bound to.

// Returns a byte offset into the bound buffer as the pointer GL's draw and attribute calls take.
inline const void* offset(std::size_t bytes) {
    // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes a buffer offset as a pointer
    return reinterpret_cast<const void*>(bytes);
}

// Lets `target` and its GL objects go: a FrameBuffer frees them only in release() (its destructor
// runs where the context may be gone), so a reset alone would keep them on the GPU.
inline void release_target(std::unique_ptr<renderer::FrameBuffer>& target) {
    // Nothing made yet.
    if (!target) {
        return;
    }

    target->release();
    target.reset();
}

// Makes `target` a square map of `size` for the sun's and the hero's shadows (the atlas and its
// static caches): depth alone (shadow-depth-only), or, as before it, a colour with a depth-stencil
// texture. Each one that is copied into another must be made the same way, for the same format.
inline bool create_shadow_target(renderer::FrameBuffer& target, int size, std::string& error) {
    return renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowDepthOnly)
               ? target.create_depth(size, size, error)
               : target.create(size, size, error, 1, true);
}

// The sides of what a camera sees (its view and projection, column-major), as planes a point is
// inside of when a x + b y + c z + d >= 0: left, right, bottom, top. Near and far are left out, so
// that nothing depends on the projection's depth range; they would leave out little.
inline std::array<std::array<float, 4>, 4> frustum_sides(const renderer::Mat4& m) {
    const auto row = [&](int i) {
        return std::array<float, 4>{m[i], m[4 + i], m[8 + i], m[12 + i]};
    };
    const auto x = row(0);
    const auto y = row(1);
    const auto w = row(3);
    std::array<std::array<float, 4>, 4> planes{};

    // Each side is the clip w row plus or minus the x or y row.
    for (int k = 0; k < 4; ++k) {
        planes[0][k] = w[k] + x[k];
        planes[1][k] = w[k] - x[k];
        planes[2][k] = w[k] + y[k];
        planes[3][k] = w[k] - y[k];
    }

    return planes;
}

// Whether a box is wholly outside one of the sides: its corner furthest along the side's inward
// direction is outside it.
template <std::size_t N>
bool outside(
    const std::array<std::array<float, 4>, N>& planes,
    const renderer::Vec3& low,
    const renderer::Vec3& high,
    std::size_t plane_count = N
) {
    // Only the first `plane_count` sides are tested.
    for (std::size_t i = 0; i < plane_count; ++i) {
        const auto& p = planes[i];
        const float x = p[0] >= 0.0f ? high[0] : low[0];
        const float y = p[1] >= 0.0f ? high[1] : low[1];
        const float z = p[2] >= 0.0f ? high[2] : low[2];

        // Even the box's most inward corner is behind this side, so the whole box is.
        if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0.0f) {
            return true;
        }
    }

    return false;
}

}  // namespace openrac::scene::render_detail
