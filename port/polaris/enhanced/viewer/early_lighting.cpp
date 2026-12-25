// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The early lighting pass (early_lighting.h): its compute pass, the cloud noise, and its shader
// bindings.

#include "polaris/enhanced/viewer/early_lighting.h"

#include <cmath>
#include <cstdint>

#include "common/env.h"
#include "common/log.h"
#include "common/stats.h"
#include "enhanced_viewer_shaders.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/enhanced/renderer/compute_graph.h"
#include "polaris/enhanced/renderer/shader_recipe_sources.h"
#include "polaris/enhanced/viewer/probe_lighting.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "renderer_shaders.h"

namespace openrac::lighting {

namespace {
constexpr int kCloudNoiseSize = 64;
// Vulkan tracks 2D and buffer bindings separately. Slot 18 also carries early AO or water bodies
// in the buffer binding. The mesh's water maps occupy the 2D bindings on slots 19 and 20.
constexpr int kCloudNoiseUnit = 18;
constexpr std::size_t kResolvedBytesPerPixel = 8;
// Vulkan guarantees a 128 MiB storage range. Larger views keep coarse interpolation.
constexpr std::size_t kResolvedStorageLimit = 128 * 1024 * 1024;

// Populate a repeatable RGBA tile once. Each channel is independent periodic value noise.
renderer::gpu::Texture make_cloud_noise() {
    const auto noise = [](int x, int y, int cells, unsigned channel) {
        const auto corner = [cells, channel](unsigned a, unsigned b) {
            std::uint32_t hash = ((a % cells) * 1597334677u) ^ ((b % cells) * 3812015801u)
                                 ^ ((channel + 1) * 2798796415u);
            hash = (hash ^ (hash >> 16)) * 2246822519u;
            return static_cast<float>((hash ^ (hash >> 13)) & 255u) / 255.f;
        };
        const int span = kCloudNoiseSize / cells;
        const unsigned a = x / span;
        const unsigned b = y / span;
        float u = static_cast<float>(x % span) / static_cast<float>(span);
        float v = static_cast<float>(y % span) / static_cast<float>(span);
        u = u * u * (3.f - 2.f * u);
        v = v * v * (3.f - 2.f * v);
        return std::lerp(
            std::lerp(corner(a, b), corner(a + 1, b), u),
            std::lerp(corner(a, b + 1), corner(a + 1, b + 1), u),
            v
        );
    };
    std::array<std::uint8_t, std::size_t{kCloudNoiseSize} * kCloudNoiseSize * 4> pixels{};

    // Fill the cloud noise texture, each channel its own noise.
    for (int y = 0; y < kCloudNoiseSize; ++y) {
        // One texel at a time.
        for (int x = 0; x < kCloudNoiseSize; ++x) {
            // Two octaves per channel, at 8 and 16 cells.
            for (unsigned channel = 0; channel < 4; ++channel) {
                const float value =
                    .75f * noise(x, y, 8, channel) + .25f * noise(x, y, 16, channel + 4);
                pixels[(y * kCloudNoiseSize + x) * 4 + channel] =
                    static_cast<std::uint8_t>(std::lround(255.f * value));
            }
        }
    }

    renderer::gpu::Texture texture;

    texture.make(
        {.width = kCloudNoiseSize,
         .height = kCloudNoiseSize,
         .sampler = renderer::gpu::kLinearRepeat},
        renderer::gpu::bytes_of(pixels)
    );

    return texture;
}
}  // namespace

void EarlyLighting::bind_cloud_noise(const renderer::Shader& shader, bool enabled) const {
    const auto uniform = shader.uniform("cloud_noise_texture");

    // Programs without cloud noise need no binding.
    if (uniform < 0) {
        return;
    }

    shader.set(uniform, kCloudNoiseUnit);
    renderer::gpu::use_texture(kCloudNoiseUnit, enabled ? m_cloud_noise.id() : 0);
}

bool EarlyLighting::supported() {
    static const bool& off = stats::probe(
        "OPENRAC_EARLY_LIGHTING_OFF", "Reference: full-resolution GI and cascades (reload level)"
    );
    return renderer::enhanced_rendering_available() && !off;
}

void EarlyLighting::prepare_cloud_noise(const renderer::FrameInput& input) {
    // The noise texture is made once, and only when cloud shadows are on.
    if (m_cloud_noise.id() != 0 || input.cloud_shadows.effective_strength() <= 0.f) {
        return;
    }

    m_cloud_noise = make_cloud_noise();
}

namespace {
// Returns whether a texture buffer of `words` texels fits the device's limit.
bool fits_texture_buffer(std::size_t words) {
    return words <= renderer::gpu::limits().buffer_texels;
}

bool compute_upscale_enabled() {
#if defined(__ANDROID__)
    return true;
#else
    // Exercise the mobile path in the desktop Vulkan regression tests.
    return env::flag(env::Var::EarlyUpscale);
#endif
}
}  // namespace

struct EarlyLighting::CacheLayout {
    int width;                // Target width in pixels.
    int height;               // Target height in pixels.
    int scale;                // Pixels a side of one cell.
    std::size_t cells;        // Cells of the lighting buffer.
    std::size_t guide_words;  // Words of the guide buffer.
    bool extra_guides;        // True when the guides carry cloud or fill shadows.
};

renderer::Shader* EarlyLighting::compute_variant(bool fast, int s, std::string& error) {
    renderer::Shader& compute = m_compute[(fast ? 1 : 0) + (s == 4 ? 2 : 0)];

    // Each variant is built on first use.
    if (!compute.id()) {
        const auto source =
            enhanced::recipe_sources::early_lighting(s, fast, shader_sources::runtime_options());

        // A failed build turns the pass off for the session.
        if (!compute.build_compute(
                fast ? "early GI and cascades (fast shadows)" : "early GI and cascades",
                source,
                error
            )) {
            m_failed = true;
            return nullptr;
        }
    }

    return &compute;
}

void EarlyLighting::size_buffers(const CacheLayout& layout) {
    using renderer::gpu::Format;
    using renderer::gpu::Usage;
    // The buffers are sized again only when the size, the scale or the extra guides change.
    const bool resized =
        layout.width != m_width || layout.height != m_height || layout.scale != m_scale;

    if (resized) {
        m_values.reserve(layout.cells * 4, Format::Rgba8, Usage::Stream);
    }

    if (resized || layout.extra_guides != m_extra_guides) {
        m_guides.reserve(layout.guide_words * 4, Format::R32Whole, Usage::Stream);
    }

    renderer::gpu::use_storage(9, m_values);
    renderer::gpu::use_storage(10, m_guides);
    renderer::gpu::use_texels(16, m_values);
    renderer::gpu::use_texels(17, m_guides);

    m_width = layout.width;
    m_height = layout.height;
    m_scale = layout.scale;
    m_extra_guides = layout.extra_guides;
}

void EarlyLighting::bind_inputs(
    const renderer::Shader& compute,
    unsigned depth,
    const renderer::FrameInput& input,
    const renderer::RenderTarget& target
) const {
    compute.set("early_cloud_guides", m_cloud_guides ? 1 : 0);
    bind_cloud_noise(compute, m_cloud_guides);
    renderer::gpu::use_texture(0, depth);
    compute.set("early_depth", 0);
    compute.set("surface_normals", 19);
    compute.set("surface_normals_enabled", target.normal_texture != 0 ? 1 : 0);
    renderer::gpu::use_texture(19, target.normal_texture);
    compute.set("early_projection", input.camera.projection);
    compute.set("early_view", input.camera.view);
}

bool EarlyLighting::dispatch(const CacheLayout& layout, std::string& error) const {
    const int width = layout.width;
    const int height = layout.height;
    const int s = layout.scale;

    const std::array<enhanced::ComputeOutput, 2> outputs{
        {{m_values.buffer(), layout.cells * 4, true},
         {m_guides.buffer(), layout.guide_words * 4, true}}
    };

    // Input capture follows lighting binding so probes, AO, tile masks and shadow maps match the dispatch.
    return enhanced::run_compute_graph(
        "early GI and cascades",
        outputs,
        [&] {
            const stats::Scope pass("early GI and cascades", stats::kGpu);
            renderer::gpu::dispatch(
                unsigned((width + 8 * s - 1) / (8 * s)), unsigned((height + 8 * s - 1) / (8 * s))
            );
        },
        error,
        enhanced::ComputeInputs::WithReadOnlyStorage,
        enhanced::SampledInputExports::Continuation
    );
}

bool EarlyLighting::upscale(
    unsigned depth,
    const renderer::FrameInput& input,
    const renderer::RenderTarget& target,
    const std::function<void(const renderer::Shader&)>& bind_lighting,
    std::string& error
) {
    auto& upscale = m_upscale[m_scale == 4 ? 1 : 0];

    if (!upscale.id()
        && !upscale.build_compute(
            "early GI upscale", enhanced::recipe_sources::early_upscale(m_scale), error
        )) {
        return false;
    }

    const std::size_t bytes = std::size_t(target.width) * target.height * kResolvedBytesPerPixel;

    if (bytes != m_resolved.size()) {
        m_resolved.reserve(bytes, renderer::gpu::Usage::Stream);
    }

    renderer::gpu::use_storage(12, m_resolved);

    upscale.use();
    bind_lighting(upscale);
    bind_inputs(upscale, depth, input, target);
    const float width = float(target.width), height = float(target.height);
    const auto& p = input.camera.projection;

    upscale.set("early_extent", width, height);
    upscale.set("early_values", 16);
    upscale.set("early_guides", 17);
    upscale.set("upscale_coarse_width", (target.width + m_scale - 1) / m_scale);
    upscale.set("upscale_coarse_height", (target.height + m_scale - 1) / m_scale);
    // Reuse the view's projection reciprocals and surface-error tolerance in every pixel.
    upscale.set(
        "upscale_eye_coefficients",
        2.f / (width * p[0]),
        2.f / (height * p[5]),
        (p[8] - 1.f) / p[0],
        (p[9] - 1.f) / p[5]
    );
    upscale.set("upscale_depth_coefficients", p[14], p[10] - 1.f);
    upscale.set(
        "upscale_tolerance_slope", 0.0002f + float(m_scale) * 0.1f / (std::abs(p[5]) * height)
    );

    renderer::gpu::use_texels(16, m_values);
    renderer::gpu::use_texels(17, m_guides);

    const std::array<enhanced::ComputeOutput, 1> outputs{{{m_resolved.id(), bytes, true}}};

    return enhanced::run_compute_graph(
        "early GI upscale",
        outputs,
        [&] {
            const stats::Scope pass("early GI upscale", stats::kGpu);
            renderer::gpu::dispatch(
                unsigned((target.width + 7) / 8), unsigned((target.height + 7) / 8)
            );
        },
        error,
        enhanced::ComputeInputs::All,
        enhanced::SampledInputExports::Continuation
    );
}

bool EarlyLighting::render(
    unsigned depth,
    const renderer::FrameInput& input,
    const renderer::RenderTarget& target,
    const std::function<void(const renderer::Shader&)>& bind_lighting,
    std::string& error
) {
    m_ready = false;
    m_upscaled = false;
    const int width = target.width;
    const int height = target.height;

    // The pass needs a perspective camera and a target of at least 2x2.
    if (m_failed || !supported() || !depth || width < 2 || height < 2
        || input.camera.projection[11] != -1.0f || input.camera.projection[0] == 0
        || input.camera.projection[5] == 0) {
        return false;
    }

    const bool normal =
        input.early_lighting_quality == renderer::EarlyLightingQuality::Normal
        && renderer::render_opt::enabled(renderer::render_opt::Opt::EarlyLightingQuarter);
    const int s = normal ? 4 : 2;
    const std::size_t cells = std::size_t((width + s - 1) / s) * ((height + s - 1) / s);
    const bool cloud_guides = input.cloud_shadows.effective_strength() > 0.f;
    const bool extra_guides = cloud_guides || input.shadow_cascades.fill > 0;
    const std::size_t guide_words = cells * (extra_guides ? 3 : 2);

    // The guide buffer must fit the device's texture buffer limit.
    if (!fits_texture_buffer(guide_words)) {
        return false;
    }

    // Shadow filtering Fast: four-tap shadows, one cascade at a time.
    const bool fast = input.shadow_filter == renderer::ShadowFilter::Fast;

    const renderer::Shader* const variant = compute_variant(fast, s, error);

    // A failed build turns the pass off for the session.
    if (variant == nullptr) {
        return false;
    }

    const renderer::Shader& compute = *variant;
    const CacheLayout layout{width, height, s, cells, guide_words, extra_guides};

    size_buffers(layout);
    m_cloud_guides = cloud_guides;
    prepare_cloud_noise(input);
    compute.use();
    bind_lighting(compute);
    bind_inputs(compute, depth, input, target);

    // The pass fails when its graph cannot run.
    if (!dispatch(layout, error)) {
        return false;
    }

    const std::size_t resolved_bytes = std::size_t(width) * height * kResolvedBytesPerPixel;

    if (compute_upscale_enabled() && !m_upscale_failed && target.normal_texture != 0
        && resolved_bytes <= kResolvedStorageLimit) {
        std::string upscale_error;

        m_upscaled = upscale(depth, input, target, bind_lighting, upscale_error);

        if (!m_upscaled) {
            m_upscale_failed = true;
            log::warn("early GI upscale: {}; using coarse cache interpolation", upscale_error);
        }
    }

    m_clip = renderer::multiply(input.camera.projection, input.camera.view);
    m_frame = input.frame;
    m_target = target.framebuffer;
    m_ready = true;
    renderer::gpu::use_texture(0, 0);
    stats::gauge("early lighting bytes", double((cells + guide_words) * 4));
    stats::gauge("early lighting texels", double(cells));

    return true;
}

void EarlyLighting::bind(
    const renderer::Shader& shader,
    const renderer::FrameInput& input,
    const renderer::RenderState& state
) const {
    bind_cloud_noise(shader, input.cloud_shadows.effective_strength() > 0.f);
    const bool active = matches(input, state);

    shader.set("early_lighting_enabled", active ? 1 : 0);
    const int upscale_uniform = shader.uniform("early_upscale_enabled");

    shader.set(upscale_uniform, active && m_upscaled && state.reuse_prepass_depth ? 1 : 0);

    // An inactive pass binds nothing more.
    if (!active) {
        return;
    }

    if (upscale_uniform >= 0) {
        renderer::gpu::use_storage(12, state.early_lighting.buffers[2]);
    }

    shader.set("early_extent", float(m_width), float(m_height));
    shader.set("early_scale", m_scale);
    shader.set("early_cloud_guides", m_cloud_guides ? 1 : 0);
    shader.set("early_projection", input.camera.projection);
    shader.set("early_values", 16);
    shader.set("early_guides", 17);

    // Bind both buffers' texture views, on units 16 and 17.
    for (unsigned i = 0; i < 2; ++i) {
        renderer::gpu::use_texels(16 + i, state.early_lighting.views[i]);
    }
}

bool EarlyLighting::matches(
    const renderer::FrameInput& input, const renderer::RenderState& state
) const {
    return state.early_lighting && state.early_lighting.buffers == cache().buffers && m_ready
           && m_frame == input.frame && m_target == state.target.framebuffer
           && renderer::gpu::target_area() == renderer::gpu::Rect{0, 0, m_width, m_height}
           && m_width == state.target.width && m_height == state.target.height
           && m_clip == renderer::multiply(input.camera.projection, input.camera.view);
}

std::span<const unsigned> EarlyLighting::buffers(
    const renderer::FrameInput& input, const renderer::RenderState& state
) const {
    // Stale caches cannot supply dependencies for another view or target.
    if (!matches(input, state)) {
        return {};
    }

    return std::span<const unsigned>(state.early_lighting.buffers).first(m_upscaled ? 3 : 2);
}

void EarlyLighting::release() {
    // Release every compute variant.
    for (auto& compute : m_compute) {
        compute.release();
    }

    for (auto& upscale : m_upscale) {
        upscale.release();
    }

    m_values.release();
    m_guides.release();
    m_resolved.release();
    m_cloud_noise.release();
    m_upscaled = false;
    m_upscale_failed = false;
    m_width = m_height = 0;
    m_ready = false;
    m_failed = false;
}
}  // namespace openrac::lighting
