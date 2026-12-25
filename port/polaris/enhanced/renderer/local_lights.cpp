// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Light authoring snapshots are copied before GPU upload; complete masks have no overflow path.

#include "polaris/enhanced/renderer/local_lights.h"

#include <algorithm>
#include <cmath>

#include "common/log.h"
#include "common/stats.h"
#include "enhanced_viewer_shaders.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/enhanced/renderer/compute_graph.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"

namespace openrac::enhanced {
namespace {
// Texture units 28/29 are independent of water's transmission and material texture units.
constexpr unsigned kLightPlace = 28;
constexpr unsigned kMaskPlace = 29;
constexpr auto kLightFormat = renderer::gpu::Format::Rgba32Float;
constexpr auto kMaskFormat = renderer::gpu::Format::R32Whole;
constexpr std::size_t kAuthorLimit = 4096;
// Counts below this avoid compute overhead; GPU fixtures measure both paths independently.
constexpr unsigned kMinimumTiledLights = 9;
}  // namespace

Result<void> LocalLights::set_lights(std::span<const LocalLight> lights) {
    // The light table holds at most 4096 authored lights.
    if (lights.size() > kAuthorLimit) {
        return unexpected(Error{"at most 4096 authored local lights are supported"});
    }

    // Check every light before any is taken.
    for (const auto& light : lights) {
        float axis = 0;

        // Per channel.
        for (unsigned i = 0; i < 3; ++i) {
            // Positions, colours and directions must be finite; colours not negative.
            if (!std::isfinite(light.position[i]) || !std::isfinite(light.colour[i])
                || light.colour[i] < 0 || !std::isfinite(light.direction[i])
                || !std::isfinite(light.colour[i] * light.intensity)) {
                return unexpected(
                    Error{"local light position, colour and direction must be finite; colour must "
                          "be nonnegative"}
                );
            }

            axis += light.direction[i] * light.direction[i];
        }

        // Range must be positive and intensity not negative.
        if (!std::isfinite(light.range) || light.range <= 0 || !std::isfinite(light.intensity)
            || light.intensity < 0) {
            return unexpected(
                Error{"local light range must be positive and intensity nonnegative"}
            );
        }

        // A spot light needs a direction and cone angles between 0 and pi/2.
        if (light.spot
            && (!std::isfinite(axis) || axis < 1e-12f || !std::isfinite(light.inner_angle)
                || !std::isfinite(light.outer_angle) || light.inner_angle < 0
                || light.outer_angle < light.inner_angle || light.outer_angle >= 1.5707963f)) {
            return unexpected(
                Error{"spot light needs a nonzero direction and 0 <= inner <= outer < pi/2 radians"}
            );
        }
    }

    const std::lock_guard lock(m_mutex);

    // Authored and attached lights share one table.
    if (lights.size() + m_attached.size() > kAuthorLimit) {
        return unexpected(Error{"combined authored and attached light count exceeds 4096"});
    }

    m_pending.assign(lights.begin(), lights.end());
    ++m_revision;

    return {};
}

void LocalLights::ensure_buffers() const {
    // The buffers are made once.
    if (m_light_table.buffer() != 0) {
        return;
    }

    // Each starts with one empty record.
    const Record empty{};

    m_light_table.write(renderer::gpu::bytes_of(empty), kLightFormat, renderer::gpu::Usage::Stream);
    m_masks.write(renderer::gpu::bytes_of(empty), kMaskFormat, renderer::gpu::Usage::Stream);
}

// Only spot directions need normalization; points retain a zero type and backlight.
LocalLights::Record LocalLights::pack_light(const LocalLight& light) {
    Record record{};

    // Position, and colour scaled by intensity.
    for (unsigned a = 0; a < 3; ++a) {
        record[0][a] = light.position[a];
        record[1][a] = light.colour[a] * light.intensity;
    }

    record[0][3] = light.range;

    // A spot light stores its unit direction and cone.
    if (light.spot) {
        float length = 0;

        // Squared length of the direction.
        for (const float x : light.direction) {
            length += x * x;
        }

        // Normalise the direction.
        for (unsigned a = 0; a < 3; ++a) {
            record[2][a] = light.direction[a] / std::sqrt(length);
        }

        record[2][3] = std::cos(light.outer_angle);
        record[3][0] = std::cos(light.inner_angle);
        record[3][1] = 1;
    }

    return record;
}

// Freeze one authoring snapshot per game frame; unchanged authored records stay resident.
// Attachment snapshots are already validated by the profile parser and transform resolver.
Result<void> LocalLights::set_attached_lights(std::span<const LocalLight> lights) {
    const std::lock_guard lock(m_mutex);

    // Authored and attached lights share one table.
    if (lights.size() + m_pending.size() > kAuthorLimit) {
        return unexpected(Error{"combined authored and attached light count exceeds 4096"});
    }

    // Unchanged attached lights need no upload.
    if (std::equal(lights.begin(), lights.end(), m_attached.begin(), m_attached.end())) {
        return {};
    }

    m_attached.assign(lights.begin(), lights.end());
    ++m_revision;

    return {};
}

// The mutex protects snapshots only; GPU work stays on the render thread.
bool LocalLights::capture_edits(bool new_frame, std::vector<LocalLight>& pending) {
    // Edits are taken once per frame.
    if (!new_frame) {
        return false;
    }

    const std::lock_guard lock(m_mutex);

    // Nothing changed since the last upload.
    if (m_uploaded_revision == m_revision) {
        return false;
    }

    pending = m_pending;
    pending.insert(pending.end(), m_attached.begin(), m_attached.end());
    m_uploaded_revision = m_revision;

    return true;
}

// Apply the captured lights and the current native bank once per frame.
void LocalLights::prepare(
    std::uint64_t frame,
    const std::array<float, 64>& game,
    bool enabled,
    std::span<const renderer::PointEmitter> emitters
) {
    // Local lights need enhanced rendering.
    if (!renderer::enhanced_rendering_available()) {
        return;
    }

    const bool new_frame = frame != m_frame || m_enabled != enabled;

    const bool emitters_changed =
        !std::equal(emitters.begin(), emitters.end(), m_emitters.begin(), m_emitters.end());

    // Nothing to do when nothing changed since the last frame.
    if (!new_frame && game == m_game && !emitters_changed) {
        return;
    }

    m_game = game;
    m_frame = frame;
    m_enabled = enabled;
    m_ready = false;
    ensure_buffers();

    // With local lights off, none are drawn.
    if (!enabled) {
        m_count = 0;
        return;
    }

    std::vector<LocalLight> pending;
    const bool edited = capture_edits(new_frame, pending);

    // Keep the new emitters.
    if (emitters_changed) {
        m_emitters.assign(emitters.begin(), emitters.end());
    }

    upload_records(game, pending, edited, emitters_changed);
    m_count = unsigned(m_records.size());
    stats::gauge("local lights", double(m_count));
}

std::array<LocalLights::Record, 8> LocalLights::game_records(const std::array<float, 64>& game) {
    std::array<Record, 8> original{};

    // The game's eight lights come first, each two vec4s with colour and position swapped.
    for (std::size_t i = 0; i < 8; ++i) {
        std::copy_n(game.data() + i * 8 + 4, 4, original[i][0].data());
        std::copy_n(game.data() + i * 8, 4, original[i][1].data());
    }

    return original;
}

void LocalLights::pack_emitters(std::size_t offset, std::size_t count) {
    // Pack each emitter as a light.
    for (std::size_t i = 0; i < count; ++i) {
        const auto& emitter = m_emitters[i];

        m_records[offset + i] = pack_light(
            {.position = emitter.position, .colour = emitter.radiance, .range = emitter.range}
        );
    }
}

void LocalLights::upload_records(
    const std::array<float, 64>& game,
    std::span<const LocalLight> authored,
    bool authored_changed,
    bool emitters_changed
) {
    const auto original = game_records(game);

    // The authored count changes only when the authored set did.
    if (authored_changed) {
        m_authored_count = authored.size();
    }

    const auto emitter_count = std::min(m_emitters.size(), kAuthorLimit - m_authored_count);
    const auto emitter_offset = original.size() + m_authored_count;
    const auto count = emitter_offset + emitter_count;
    const bool replace = authored_changed || count != m_records.size();

    const bool game_changed =
        replace || !std::equal(original.begin(), original.end(), m_records.begin());
    m_records.resize(count);

    // The game's lights go into the first records.
    if (game_changed) {
        std::copy(original.begin(), original.end(), m_records.begin());
    }

    // Then the authored lights.
    for (std::size_t i = 0; i < authored.size(); ++i) {
        m_records[original.size() + i] = pack_light(authored[i]);
    }

    // Then the emitters, when they changed or the table is new.
    if (replace || emitters_changed) {
        pack_emitters(emitter_offset, emitter_count);
    }

    // A new table size uploads every record.
    if (replace) {
        m_light_table
            .write(renderer::gpu::bytes_of(m_records), kLightFormat, renderer::gpu::Usage::Stream);
        return;
    }

    // Moving lights update their own records and leave the authored lights resident.
    if (game_changed) {
        m_light_table.update(0, renderer::gpu::bytes_of(original));
    }

    // Otherwise only changed emitters are written.
    if (emitters_changed && emitter_count != 0) {
        m_light_table.update(
            emitter_offset * sizeof(Record),
            renderer::gpu::bytes_of(std::span(m_records).subspan(emitter_offset, emitter_count))
        );
    }
}

// Device limits and shader failures leave the complete all-light table usable.
bool LocalLights::prepare_culling(int width, int height) {
    std::string error;

    // The culling shader is built once; a failure falls back to drawing every light.
    if (!m_cull.id()
        && !m_cull.build_compute(
            "Forward+ light culling", lighting::shaders::local_lights_comp, error
        )) {
        log::warn("Forward+ culling unavailable, using all local lights: {}", error);
        m_failed = true;
        return false;
    }

    const auto x = unsigned((width + 15) / 16);
    const auto y = unsigned((height + 15) / 16);
    const auto words = std::size_t(x) * y * ((m_count + 31) / 32) * 2;

    // The masks must fit the device's texture buffer.
    if (words > renderer::gpu::limits().buffer_texels) {
        return false;
    }

    // The mask buffer is sized again only when the tile count changes.
    if (words != m_mask_words) {
        m_masks.reserve(words * sizeof(unsigned), kMaskFormat, renderer::gpu::Usage::Stream);
        m_mask_words = words;
    }

    return true;
}

bool LocalLights::dispatch(
    unsigned depth, const renderer::Camera& camera, int width, int height, bool force_tiles
) {
    m_ready = false;

    // Tiles are culled only with enough lights, a depth buffer and a viewport.
    if (!m_enabled || (m_count < kMinimumTiledLights && !force_tiles) || reference || m_failed
        || !depth || width <= 0 || height <= 0) {
        return false;
    }

    // The culling pass must be ready.
    if (!prepare_culling(width, height)) {
        return false;
    }

    const auto x = unsigned((width + 15) / 16);
    const auto y = unsigned((height + 15) / 16);

    renderer::gpu::use_storage(11, m_masks);
    m_cull.use();
    m_clip = renderer::multiply(camera.projection, camera.view);
    m_cull.set("world_to_clip", m_clip);
    m_cull.set("scene_extent", float(width), float(height));
    m_cull.set("light_count", int(m_count));
    m_cull.set("scene_depth", 0);
    renderer::gpu::use_texture(0, depth);
    m_cull.set("lights", kLightPlace);
    renderer::gpu::use_texels(kLightPlace, m_light_table);
    const std::array<ComputeOutput, 1> outputs{
        {{m_masks.buffer(), m_mask_words * sizeof(unsigned)}}
    };
    std::string error;

    // The output is complete for opaque and transparent receivers; light-table and depth reads are captured.
    if (!run_compute_graph(
            "Forward+ light culling",
            outputs,
            [&] {
                const stats::Scope pass("Forward+ light culling", stats::kGpu);
                renderer::gpu::dispatch(x, y);
            },
            error
        )) {
        log::warn("Forward+ graph unavailable, using all local lights: {}", error);
        return false;
    }

    renderer::gpu::use_texture(0, 0);
    m_width = width;
    m_height = height;
    m_ready = true;
    stats::gauge("local light masks bytes", double(m_mask_words * sizeof(unsigned)));

    return true;
}

void LocalLights::bind(
    const renderer::Shader& shader, const renderer::Camera* camera, bool depth_matched
) const {
    // Programs without local lights need no binding.
    if (shader.uniform("forward_count") < 0) {
        return;
    }

    ensure_buffers();
    const renderer::gpu::Rect area = renderer::gpu::target_area();

    const bool tiled = m_ready && !reference && camera
                       && area == renderer::gpu::Rect{0, 0, m_width, m_height}
                       && renderer::multiply(camera->projection, camera->view) == m_clip;
    shader.set("forward_count", m_enabled ? int(m_count) : 0);
    shader.set("forward_tiled", tiled ? 1 : 0);
    const int samples = renderer::gpu::samples_of(renderer::gpu::target_framebuffer());

    // Resolved depth may omit a surface covered only by other MSAA samples.
    shader.set("forward_transparent", depth_matched && samples <= 1 ? 0 : 1);
    shader.set("forward_view", float(area.x), float(area.y), float(area.width), float(area.height));

    shader.set("forward_lights", kLightPlace);
    renderer::gpu::use_texels(kLightPlace, m_light_table);
    shader.set("forward_masks", kMaskPlace);
    renderer::gpu::use_texels(kMaskPlace, m_masks);
}

void LocalLights::release() {
    m_emitters.clear();
    m_authored_count = 0;
    m_cull.release();
    m_light_table.release();
    m_masks.release();
    m_records.clear();
    m_count = 0;
    m_mask_words = 0;
    m_ready = false;
    m_enabled = false;
    m_failed = false;
    m_frame = ~std::uint64_t{0};
    m_uploaded_revision = ~std::uint64_t{0};
    const std::lock_guard lock(m_mutex);

    m_pending.clear();
    m_attached.clear();
    ++m_revision;
}
}  // namespace openrac::enhanced
