// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Implements renderer.h's opaque batching and ordered world-colour callbacks with per-node frame
// flags.
#include <algorithm>
#include <optional>

#include "common/breadcrumbs.h"
#include "common/stats.h"
#include "polaris/core/frame/colour_graph.h"
#include "polaris/core/frame/surface_chain.h"
#include "polaris/core/renderer.h"

namespace openrac::renderer {
namespace {
constexpr unsigned kOpaquePhases = 2;

// The early lighting's buffers `bucket` reads as it draws; none for what is no surface.
std::span<const unsigned> early_reads(
    BucketRenderer& bucket, const FrameInput& input, const RenderState& state
) {
    const SurfaceRenderer* surface = bucket.surface();

    return surface != nullptr ? surface->opaque_colour_buffers(input, state)
                              : std::span<const unsigned>{};
}
}  // namespace

bool batches_opaque(BucketRenderer& bucket) {
    return bucket.enabled && bucket.surface() != nullptr
           && bucket.surface()->batches_opaque_colour();
}

// ---- Opaque batches ----

std::size_t Renderer::opaque_colour_end(std::size_t first) const {
    std::size_t end = first;

    // A final layer contributes opaque geometry before its own blended passes resume.
    for (; end < m_renderers.size(); ++end) {
        const auto& next = m_renderers[end];

        // Disabled layers contribute neither geometry nor a blend boundary.
        if (!next->enabled) {
            continue;
        }

        // Non-batched work must remain between the surrounding opaque batches.
        if (!batches_opaque(*next)) {
            break;
        }

        // Include this layer, then retain its original translucent/effect ordering.
        if (next->surface()->opaque_colour_barrier()) {
            ++end;
            break;
        }
    }

    return end;
}

std::span<const unsigned> Renderer::opaque_colour_buffers(
    std::size_t first, std::size_t end, const FrameInput& input, const RenderState& state
) {
    auto& buffers = m_opaque_colour_buffers;

    buffers.clear();

    // Sharing a cache across layers adds one dependency per allocation, not one per draw.
    for (std::size_t n = first; n < end; ++n) {
        const auto& next = m_renderers[n];

        // Disabled layers do not require a lighting provider.
        if (!next->enabled) {
            continue;
        }

        const auto reads = early_reads(*next, input, state);

        // Unknown providers must execute after the shared plan rather than guess their inputs.
        if (reads.empty()) {
            return {};
        }

        buffers.insert(buffers.end(), reads.begin(), reads.end());
    }

    std::sort(buffers.begin(), buffers.end());
    buffers.erase(std::unique(buffers.begin(), buffers.end()), buffers.end());

    return buffers;
}

void Renderer::draw_opaque_colour(
    std::size_t first,
    std::size_t end,
    const FrameInput& input,
    RenderState& state,
    std::optional<unsigned> only_phase
) {
    crash::breadcrumb("world opaque colour");
    // Static solids precede alpha-capable geometry across this contiguous batch.

    // Phase order preserves solid-before-cutout batching across participating layers.
    for (unsigned phase = only_phase.value_or(0);
         phase < (only_phase ? *only_phase + 1 : kOpaquePhases);
         ++phase) {
        // Each layer contributes only its geometry for the current phase.
        for (std::size_t n = first; n < end; ++n) {
            const auto& next = m_renderers[n];

            // Disabled layers must not regain geometry through batch recording.
            if (batches_opaque(*next)) {
                next->surface()->render_opaque_colour(phase, input, state);
            }
        }
    }
}

namespace {

// Whether `bucket` takes part in the opaque batch and prepares its own colour.
bool own_colour(const std::unique_ptr<BucketRenderer>& bucket) {
    return batches_opaque(*bucket) && bucket->surface()->prepares_own_opaque_colour();
}

}  // namespace

Result<void> Renderer::record_opaque_range(
    const OpaqueRecording& recording,
    std::size_t begin,
    std::size_t stop,
    std::optional<unsigned> phase
) {
    // An empty range records nothing.
    if (begin == stop) {
        return {};
    }

    const bool shared = collecting_surface_chain();
    const FrameInput& input = recording.input;
    RenderState& state = recording.state;

    return colour_pass(
        "world opaque colour",
        state.target,
        [this, begin, stop, &input, &state, shared, phase] {
            std::optional<stats::Scope> timing;

            // Inside a shared chain the chain times the work; alone, the pass times itself.
            if (!shared) {
                timing.emplace("world opaque colour", stats::kGpu);
            }
            draw_opaque_colour(begin, stop, input, state, phase);
        },
        ColourAttachments::ColourDepth,
        {recording.buffers, {}, ColourRecording::Ordered}
    );
}

Result<void> Renderer::record_opaque_phase(
    const OpaqueRecording& recording, std::size_t first, std::size_t end, unsigned phase
) {
    std::size_t begin = first;

    // Each layer that prepares its own colour splits the round around it.
    for (std::size_t n = first; n < end; ++n) {
        const auto& bucket = m_renderers[n];

        // Layers without their own colour stay in the range being gathered.
        if (!own_colour(bucket)) {
            continue;
        }

        // The range before this layer is recorded first; a failure stops the batch.
        if (const auto recorded = record_opaque_range(recording, begin, n, phase); !recorded) {
            return recorded;
        }

        const auto prepared = run_surface_setup([&] {
            bucket->surface()->render_opaque_colour(phase, recording.input, recording.state);
        });

        // A failed preparation stops the batch with its error.
        if (!prepared) {
            return prepared;
        }

        begin = n + 1;
    }

    // The range after the last such layer closes the round.
    return record_opaque_range(recording, begin, end, phase);
}

Result<void> Renderer::record_opaque_colour(
    std::size_t first,
    std::size_t end,
    const FrameInput& input,
    RenderState& state,
    std::span<const unsigned> buffers
) {
    const OpaqueRecording recording{input, state, buffers};
    const auto batch = std::span(m_renderers).subspan(first, end - first);

    // With no layer preparing its own colour, the batch records as one range.
    if (std::ranges::none_of(batch, own_colour)) {
        return record_opaque_range(recording, first, end, std::nullopt);
    }

    // A prepared layer needs the preceding depth and lighting work. Split each round at
    // that layer, preserving the order of all solid draws before any cutout draws.
    for (unsigned phase = 0; phase < kOpaquePhases; ++phase) {
        // A failure stops the batch.
        if (const auto recorded = record_opaque_phase(recording, first, end, phase); !recorded) {
            return recorded;
        }
    }

    return {};
}

// ---- Ordered world colour ----

bool Renderer::can_prepare_world_tail(
    std::size_t first, std::size_t hud, const FrameInput& input
) const {
    // Unknown temporal callbacks retain their synchronous boundaries.
    if (first >= hud || hud >= m_renderers.size() || !input.passes.world_resolve.joins_colour
        || !input.passes.world_resolve.record) {
        return false;
    }

    // Disabled particle buckets still carry the opaque copy.
    for (std::size_t n = first; n < hud; ++n) {
        const auto& next = m_renderers[n];
        const auto bucket = next->bucket();

        // UI and external providers cannot be deferred into a world/temporal section.
        if (bucket < Bucket::Terrain || bucket > Bucket::Particles
            || (next->enabled && !next->prepares_colour_chain())) {
            return false;
        }
    }

    return true;
}

bool Renderer::capture_particle_background(
    const FrameInput& input, RenderState& state, bool enabled
) {
    const OpaqueCopy& copy = input.passes.opaque_copy;

    // Without the pass there is no background to capture.
    if (!copy.run) {
        return false;
    }

    copy.run(state.target);
    state.pre_particle_colour_texture = enabled ? copy.texture : 0;

    return true;
}

Result<RenderTarget> Renderer::record_world_tail(std::size_t first, FrameWalk& walk) {
    const std::size_t hud = walk.plan.hud;
    const FrameInput& input = walk.input;
    RenderState& state = walk.state;
    bool particles_started = false;

    // The enclosing scope retains frame state and every provider until temporal recording finishes.
    for (std::size_t n = first; n < hud; ++n) {
        const auto& next = m_renderers[n];

        // Snapshot opaque colour before the first particle bucket, even when that bucket is
        // disabled.
        if (!particles_started && next->bucket() == Bucket::Particles) {
            particles_started = capture_particle_background(input, state, next->enabled);
        }

        // Enabled world layers preserve their opaque and blended ordering before effects.
        if (next->bucket() <= Bucket::Mobys) {
            const std::size_t end = std::min(world_colour_end(n), hud);
            const auto recorded = record_world_colour(n, end, input, state, walk.opaque_prepared);

            // Invalid inputs reject all pending work before recording starts.
            if (!recorded) {
                return unexpected(recorded.error());
            }

            n = end - 1;
            continue;
        }

        // Effect preparation owns its draw metadata through the enclosing synchronous scope.
        if (next->enabled) {
            const auto recorded = record_bucket_colour(n, input, state, false);

            // The colour from before the particles is only valid for the particle pass.
            if (next->bucket() == Bucket::Particles) {
                state.pre_particle_colour_texture = 0;
            }

            // A failed effect declaration cannot publish an incomplete reconstructed image.
            if (!recorded) {
                return unexpected(recorded.error());
            }
        }
    }

    crash::breadcrumb("temporal resolve");

    // World colour can borrow prepass depth in state. Temporal reads the final attachment,
    // including any later draws that wrote world depth.
    return input.passes.world_resolve.record(walk.target);
}

std::size_t Renderer::world_colour_end(std::size_t first) const {
    std::size_t end = first;

    // World-only sequences stop before every external hook or unknown renderer.
    for (; end < m_renderers.size(); ++end) {
        const auto& next = m_renderers[end];
        const auto bucket = next->bucket();

        // Even disabled UI/particle buckets may carry frame callbacks.
        if (bucket < Bucket::Terrain || bucket > Bucket::Mobys) {
            break;
        }

        // Unknown enabled renderers retain immediate recording at their original position.
        if (next->enabled && !next->prepares_colour_chain()) {
            break;
        }
    }

    return end;
}

Result<void> Renderer::record_world_colour(
    std::size_t first,
    std::size_t end,
    const FrameInput& input,
    RenderState& state,
    std::span<std::uint8_t> opaque_prepared
) {
    // Batch boundaries preserve every layer's original opaque-before-blended ordering.
    for (std::size_t n = first; n < end; ++n) {
        const auto& next = m_renderers[n];

        // Disabled layers contribute neither colour nor material dependencies.
        if (!next->enabled) {
            continue;
        }

        // Later opaque rounds stay after any preceding layer's blended work.
        if (!opaque_prepared[n] && state.reuse_prepass_depth && batches_opaque(*next)) {
            const std::size_t batch_end = std::min(opaque_colour_end(n), end);
            const auto buffers = opaque_colour_buffers(n, batch_end, input, state);
            const auto recorded = record_opaque_colour(n, batch_end, input, state, buffers);

            // A failed declaration must reject the whole sequence before execution.
            if (!recorded) {
                return unexpected(recorded.error());
            }

            std::fill(opaque_prepared.begin() + n, opaque_prepared.begin() + batch_end, true);
        }

        const auto recorded = record_bucket_colour(n, input, state, opaque_prepared[n]);

        // Never skip a rejected layer and publish an incomplete world image.
        if (!recorded) {
            return unexpected(recorded.error());
        }
    }

    return {};
}

Result<void> Renderer::record_bucket_colour(
    std::size_t index, const FrameInput& input, RenderState& state, bool opaque_batched
) {
    state.opaque_colour_batched = opaque_batched;
    return m_renderers[index]->record_colour(input, state);
}

Result<void> BucketRenderer::record_colour(const FrameInput& input, RenderState& state) {
    const auto buffers = early_reads(*this, input, state);
    const bool opaque_batched = state.opaque_colour_batched;

    // The enclosing frame owns the bucket and state until this render-thread scope completes.
    return colour_pass(
        name(),
        state.target,
        [this, &input, &state, opaque_batched] {
            state.opaque_colour_batched = opaque_batched;
            crash::breadcrumb(name());
            render(input, state);
        },
        ColourAttachments::ColourDepth,
        {buffers, {}, ColourRecording::Ordered}
    );
}
}  // namespace openrac::renderer
