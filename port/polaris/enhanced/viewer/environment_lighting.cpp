// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reflection validation and a single packed HDR texture upload; no runtime filtering.

#include "polaris/enhanced/viewer/environment_lighting.h"

#include <fstream>
#include <stdexcept>

#include "common/log.h"
#include "enhanced_viewer_shaders.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/core/frame/raster_pass.h"
#include "polaris/core/renderer.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/enhanced/viewer/environment_overlay.h"
#include "polaris/enhanced/viewer/probe_texture_upload.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::lighting {
namespace {
// Water deformation uses units 18-20; selection masks and metadata use 21-22.
constexpr unsigned kEnvironmentUnit = 23;
// The small BRDF lookup retains its original packed precision.
constexpr unsigned kEnvironmentBrdfUnit = 24;

// Shared packed format for real captures and the descriptor-safe black fallback. Returns false when
// the device cannot hold the picture.
bool upload(
    renderer::gpu::Texture& texture,
    unsigned width,
    unsigned height,
    const void* pixels,
    ProbeTextureFormat format = ProbeTextureFormat::R11G11B10
) {
    const renderer::gpu::TextureDesc desc{
        .width = static_cast<int>(width),
        .height = static_cast<int>(height),
        .format = probe_texture_storage(format),
    };

    return texture.make(
        desc,
        std::span(
            static_cast<const std::byte*>(pixels),
            renderer::gpu::picture_bytes(desc.format, desc.width, desc.height)
        )
    );
}
}  // namespace

namespace {
// Reads the environment asset at `path` whole. Throws when it is missing, over 1 GiB or short.
std::vector<std::uint8_t> read_environment_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);

    // The asset is read whole, so its size is capped at 1 GiB.
    if (!file || file.tellg() < 0 || file.tellg() > std::streamoff{1024} * 1024 * 1024) {
        throw std::runtime_error("invalid environment file size");
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(file.tellg()));

    file.seekg(0);

    // A short read is a bad asset.
    if (!file.read(
            reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
        )) {
        throw std::runtime_error("cannot read environment file");
    }

    return bytes;
}

// Throws unless `asset` was lit with the GI bake `gi` (whose payload hash is `loaded_gi_hash`, or
// is worked out from `directory`) and fits the device.
void check_asset(
    const EnvironmentAsset& asset,
    const ProbeGrid& gi,
    std::optional<std::uint64_t> loaded_gi_hash,
    const std::filesystem::path& directory
) {
    // Captures are only valid for the GI bake they were lit with.
    if (asset.level != gi.level || asset.scene_hash != gi.scene_hash
        || asset.settings_hash != gi.settings_hash
        || asset.gi_hash != (loaded_gi_hash ? *loaded_gi_hash : environment_gi_hash(directory))) {
        throw std::runtime_error(
            "environment capture differs from active GI bake; rebake reflections"
        );
    }

    const int limit = renderer::gpu::limits().texture_side;

    // The atlas must fit the device's largest texture.
    if (asset.width() > static_cast<unsigned>(limit)
        || asset.brdf_row() > static_cast<unsigned>(limit)) {
        throw std::runtime_error("environment atlas exceeds device dimensions");
    }
}
}  // namespace

void EnvironmentLighting::load(
    const std::filesystem::path& directory,
    const ProbeGrid& gi,
    std::optional<std::uint64_t> loaded_gi_hash
) {
    release();
    const auto path = directory / "environment.orpe";

    // A level without a reflection bake keeps the fallback.
    if (!std::filesystem::is_regular_file(path)) {
        return;
    }

    // A bad asset is logged and the level runs without reflections.
    try {
        const auto bytes = read_environment_file(path);
        auto asset = decode_gpu_environment(bytes);

        check_asset(asset, gi, loaded_gi_hash, directory);

        // A failed upload leaves no usable atlas.
        if (!upload(
                m_texture,
                asset.width(),
                asset.brdf_row(),
                asset.gpu_bytes.data(),
                asset.colour_format
            )
            || !upload(
                m_brdf_texture, kEnvironmentBrdfSize, kEnvironmentBrdfSize, asset.brdf.data()
            )) {
            throw std::runtime_error("environment atlas upload failed");
        }

        adopt(asset);
    } catch (const vk::RecordingFailure&) {
        throw;
    } catch (const std::exception& error) {
        release();
        log::warn("baked environment reflections unavailable: {}", error.what());
    }
}

void EnvironmentLighting::bind(
    const renderer::Shader& shader, bool enabled, const renderer::Camera* camera
) const {
    const auto count = shader.uniform("environment_count");

    // Programs without an environment material need no reflection descriptors.
    if (count < 0) {
        return;  // Programs without an environment material need no reflection descriptors.
    }

    // Without a bake, a black texel stands in so the descriptors stay valid.
    if (m_texture.id() == 0 && m_fallback.id() == 0) {
        const unsigned black = 0;

        upload(m_fallback, 1, 1, &black);
    }

    m_selection.bind(shader, enabled ? camera : nullptr);
    shader
        .set(count, enabled ? static_cast<int>(m_metadata.size() / kEnvironmentMetadataStride) : 0);
    shader.set("environment_map", kEnvironmentUnit);
    shader.set("environment_brdf", kEnvironmentBrdfUnit);
    shader.set("environment_resolution", static_cast<int>(m_resolution));
    shader.set("environment_alignment", static_cast<int>(m_alignment));

    shader.set("environment_columns", static_cast<int>(m_columns));

    renderer::gpu::use_texture(kEnvironmentUnit, m_texture.id() != 0 ? m_texture : m_fallback);
    renderer::gpu::use_texture(
        kEnvironmentBrdfUnit, m_brdf_texture.id() != 0 ? m_brdf_texture : m_fallback
    );
}

void EnvironmentLighting::draw_debug(
    const renderer::FrameInput& input, renderer::RenderState& state, bool shown
) {
    // The overlay is drawn only when asked for.
    if (!shown) {
        return;
    }

    std::string error;

    // A failing overlay is turned off for the session after one warning.
    if (!m_debug_failed
        && (!m_debug.draw(input, state, error) || !draw_previews(input, state, error))) {
        log::warn("environment probe overlay disabled: {}", error);
        m_debug_failed = true;
    }
}

bool EnvironmentLighting::draw_previews(
    const renderer::FrameInput& input, renderer::RenderState& state, std::string& error
) {
    // Previews need enhanced rendering and a loaded atlas.
    if (!renderer::enhanced_rendering_available() || m_texture.id() == 0 || m_metadata.empty()) {
        return true;
    }

    // The preview shader is built on first use; the previews fail if it does not build.
    if (!m_preview_shader.id() && !build_previews(error)) {
        return false;
    }

    renderer::gpu::use_inputs(m_preview_inputs.id());
    m_preview_shader.use();
    bind(m_preview_shader, true);
    const auto matrix = renderer::multiply(input.camera.projection, input.camera.view);

    m_preview_shader.set("view_projection", matrix);
    m_preview_shader.set(
        "preview_camera",
        input.camera.position[0],
        input.camera.position[1],
        input.camera.position[2]
    );
    // Diagnostic spheres never hide scene geometry or later markers. Latitude/longitude triangles
    // wind inward, matching the diffuse probe sphere renderer.
    renderer::gpu::set_draw_state(
        {.depth = renderer::gpu::Compare::GreaterEqual, .cull = renderer::gpu::Cull::Front}
    );
    constexpr unsigned kVerticesPerSphere = 24 * 16 * 6;
    const auto count = static_cast<unsigned>(m_preview_captures.size());

    const renderer::RasterBuffer geometry[]{
        {m_preview_buffer.id(), count * sizeof(m_preview_captures[0])}
    };
    renderer::raster_pass(
        "environment probe spheres",
        state.target,
        {geometry, {}, renderer::ColourAttachments::ColourDepthRead, true},
        [&] {
            renderer::gpu::draw_vertices(
                renderer::gpu::Topology::Triangles, 0, kVerticesPerSphere, count
            );
        }
    );
    ++state.stats.draw_calls;
    state.stats.triangles += std::uint64_t{count} * (kVerticesPerSphere / 3);

    return true;
}

void EnvironmentLighting::adopt(const EnvironmentAsset& asset) {
    m_resolution = asset.resolution;
    m_alignment = probe_texture_block(asset.colour_format);
    m_columns = asset.columns();
    m_debug.set_vertices(environment_probe_debug_vertices(asset.probes, asset.influences));

    m_metadata = environment_metadata(asset.probes, asset.influences);
    m_preview_captures.reserve(asset.probes.size());

    // One preview sphere per capture, at its position.
    for (unsigned i = 0; i < asset.probes.size(); ++i) {
        const auto p = asset.probes[i].position;

        m_preview_captures.push_back({p[0], p[1], p[2], float(i)});
    }

    std::string selection_error;

    // Without tile culling, every capture is a candidate for every pixel.
    if (!m_selection.prepare(m_metadata, selection_error) && !selection_error.empty()) {
        log::warn("environment tile culling unavailable: {}", selection_error);
    }

    log::info(
        "environment probes: {} captures, {} GGX levels, {} bytes",
        asset.probes.size(),
        asset.levels(),
        asset.gpu_bytes.size() + asset.brdf.size() * 4
    );
}

bool EnvironmentLighting::build_previews(std::string& error) {
    const auto fragment = std::string("#version 410 core\n")
                          + std::string(shaders::environment_glsl)
                          + std::string(shaders::environment_preview_frag);

    // The preview fails if its shader does not build.
    if (!m_preview_shader.build(
            "environment capture spheres", shaders::environment_preview_vert, fragment, error
        )) {
        return false;
    }

    m_preview_buffer
        .write(renderer::gpu::bytes_of(m_preview_captures), renderer::gpu::Usage::Static);

    static constexpr std::array kFields{
        renderer::gpu::VertexField{0, renderer::gpu::VertexFormat::Float4, 0}
    };
    const renderer::gpu::VertexStream stream{
        .buffer = m_preview_buffer.id(),
        .layout = {kFields, sizeof(m_preview_captures[0])},
        .per_instance = true
    };

    m_preview_inputs.make({&stream, 1});

    return true;
}

void EnvironmentLighting::release() {
    m_selection.release();
    m_debug.release();
    m_preview_shader.release();

    // Release the preview geometry.
    m_preview_inputs.release();
    m_preview_buffer.release();
    m_preview_captures.clear();
    m_debug_failed = false;

    m_texture.release();
    m_fallback.release();
    m_brdf_texture.release();
    m_metadata.clear();
}
}  // namespace openrac::lighting
