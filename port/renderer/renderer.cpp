// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The renderer's code (renderer.h): the bucket names, the renderers added in the game's order, and
// the frame: the world's depth prepass when a pass needs it, then each bucket's renderer in turn.

#include "renderer/renderer.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <stdexcept>
#include <utility>

#include "common/breadcrumbs.h"
#include "common/log.h"
#include "common/stats.h"
#include "renderer/direct/direct.h"
#include "renderer/frame/colour_graph.h"
#include "renderer/frame/subsystems.h"
#include "renderer/frame/surface_chain.h"
#include "renderer/gl/gl.h"

namespace openrac::renderer {

using namespace openrac::gl;

const char* bucket_name(Bucket bucket) {
    // Each bucket maps to its short name.
    switch (bucket) {
        case Bucket::Sky:
            return "sky";
        case Bucket::Terrain:
            return "terrain";
        case Bucket::Ties:
            return "ties";
        case Bucket::Shrubs:
            return "shrubs";
        case Bucket::Mobys:
            return "mobys";
        case Bucket::Particles:
            return "particles";
        case Bucket::Hud:
            return "hud";
        case Bucket::Count:
            break;
    }

    return "?";
}

unsigned readable(const RenderTarget& target) {
    // A target with no resolve framebuffer is read where it was drawn.
    if (target.resolve_framebuffer == 0) {
        return target.framebuffer;
    }

    // A target that resolves itself already holds the result in its resolve framebuffer.
    if (target.resolves_itself) {
        return target.resolve_framebuffer;
    }

    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.resolve_framebuffer);
    glBlitFramebuffer(
        0,
        0,
        target.width,
        target.height,
        0,
        0,
        target.width,
        target.height,
        GL_COLOR_BUFFER_BIT,
        GL_NEAREST
    );

    return target.resolve_framebuffer;
}

Renderer::~Renderer() = default;

bool Renderer::begin_surface_prepass(RenderState& state) {
    const RenderTarget& target = state.target;
    GLint samples = 1;

    glGetIntegerv(GL_SAMPLES, &samples);
    samples = std::max(1, samples);
    std::string error;

    // The shared graph orders depth sampling before opaque rendering reattaches the image.
    const bool share_depth =
        samples == 1 && target.depth_texture != 0 && collecting_surface_chain();

    // Matching sample counts preserve the colour rounds' per-sample depth coverage.
    if ((!m_surface_prepass.id() || m_surface_prepass.width() != target.width
         || m_surface_prepass.height() != target.height || m_surface_prepass.samples() != samples
         || m_surface_prepass_shared_depth != share_depth)
        && !(
            share_depth ? m_surface_prepass.create_colour(target.width, target.height, error)
                        : m_surface_prepass
                              .create(target.width, target.height, error, samples, samples == 1)
        )) {
        log::warn("surface normals: {}", error);
        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
        return false;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, m_surface_prepass.id());
    m_surface_prepass_shared_depth = share_depth;

    // Shared depth attaches the frame's depth texture to the prepass; a single-sampled prepass with
    // its own depth hands that depth to the frame.
    if (share_depth) {
        glFramebufferTexture2D(
            GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, target.depth_texture, 0
        );
    } else if (samples == 1) {
        state.target.depth_texture = m_surface_prepass.depth_texture();
    }

    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    state.target.normal_texture = m_surface_prepass.colour_texture();

    return true;
}

void Renderer::finish_surface_prepass(const RenderTarget& target) {
    // With shared depth the prepass wrote the frame's own depth, so there is nothing to copy back.
    if (m_surface_prepass_shared_depth) {
        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
        return;
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_surface_prepass.id());
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.framebuffer);
    const auto queued = queue_surface_copy(
        m_surface_prepass.id(),
        target.framebuffer,
        {target.width, target.height},
        SurfaceCopy::DepthStencil
    );

    // A rejected shared copy must not publish an incomplete depth prepass.
    if (!queued) {
        throw std::runtime_error(queued.error().message);
    }

    // Frames outside the shared scope keep the original native copy.
    if (!*queued) {
        glBlitFramebuffer(
            0,
            0,
            target.width,
            target.height,
            0,
            0,
            target.width,
            target.height,
            GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT,
            GL_NEAREST
        );
    }

    // Resolve the normal colour independently of the existing sky and background.
    const auto normals = m_surface_prepass.resolve_target()
                             ? queue_surface_copy(
                                   m_surface_prepass.id(),
                                   m_surface_prepass.resolve_target(),
                                   {target.width, target.height},
                                   SurfaceCopy::Colour
                               )
                             : Result<bool>{false};

    // Rejected resolves cannot supply normal data to the lighting consumers.
    if (!normals) {
        throw std::runtime_error(normals.error().message);
    }

    // The reference path and implicit single-sample targets retain their existing behavior.
    if (!*normals) {
        m_surface_prepass.resolved();
    }

    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
}

bool Renderer::init(std::string& error) {
    RenderState state{m_textures, {}, {}};

    // Every renderer sets up its GL objects; the first that fails stops the init.
    for (auto& r : m_renderers) {
        // A renderer that cannot start fails the whole renderer with its error.
        if (!r->init(state, error)) {
            return false;
        }
    }

    m_initialised = true;

    return true;
}

BucketRenderer* Renderer::add(std::unique_ptr<BucketRenderer> renderer, std::string& error) {
    // A renderer added after init starts now; one added before waits for init.
    if (m_initialised) {
        RenderState state{m_textures, {}, {}};

        // A renderer that fails to start is not added.
        if (!renderer->init(state, error)) {
            return nullptr;
        }
    }

    m_renderers.push_back(std::move(renderer));

    return m_renderers.back().get();
}

bool Renderer::add_game_renderers(std::string& error) {
    return add(std::make_unique<SkyRenderer>(), error) != nullptr
           && add(std::make_unique<TfragRenderer>(), error) != nullptr
           && add(std::make_unique<TieRenderer>(), error) != nullptr
           && add(std::make_unique<ShrubRenderer>(), error) != nullptr
           && add(std::make_unique<MobyRenderer>(), error) != nullptr
           && add(std::make_unique<ParticleRenderer>(), error) != nullptr
           && add(std::make_unique<DirectRenderer>("hud", Bucket::Hud), error) != nullptr;
}

void Renderer::render(const FrameInput& input, const RenderTarget& source) {
    const RenderTarget target = source;

    // Animated texture pack replacements show the frame of the game's tick, not of the clock.
    m_textures.set_tick(input.frame);
    clear_frame(input, target);
    // The world's passes clamp depth when the frame asks (FrameInput::depth_clamp), up to the HUD.
    const bool depth_clamp = input.depth_clamp && gl::depth_clamp_available();

    // Depth clamp stays on for the world's passes and is turned off at the HUD.
    if (depth_clamp) {
        glEnable(GL_DEPTH_CLAMP);
    }

    RenderState state{m_textures, target, {}};
    FrameWalk walk{input, state, plan_frame(input), target};

    walk.plan.depth_clamp = depth_clamp;
    m_hud_reads_depth = true;
    m_hud_draws = true;

    std::array<std::uint8_t, 32> local_flags{};
    std::vector<std::uint8_t> extra_flags;

    // Up to 32 renderers keep their flags on the stack; more use a vector.
    if (m_renderers.size() <= local_flags.size()) {
        walk.opaque_prepared = std::span(local_flags).first(m_renderers.size());
    } else {
        extra_flags.resize(m_renderers.size());
        walk.opaque_prepared = extra_flags;
    }

    // Each renderer's pass in bucket order; a world recording may cover several renderers and skip
    // past them.
    for (std::size_t i = 0; i < m_renderers.size(); ++i) {
        i = render_pass(walk, i);
    }

    finish_frame(walk);
}

void Renderer::clear_frame(const FrameInput& input, const RenderTarget& target) {
    // [debug tools] The frame's target set and cleared, timed on the CPU only: on Vulkan the clear
    // is recorded with the first pass that draws.
    const stats::Scope clear("frame clear");

    crash::breadcrumb("frame clear");
    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    glViewport(0, 0, target.width, target.height);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glClearColor(
        input.clear_colour[0], input.clear_colour[1], input.clear_colour[2], input.clear_colour[3]
    );
    // Reversed depth: nothing is in front of 0, and the tests are GEQUAL.
    glClearDepth(0.0);
    glClear(
        (input.keep_colour ? 0 : GL_COLOR_BUFFER_BIT) | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT
    );
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
}

Renderer::FramePlan Renderer::plan_frame(const FrameInput& input) const {
    FramePlan plan;

    const bool enhanced_available =
        std::any_of(m_renderers.begin(), m_renderers.end(), [](const auto& r) {
            return r->enabled && r->enhanced_lighting_available();
        });

    // Drawn when the frame asks, a renderer lights with it and a program registered one.
    plan.gtao = input.gtao && enhanced_available && m_ambient_occlusion != nullptr;

    // Find whether any enabled world renderer lights with scoped or indirect AO.
    for (const auto& r : m_renderers) {
        // Only enabled world buckets (terrain to mobys) choose an AO lighting mode.
        if (!r->enabled || r->bucket() < Bucket::Terrain || r->bucket() > Bucket::Mobys) {
            continue;
        }

        const auto mode = r->ao_lighting();

        plan.scoped_ao |= mode != AoLighting::Legacy;
        plan.needs_indirect_ao |= mode == AoLighting::Indirect;
    }

    plan.early_lighting = std::any_of(m_renderers.begin(), m_renderers.end(), [&](const auto& r) {
        return r->enabled && r->needs_early_lighting(input);
    });
    // AO drawn over the world (no renderer lights with it) reads the world's own depth after it.
    plan.prepass_needed = plan.early_lighting || input.after_world_depth
                          || (plan.gtao && plan.scoped_ao && input.gtao_settings.strength > 0);

    static const bool& discard_prepass = stats::probe(
        "OPENRAC_DEPTH_REUSE_OFF",
        "Profiling reference: discard GTAO prepass depth before world colour"
    );

    plan.discard_prepass = discard_prepass;
    plan.hud = m_renderers.size();

    // Find the last world pass and the HUD's renderer.
    for (std::size_t i = 0; i < m_renderers.size(); ++i) {
        const Bucket bucket = m_renderers[i]->bucket();

        // DirectBackground has a HUD bucket but runs before the world. AO must
        // follow the last world pass, not the first pass labelled as UI.
        if (bucket >= Bucket::Terrain && bucket <= Bucket::Mobys) {
            plan.ao_before = i + 1;
        }

        // The last renderer in the HUD bucket is the HUD's (the part of the 2D path before the
        // world is drawn by one ahead of the world's).
        if (m_renderers[i]->bucket() == Bucket::Hud) {
            plan.hud = i;
        }
    }

    return plan;
}

std::size_t Renderer::render_pass(FrameWalk& walk, std::size_t i) {
    const std::size_t colour_end = run_world_colour(walk, i);

    // The colour recording covered the renderers up to colour_end, so the loop goes on after
    // them.
    if (colour_end != i) {
        // A world recorded through to its resolve counts as having its AO applied.
        if (walk.resolved_world) {
            walk.ao_applied = true;
        }

        return colour_end - 1;
    }

    batch_opaque_colour(walk, i);
    walk.state.opaque_colour_batched = walk.opaque_prepared[i];
    apply_world_ao(walk, i);
    start_particles(walk, i);

    // The HUD's boundary: the world resolved, the HUD prepared and the frame's hook run.
    if (i == walk.plan.hud) {
        enter_hud(walk, i);
    }

    draw_renderer(walk, i);

    return i;
}

std::size_t Renderer::run_world_colour(FrameWalk& walk, std::size_t i) {
    const FramePlan& plan = walk.plan;
    const auto bucket = m_renderers[i]->bucket();

    const bool world_bucket =
        m_renderers[i]->enabled && bucket >= Bucket::Terrain && bucket <= Bucket::Mobys;
    const bool colour_chain = world_bucket && surface_chain_enabled() && colour_graph_enabled()
                              && (plan.scoped_ao || !plan.gtao)
                              && m_renderers[i]->prepares_colour_chain();
    const bool needs_prepass = plan.prepass_needed && !walk.prepass_done && world_bucket;
    std::size_t colour_end = i;

    // The first enabled world pass runs the depth prepass once, before any world colour.
    if (needs_prepass) {
        const bool shared_prepass = plan.early_lighting && plan.gtao && plan.needs_indirect_ao
                                    && walk.input.gtao_settings.strength > 0
                                    && !plan.discard_prepass
                                    && can_prepare_surface_chain(walk.input, walk.state);

        // Compose supported fused lighting, including explicit multisample resolves.
        if (shared_prepass) {
            colour_end = run_shared_prepass(walk, i, colour_chain);
        } else {
            prepare_world_lighting(walk.input, walk.target, walk.state, plan);
        }

        walk.prepass_done = true;
    }

    // A provider without declared early inputs still starts colour after the prepass finishes.
    if (colour_chain && colour_end == i) {
        const auto prepare_colour = [&] {
            colour_end = record_colour_from(walk, i);
        };
        const auto recorded = run_surface_chain(std::cref(prepare_colour));

        // A recording that failed stops the frame with its message.
        if (!recorded) {
            throw std::runtime_error(recorded.error().message);
        }
    }

    return colour_end;
}

std::size_t Renderer::run_shared_prepass(FrameWalk& walk, std::size_t i, bool colour_chain) {
    std::size_t colour_end = i;

    // The scope prepares on this thread and executes before these frame locals expire.
    const auto prepare = [&] {
        prepare_world_lighting(walk.input, walk.target, walk.state, walk.plan);

        // Unsupported colour paths retain the original batch boundary.
        if (!colour_graph_enabled() || !walk.state.reuse_prepass_depth
            || !m_renderers[i]->batches_opaque_colour()) {
            return;
        }

        // Every participating layer must identify its current lighting inputs.
        if (!prepare_opaque_batch(walk, i)) {
            return;
        }

        // The early-lighting inputs and the following colour providers are all
        // declared. Compile them in order before publishing either section.
        if (colour_chain) {
            colour_end = record_colour_from(walk, i);
        }
    };
    const auto result = run_surface_chain(std::cref(prepare));

    // An invalid plan cannot supply world depth or lighting to colour draws.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    return colour_end;
}

bool Renderer::prepare_opaque_batch(FrameWalk& walk, std::size_t i) {
    const std::size_t end = opaque_colour_end(i);
    const auto buffers = opaque_colour_buffers(i, end, walk.input, walk.state);

    // A layer without its current lighting inputs leaves the batch to the colour pass.
    if (buffers.empty()) {
        return false;
    }

    const auto recorded = record_opaque_colour(i, end, walk.input, walk.state, buffers);

    // Invalid cache reads reject the plan before deferred writers.
    if (!recorded) {
        throw std::runtime_error(recorded.error().message);
    }

    std::fill(walk.opaque_prepared.begin() + i, walk.opaque_prepared.begin() + end, true);

    return true;
}

std::size_t Renderer::record_colour_from(FrameWalk& walk, std::size_t i) {
    // A world that can be recorded through to the HUD is recorded and resolved in one go.
    if (can_prepare_world_tail(i, walk.plan.hud, walk.input)) {
        const auto recorded = record_world_tail(i, walk);

        // A recording that failed stops the frame with its message.
        if (!recorded) {
            throw std::runtime_error(recorded.error().message);
        }

        walk.resolved_world = *recorded;

        return walk.plan.hud;
    }

    const std::size_t colour_end = world_colour_end(i);

    const auto recorded =
        record_world_colour(i, colour_end, walk.input, walk.state, walk.opaque_prepared);

    // A recording that failed stops the frame with its message.
    if (!recorded) {
        throw std::runtime_error(recorded.error().message);
    }

    return colour_end;
}

void Renderer::batch_opaque_colour(FrameWalk& walk, std::size_t i) {
    // Opaque colour no prepass batched is batched now, for this renderer and the ones that join it.
    if (!walk.opaque_prepared[i] && walk.state.reuse_prepass_depth && m_renderers[i]->enabled
        && m_renderers[i]->batches_opaque_colour()) {
        const std::size_t end = opaque_colour_end(i);
        const auto recorded = record_opaque_colour(i, end, walk.input, walk.state);

        // A recording that failed stops the frame with its message.
        if (!recorded) {
            throw std::runtime_error(recorded.error().message);
        }

        std::fill(walk.opaque_prepared.begin() + i, walk.opaque_prepared.begin() + end, true);
    }
}

void Renderer::draw_ao_over_world(FrameWalk& walk) {
    auto target = walk.state.target;

    // Without the prepass the depth is the target's own: AO reads a copy, never the attachment.
    if (!walk.prepass_done) {
        target.depth_texture = 0;
    }

    // The composite is one draw.
    if (m_ambient_occlusion->render(walk.input, target, true, false)) {
        walk.state.stats.draw_calls += 1;
        walk.state.stats.triangles += 1;
    }
}

void Renderer::apply_world_ao(FrameWalk& walk, std::size_t i) {
    const FramePlan& plan = walk.plan;

    // AO is drawn once, right after the last world pass.
    if (plan.ao_before != 0 && i == plan.ao_before) {
        // AO no renderer took into its own lighting is drawn here over the world.
        if (!plan.scoped_ao && plan.gtao) {
            draw_ao_over_world(walk);
        }

        walk.ao_applied = true;
    }
}

void Renderer::start_particles(FrameWalk& walk, std::size_t i) {
    // Opaque colour is retained once, even when the particle bucket is empty or disabled.
    if (!walk.particles_started && m_renderers[i]->bucket() == Bucket::Particles) {
        walk.particles_started =
            capture_particle_background(walk.input, walk.state, m_renderers[i]->enabled);

        // Capturing the background binds other framebuffers, so the frame's target is bound
        // again.
        if (walk.particles_started) {
            glBindFramebuffer(GL_FRAMEBUFFER, walk.target.framebuffer);
            glViewport(0, 0, walk.target.width, walk.target.height);
        }
    }
}

void Renderer::enter_hud(FrameWalk& walk, std::size_t i) {
    const FrameInput& input = walk.input;

    // Temporal reconstruction finishes before any HUD geometry uses display-resolution
    // coordinates.
    if (input.world_resolve.record) {
        resolve_world(walk);
    }

    // The HUD's packets read before before_hud, which asks whether they test depth. Ambient
    // occlusion left for after the loop reads it too.
    if (m_renderers[i]->enabled) {
        m_renderers[i]->prepare(input, walk.state);
        m_hud_reads_depth =
            m_renderers[i]->reads_frame_depth() || (walk.plan.gtao && !walk.plan.scoped_ao);
    }

    // The HUD pass draws when its renderer, AO or any enabled renderer after it has something.
    m_hud_draws = (m_renderers[i]->enabled && !m_renderers[i]->draws_nothing()) || walk.plan.gtao
                  || std::any_of(m_renderers.begin() + i + 1, m_renderers.end(), [](const auto& r) {
                         return r->enabled;
                     });

    // Depth clamp ends where the HUD begins.
    if (walk.plan.depth_clamp) {
        glDisable(GL_DEPTH_CLAMP);
    }

    // The frame's hook runs before the HUD; the frame's target is bound again after it.
    if (input.before_hud) {
        input.before_hud(walk.target);
        glBindFramebuffer(GL_FRAMEBUFFER, walk.target.framebuffer);
        glViewport(0, 0, walk.target.width, walk.target.height);
    }
}

void Renderer::resolve_world(FrameWalk& walk) {
    // Joined colour/temporal sections have already resolved before this HUD boundary.
    if (walk.resolved_world) {
        walk.target = *walk.resolved_world;
    } else {
        crash::breadcrumb("temporal resolve");
        walk.target = walk.input.world_resolve.record(walk.target);
    }

    walk.state.target = walk.target;
    glBindFramebuffer(GL_FRAMEBUFFER, walk.target.framebuffer);
    glViewport(0, 0, walk.target.width, walk.target.height);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    glClearDepth(0);
    glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}

void Renderer::draw_renderer(FrameWalk& walk, std::size_t i) {
    auto& r = m_renderers[i];
    const auto bucket = r->bucket();

    // A disabled renderer draws nothing this frame.
    if (!r->enabled) {
        return;
    }

    // One marker per subsystem pass, never per mesh, draw or particle.
    crash::breadcrumb(r->name());
    // [debug tools] The pass, timed and counted for the overlay and the dump (common/stats.h).
    const stats::Scope pass(r->name(), r->owns_gpu_timing() ? 0 : stats::kGpu);

    // World buckets preserve their attachments; UI may redirect its target and keeps its own path.
    if (bucket <= Bucket::Particles) {
        const auto recorded =
            record_bucket_colour(i, walk.input, walk.state, walk.opaque_prepared[i]);

        // A recording that failed stops the frame with its message.
        if (!recorded) {
            throw std::runtime_error(recorded.error().message);
        }
    } else {
        r->render(walk.input, walk.state);
    }

    // The colour from before the particles is only valid for the particle pass.
    if (bucket == Bucket::Particles) {
        walk.state.pre_particle_colour_texture = 0;
    }
}

void Renderer::finish_frame(FrameWalk& walk) {
    const FramePlan& plan = walk.plan;

    // Depth clamp is turned off here when no HUD pass did it.
    if (plan.depth_clamp) {
        glDisable(GL_DEPTH_CLAMP);
    }

    // AO the loop did not reach is drawn after the last pass.
    if (!plan.scoped_ao && !walk.ao_applied && plan.ao_before != 0 && plan.gtao) {
        draw_ao_over_world(walk);
    }

    // Nothing reads the frame's depth and stencil after it (the next frame clears them): a tiled
    // GPU (a phone's) then does not write them back to memory at the end of the pass, which it does
    // for every attachment it is not told to drop (gl.h, OPENRAC_GL_ES_OPTIONAL_FUNCTIONS).
    if (glInvalidateFramebuffer != nullptr && walk.target.framebuffer != 0) {
        glBindFramebuffer(GL_FRAMEBUFFER, walk.target.framebuffer);
        const GLenum dropped[] = {GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT};

        glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, dropped);
    }

    const bool batched =
        std::any_of(walk.opaque_prepared.begin(), walk.opaque_prepared.end(), [](bool prepared) {
            return prepared;
        });

    stats::gauge("opaque colour batching", batched ? 1 : 0);
    m_stats = walk.state.stats;
    // [debug tools] The textures no pass drew with for a while let go, which walks every entry.
    const stats::Scope retire("texture retire");

    m_textures.end_frame();
}

void Renderer::clear_renderers() {
    // Each renderer frees its GL objects before it is dropped.
    for (auto& r : m_renderers) {
        r->release();
    }

    m_renderers.clear();
}

void Renderer::release() {
    m_surface_prepass.release();
    m_selection_depth.release();

    // Only a registered ambient occlusion has GL objects to free.
    if (m_ambient_occlusion != nullptr) {
        m_ambient_occlusion->release();
    }

    // Each renderer frees its GL objects; the renderers stay registered.
    for (auto& r : m_renderers) {
        r->release();
    }

    m_textures.release_gl();
}

void Renderer::set_ambient_occlusion(std::unique_ptr<AmbientOcclusion> ambient_occlusion) {
    m_ambient_occlusion = std::move(ambient_occlusion);
}

}  // namespace openrac::renderer
