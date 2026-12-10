// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reflection validation and a single packed HDR texture upload; no runtime filtering.

#include "enhanced/viewer/environment_lighting.h"

#include <fstream>
#include <stdexcept>

#include "common/log.h"
#include "enhanced/viewer/environment_overlay.h"
#include "enhanced/viewer/probe_texture_upload.h"
#include "enhanced_viewer_shaders.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::lighting {
using namespace gl;

namespace {
// Water deformation uses units 18-20; selection masks and metadata use 21-22.
constexpr unsigned kEnvironmentUnit = 23;
// The small BRDF lookup retains its original packed precision.
constexpr unsigned kEnvironmentBrdfUnit = 24;

// Shared packed format for real captures and the descriptor-safe black fallback.
void upload(
    unsigned texture,
    unsigned width,
    unsigned height,
    const void* pixels,
    ProbeTextureFormat format = ProbeTextureFormat::R11G11B10
) {
    glActiveTexture(GL_TEXTURE0 + kEnvironmentUnit);
    glBindTexture(GL_TEXTURE_2D, texture);

    // Compressed formats upload their blocks as they are; R11G11B10 uploads as plain texels.
    if (format != ProbeTextureFormat::R11G11B10) {
        glCompressedTexImage2D(
            GL_TEXTURE_2D,
            0,
            probe_texture_internal(format),
            static_cast<GLsizei>(width),
            static_cast<GLsizei>(height),
            0,
            static_cast<GLsizei>(probe_texture_bytes(format, width, height)),
            pixels
        );
    } else {
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            GL_R11F_G11F_B10F,
            static_cast<GLsizei>(width),
            static_cast<GLsizei>(height),
            0,
            GL_RGB,
            GL_UNSIGNED_INT_10F_11F_11F_REV,
            pixels
        );
    }

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glActiveTexture(GL_TEXTURE0);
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

    GLint limit = 0;

    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &limit);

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
        glGenTextures(1, &m_texture);
        upload(
            m_texture, asset.width(), asset.brdf_row(), asset.gpu_bytes.data(), asset.colour_format
        );
        glGenTextures(1, &m_brdf_texture);
        upload(m_brdf_texture, kEnvironmentBrdfSize, kEnvironmentBrdfSize, asset.brdf.data());

        // A failed upload leaves no usable atlas.
        if (glGetError() != GL_NO_ERROR) {
            throw std::runtime_error("environment atlas upload failed");
        }

        adopt(asset);
#if defined(OPENRAC_VULKAN)
    } catch (const vkgl::RecordingFailure&) {
        throw;
#endif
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
    if (!m_texture && !m_fallback) {
        const unsigned black = 0;

        glGenTextures(1, &m_fallback);
        upload(m_fallback, 1, 1, &black);
    }

    m_selection.bind(shader, enabled ? camera : nullptr);
    glUniform1i(
        count, enabled ? static_cast<int>(m_metadata.size() / kEnvironmentMetadataStride) : 0
    );
    glUniform1i(shader.uniform("environment_map"), kEnvironmentUnit);
    glUniform1i(shader.uniform("environment_brdf"), kEnvironmentBrdfUnit);
    glUniform1i(shader.uniform("environment_resolution"), static_cast<int>(m_resolution));
    glUniform1i(shader.uniform("environment_alignment"), static_cast<int>(m_alignment));

    glUniform1i(shader.uniform("environment_columns"), static_cast<int>(m_columns));

    glActiveTexture(GL_TEXTURE0 + kEnvironmentUnit);
    glBindTexture(GL_TEXTURE_2D, m_texture ? m_texture : m_fallback);
    glActiveTexture(GL_TEXTURE0 + kEnvironmentBrdfUnit);
    glBindTexture(GL_TEXTURE_2D, m_brdf_texture ? m_brdf_texture : m_fallback);
    glActiveTexture(GL_TEXTURE0);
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
    if (!enhanced_rendering_available() || !m_texture || m_metadata.empty()) {
        return true;
    }

    // The preview shader is built on first use; the previews fail if it does not build.
    if (!m_preview_shader.id() && !build_previews(error)) {
        return false;
    }

    glBindVertexArray(m_preview_vao);
    m_preview_shader.use();
    bind(m_preview_shader, true);
    const auto matrix = renderer::multiply(input.camera.projection, input.camera.view);

    glUniformMatrix4fv(m_preview_shader.uniform("view_projection"), 1, GL_FALSE, matrix.data());
    glUniform3f(
        m_preview_shader.uniform("preview_camera"),
        input.camera.position[0],
        input.camera.position[1],
        input.camera.position[2]
    );
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glDepthMask(GL_FALSE);  // Diagnostic spheres never hide scene geometry or later markers.
    glDisable(GL_BLEND);
    // Latitude/longitude triangles wind inward, matching the diffuse probe sphere renderer.
    glEnable(GL_CULL_FACE);
    glFrontFace(GL_CCW);
    glCullFace(GL_FRONT);
    constexpr unsigned kVerticesPerSphere = 24 * 16 * 6;
    const auto count = static_cast<unsigned>(m_preview_captures.size());

    const renderer::RasterBuffer geometry[]{
        {m_preview_buffer, count * sizeof(m_preview_captures[0])}
    };
    renderer::raster_pass(
        "environment probe spheres",
        state.target,
        {geometry, {}, renderer::ColourAttachments::ColourDepthRead, true},
        [&] {
            glDrawArraysInstanced(GL_TRIANGLES, 0, kVerticesPerSphere, static_cast<GLsizei>(count));
        }
    );
    ++state.stats.draw_calls;
    state.stats.triangles += std::uint64_t{count} * (kVerticesPerSphere / 3);
    glDepthMask(GL_TRUE);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(0);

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

    glGenVertexArrays(1, &m_preview_vao);
    glBindVertexArray(m_preview_vao);
    glGenBuffers(1, &m_preview_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, m_preview_buffer);
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(m_preview_captures.size() * sizeof(m_preview_captures[0])),
        m_preview_captures.data(),
        GL_STATIC_DRAW
    );
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(m_preview_captures[0]), nullptr);
    glVertexAttribDivisor(0, 1);

    return true;
}

void EnvironmentLighting::release() {
    m_selection.release();
    m_debug.release();
    m_preview_shader.release();

    // Release the preview geometry.
    if (m_preview_vao) {
        glDeleteVertexArrays(1, &m_preview_vao);
        m_preview_vao = 0;
    }

    // Release the preview instances.
    if (m_preview_buffer) {
        glDeleteBuffers(1, &m_preview_buffer);
        m_preview_buffer = 0;
    }

    m_preview_captures.clear();
    m_debug_failed = false;

    // Release the atlas.
    if (m_texture) {
        glDeleteTextures(1, &m_texture);
    }

    // Release the black stand-in.
    if (m_fallback) {
        glDeleteTextures(1, &m_fallback);
    }

    // Release the BRDF table.
    if (m_brdf_texture) {
        glDeleteTextures(1, &m_brdf_texture);
        m_brdf_texture = 0;
    }

    m_texture = m_fallback = 0;
    m_metadata.clear();
}
}  // namespace openrac::lighting
