// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// EffectRenderer's fused strip/quad recorder, preserving shared batch state and material order.

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <source_location>
#include <stdexcept>
#include <vector>

#include "common/stats.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/core/frame/raster_pass.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/direct/direct.h"
#include "polaris/features/effects/effect_state.h"
#include "polaris/features/effects/effects.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer {

// ---- Ordered effect draws ----

// The game's fog of a strip whose program applies it (EffectStrip::fogged); off for the others.
struct EffectFog {
    // What the shader makes F of the line by (effect.vert, fog_enable).
    enum class Line : std::uint8_t {
        None,
        OverDepth,
        OverInverseDepth
    };

    Line line = Line::None;
    std::array<float, 4> values{};  // EffectStrip::fog
    std::uint32_t colour = 0;       // EffectStrip::fog_colour

    // The fog of `strip`.
    static EffectFog of(const EffectStrip& strip) {
        const Line fogged = strip.fog_inverse ? Line::OverInverseDepth : Line::OverDepth;

        return {strip.fogged ? fogged : Line::None, strip.fog, strip.fog_colour};
    }

    bool operator==(const EffectFog&) const = default;
};

// A batch's state: the draws that share it are one draw.
struct EffectRenderer::DrawState {
    EffectState material{};
    EffectTexture texture{};  // What it samples; nothing for an untextured draw.
    TextureHandle pair = 0;   // A pair run's second texture (texture is its first), or 0.
    std::uint32_t surface = 0;
    EffectUvMotion motion{};
    EffectFog fog{};
    // The vertex colours as drawn, by m_untextured_shader.
    bool untextured = false;
    // A strip drawn with its mask (PreparedEffects::layers).
    StripLayers layers = StripLayers::None;
    bool operator==(const DrawState&) const = default;
};

// The steps of one draw_prepared and what they share: the strips, then the quads, gathered into
// batches of one state each, every batch one draw.
struct EffectRenderer::DrawPass {
    // The draw being gathered: its first vertex and count.
    struct Batch {
        int first = 0;  // Its first vertex (or index, drawn indexed).
        int count = 0;  // How many vertices (or indices) it has.
    };

    EffectRenderer& r;                        // The renderer drawing.
    const FrameInput& input;                  // The frame.
    RenderState& state;                       // The pool, the stats.
    const PreparedEffects& prepared;          // What render prepared.
    const EffectDrawInputs& reads;            // What the draws read.
    Mat4 view_projection{};                   // The camera's.
    bool has_colour_pass = false;             // Inside the colour chain's pass.
    bool clamp = false;                       // The depth clamp turned on (begin).
    Batch batch;                              // The draw being gathered.
    std::optional<DrawState> set;             // The state set now.
    bool fog_on = false;                      // The fog uniforms are on.
    bool quad_indices = false;                // The quads draw through indices.
    bool quads_declared = false;              // The quads' pass is declared.
    bool pair_bound = false;                  // The pair unit holds a texture.
    bool drawable = true;                     // The state has its texture (add).
    int at = 0;                               // The next vertex in the stream.
    std::size_t strip_index = 0;              // The next prepared strip.
    unsigned plain_strips = 0;                // Strips drawn by the plain shader.
    unsigned strip_switches = 0;              // Shader switches among the strips.
    Shader* quad_shader = nullptr;            // The quads' shader (begin_quads).
    unsigned tested_quads = 0;                // Quads drawn with an alpha test.
    unsigned texture_splits = 0;              // Quad batches split by the texture.
    unsigned sampler_splits = 0;              // By the sampler.
    unsigned blend_splits = 0;                // By the blend.
    unsigned paired_quads = 0;                // Quads on a pair's second texture.
    std::optional<stats::Scope> quad_timing;  // The quads' GPU time, to the end.

    // Starts a pass of `renderer` over `frame`, with what render prepared and the draws read.
    DrawPass(
        EffectRenderer& renderer,
        const FrameInput& frame,
        RenderState& render_state,
        const PreparedEffects& prepared_effects,
        const EffectDrawInputs& draw_reads
    )
        : r(renderer),
          input(frame),
          state(render_state),
          prepared(prepared_effects),
          reads(draw_reads),
          view_projection(multiply(frame.camera.projection, frame.camera.view)) {}

    // Sets what the draws share: the target, the depth test, the near cut and the depth clamp, the
    // effect shader and the vertex stream; then empties the pair unit.
    void begin() {
        gpu::set_target(reads.target);
        r.m_draw_state = {
            .depth = gpu::Compare::GreaterEqual,
            .depth_write = r.m_part == EffectPart::Liquids || r.m_part == EffectPart::Opaque,
        };
        // Depth clamp keeps quads past the far plane (the games have none: Drek's Fleet's backdrop
        // lies ~7000 units away) and strips nearer than the near plane (the game's strip programs
        // keep a liquid's surface up to the camera). Clamp drops the near plane, so effect.vert's
        // clip distance cuts each where it should (near_cut).
        clamp = !input.depth_clamp && gpu::limits().depth_clamp;

        // Depth clamp, unless the frame has it on already.
        if (clamp) {
            gpu::set_depth_clamp(true);
        }

        r.m_quads_near_cut = false;
        r.use_shader(r.m_shader, view_projection, input.camera.view);
        gpu::use_inputs(r.m_inputs.id());

        // The pair unit holds nothing outside a pair run's draws: a draw declares only its own
        // textures.
        pair_bound = r.m_pair_shader || r.m_quad_shader.id() != 0;

        // A pair texture left bound by the last pass is cleared before the first draw.
        if (pair_bound) {
            unbind_pair();
        }
    }

    // Sets the fog of the draws that follow.
    void set_fog(const EffectFog& fog) {
        const bool fogged = fog.line != EffectFog::Line::None;

        // Unfogged batches need no repeated fog uniforms.
        if (!fogged && !fog_on) {
            return;
        }

        fog_on = fogged;
        r.m_active_shader->set(r.m_fog_enable, static_cast<int>(fog.line));
        r.m_active_shader
            ->set(r.m_fog_line, fog.values[0], fog.values[1], fog.values[2], fog.values[3]);
        r.m_active_shader->set(
            r.m_fog_colour,
            static_cast<float>(fog.colour & 0xFF),
            static_cast<float>((fog.colour >> 8) & 0xFF),
            static_cast<float>((fog.colour >> 16) & 0xFF)
        );
    }

    // Draws the batch once, as it is.
    void draw_batch() {
        gpu::set_draw_state(r.m_draw_state);

        // Quads draw through the index buffer, six indices a quad; strips draw their vertices.
        if (quad_indices) {
            gpu::draw_indices(batch.first, batch.count);
        } else {
            gpu::draw_vertices(gpu::Topology::Triangles, batch.first, batch.count);
        }

        state.stats.draw_calls++;
        state.stats.triangles += static_cast<std::uint64_t>(batch.count / 3);
    }

    // Draws the batch of a mask strip and its light, one draw for each part of the blend (the
    // shader's layer_step).
    void draw_layers(StripLayers layers) {
        // One draw of the blend: its step and how it is mixed with the target.
        struct Step {
            int step;
            gpu::Blend blend;
        };

        static constexpr gpu::Blend kAdded{.target = gpu::Factor::One};
        static constexpr gpu::Blend kTaken{
            .target = gpu::Factor::One, .op = gpu::BlendOp::TargetMinusSource
        };
        static constexpr gpu::Blend kScaled{
            .source = gpu::Factor::TargetColour, .target = gpu::Factor::One
        };
        static constexpr std::array kAdd{Step{0, kAdded}};
        static constexpr std::array kBoost{Step{1, kTaken}, Step{2, kScaled}, Step{3, kScaled}};
        const std::span<const Step> steps = layers == StripLayers::Add
                                                ? std::span<const Step>(kAdd)
                                                : std::span<const Step>(kBoost);
        const int layer_step = r.m_layer_shader.uniform("layer_step");

        // Each step blends over what the one before left; the light's own alpha is what stays.
        for (const Step& step : steps) {
            r.m_draw_state.blend = step.blend;
            r.m_layer_shader.set(layer_step, step.step);
            draw_batch();
        }
    }

    // Draws the batch by the passes its state's alpha test and writes plan
    // (effect_passes).
    void draw_alpha_passes() {
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): a batch has vertices only once add set its state
        const DrawState& applied = *set;

        // The pixels that pass the alpha test with every write, then, as OpenGOAL does, those that
        // fail with what the test's fail mode still writes. Going Commando's sparks and flames:
        // at least 0x60, the failing pixels colour only. A test no pixel passes needs no shader:
        // only what a failing pixel keeps is written. Going Commando's nanotech orb draws its glow
        // and the crate's glass faces so, colour only: taken as passing, with depth, the glass
        // faces hid the orb's sparks inside the crate.
        const profiling::Zone trace("Effects draw batch");

        const AlphaTest& test = applied.material.alpha_test;
        const std::uint8_t writes = applied.material.colour_writes;

        // The untextured shader keeps the alpha test in its source too (it is not built with
        // EffectStaticControls).
        const bool tested =
            r.m_active_shader == &r.m_test_shader || r.m_active_shader == &r.m_untextured_shader;
        const EffectPasses passes =
            effect_passes(test, applied.material.depth_write, writes, tested);

        // Each planned draw takes its test, the pixels it keeps and its writes.
        for (std::size_t i = 0; i < passes.count; ++i) {
            const EffectPass& pass = passes.pass[i];

            // Outside these draws the shader tests nothing.
            if (pass.alpha_test != 0) {
                r.m_active_shader->set(r.m_alpha_test, pass.alpha_test);
                r.m_active_shader->set(r.m_alpha_ref, static_cast<float>(test.reference));
                r.m_active_shader->set(r.m_alpha_keep_failing, pass.keep_failing ? 1 : 0);
            }

            r.m_draw_state.channels = pass.colour_writes;
            r.m_draw_state.depth_write = pass.depth_write;

            // A mask and its light are drawn by their own steps.
            if (applied.layers != StripLayers::None) {
                draw_layers(applied.layers);
            } else {
                draw_batch();
            }
        }

        // The next batch may test nothing.
        if (passes.count != 0 && passes.pass[0].alpha_test != 0) {
            r.m_active_shader->set(r.m_alpha_test, 0);
            r.m_active_shader->set(r.m_alpha_keep_failing, 0);
        }

        r.m_draw_state.channels = gpu::kAllChannels;
        r.m_draw_state.depth_write = false;
    }

    // The attachments a batch of state `applied` keeps: the depth it writes, or only reads.
    [[nodiscard]] ColourAttachments batch_attachments(const DrawState& applied) const {
        // A draw that writes depth keeps it.
        if (applied.material.depth_write) {
            return ColourAttachments::ColourDepth;
        }

        return ColourAttachments::ColourDepthRead;
    }

    // Records the batch as a raster pass of its own, declaring its geometry and texture.
    void record_batch() {
        RasterTexture texture{r.m_applied.texture.drawn};

        // The batch's own pool texture when it has one; else what the frame drew stays bound.
        if (r.m_applied.texture.image != 0) {
            const auto [name, mips] =
                state.textures.prepare_draw_texture(r.m_applied.texture.image);
            texture = {name, mips};
        }

        const RasterBuffer geometry[]{
            {r.m_stream.id(), r.m_vertices.size() * sizeof(Vertex)},
            {r.m_quad_indices.id(), r.m_quad_capacity * 6 * sizeof(std::uint32_t)}
        };
        // A batch may have two alpha draws, but both borrow the same geometry and texture.
        const auto buffers = std::span(geometry).first(quad_indices ? 2 : 1);
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): a batch has vertices only once add set its state
        const ColourAttachments attachments = batch_attachments(*set);

        raster_pass(
            r.name(),
            reads.target,
            {buffers, {&texture, 1}, attachments, r.m_material != nullptr},
            [this] { draw_alpha_passes(); }
        );
    }

    // Draws the batch gathered so far, if any, and starts an empty one.
    void flush() {
        // An empty batch has nothing to draw.
        if (!batch.count) {
            return;
        }

        // Enhanced batches use their enclosing snapshot and geometry scopes.
        if (quads_declared || (has_colour_pass && renderer::enhanced_rendering_available())) {
            draw_alpha_passes();
        } else {
            record_batch();
        }

        batch.count = 0;
    }

    // Empties the pair unit.
    void unbind_pair() {
        gpu::use_texture(kPairUnit, 0);
        pair_bound = false;
    }

    // Sets `wanted`: its texture, blend and depth comparison, the material's bindings and the fog.
    void install(const DrawState& wanted) {
        drawable = r.apply(wanted.material, wanted.texture, wanted.untextured, state);

        // A pair run binds its second texture; any other state clears the pair unit.
        if (drawable && wanted.pair != 0) {
            r.bind_pair_texture(state, wanted);
            pair_bound = true;
        } else if (pair_bound) {
            unbind_pair();
        }

        // Material bindings precede the shared descriptor read declaration.
        if (r.m_material) {
            // Plain variants retain the original surface-zero material behavior.
            if (r.m_active_shader == &r.m_quad_shader || r.m_active_shader == &r.m_layer_shader
                || (r.m_active_shader == &r.m_test_shader && r.m_test_plain)) {
                r.m_material->bind_quads(*r.m_active_shader, input, reads.scene);
            } else {
                r.m_material
                    ->bind(*r.m_active_shader, wanted.surface, input, wanted.motion, reads.scene);
            }
        }

        r.prepare_colour_reads();
        set_fog(wanted.fog);
    }

    // Adds `count` vertices from `first` to the draw, with this state; `drawable` false when the
    // state has no texture in the pool (apply).
    void add(const DrawState& wanted, int first, int count, bool must_have_texture) {
        // State changes flush earlier geometry before installing the next material.
        if (!set || !(*set == wanted)) {
            flush();
            install(wanted);
            set = wanted;
        }

        // Quads without an uploaded texture must remain absent.
        if (must_have_texture && !drawable) {
            return;
        }

        // A stream gap cannot be included in the current contiguous draw.
        if (batch.count > 0 && batch.first + batch.count != first) {
            flush();
        }

        // The first accepted range establishes the next draw offset.
        if (batch.count == 0) {
            batch.first = first;
        }

        batch.count += count;
    }

    // What `strip` samples.
    [[nodiscard]] EffectTexture strip_texture(const EffectStrip& strip) const {
        // The pass's snapshot of the frame.
        if (strip.frame_copy) {
            return {.drawn = reads.frame_copy};
        }

        // An untextured strip, or an image the capture did not give, samples nothing.
        if (strip.untextured || strip.image == 0 || strip.image > prepared.images.size()) {
            return {};
        }

        return {.image = prepared.images[strip.image - 1]};
    }

    // Uses `shader` for what follows, drawing what was gathered with the one before.
    void switch_shader(Shader& shader) {
        flush();
        r.use_shader(shader, view_projection, input.camera.view);
        set.reset();
    }

    // Draws a strip the material holds as a resident mesh, in its place in the order.
    void draw_material_strip(const EffectStrip& strip, const EffectMesh& mesh) {
        flush();
        set.reset();
        r.apply(strip.state, strip_texture(strip), strip.untextured, state);
        r.m_draw_state.depth_write = strip.state.depth_write;
        r.m_material->bind(r.m_shader, strip.surface, input, strip.uv_motion, reads.scene);
        r.prepare_colour_reads();
        set_fog(EffectFog::of(strip));
        {
            const profiling::Zone trace("Effects material draw");
            r.m_material->draw_mesh(r.m_shader, mesh, r.m_draw_state);
        }
        state.stats.draw_calls += mesh.draws;
        state.stats.triangles += mesh.vertices / 3;
        gpu::use_inputs(r.m_inputs.id());
    }

    // Draws a mask strip and its light, the next two of the stream, as one (PreparedEffects::
    // layers).
    void draw_layered(const EffectStrip& light, StripLayers layers) {
        const int count = prepared.strip_counts[strip_index];
        const auto first = static_cast<std::size_t>(at);

        strip_index += 2;
        switch_shader(r.m_layer_shader);
        ++strip_switches;
        r.make_layer_inputs(first, first + static_cast<std::size_t>(count));
        gpu::use_inputs(r.m_layer_inputs.id());
        DrawState wanted{.material = light.state, .texture = strip_texture(light)};

        wanted.fog = EffectFog::of(light);
        wanted.layers = layers;
        // The inputs start at the light's first vertex.
        add(wanted, 0, count, true);
        flush();
        set.reset();
        at += 2 * count;
        gpu::use_inputs(r.m_inputs.id());
    }

    // Draws or gathers one accepted strip.
    void draw_strip(const EffectStrip& strip) {
        const auto mesh = prepared.meshes[strip_index];
        const auto count = prepared.strip_counts[strip_index++];

        // A culled resident mesh or fully clipped strip has no geometry: no shader or material
        // state is needed for an empty draw.
        if (mesh ? mesh->draws == 0 : count == 0) {
            return;
        }

        // Without its shader an untextured strip is left out.
        if (strip.untextured && r.m_untextured_shader.id() == 0) {
            at += count;
            return;
        }

        const bool plain_strip = !mesh && !strip.untextured && strip.surface == 0
                                 && !strip.uv_motion.enabled && r.m_quad_shader.id()
                                 && r.m_material->plain_strips_supported()
                                 && render_opt::enabled(render_opt::Opt::EffectStripShader);
        // Only a test that keeps some pixels needs the shader that keeps the test.
        const Compare compare = strip.state.alpha_test.compare;
        const bool tested = strip.tested && !mesh && compare != Compare::Always
                            && compare != Compare::Never && r.m_test_shader.id() != 0;
        Shader& plain_shader = plain_strip ? r.m_quad_shader : r.m_shader;
        Shader& textured_shader = tested ? r.m_test_shader : plain_shader;
        Shader& wanted_shader = strip.untextured ? r.m_untextured_shader : textured_shader;

        // Shader changes flush the current batch before switching uniforms.
        if (r.m_active_shader != &wanted_shader) {
            switch_shader(wanted_shader);
            ++strip_switches;
        }

        plain_strips += plain_strip && !tested ? 1u : 0u;

        // Keep the original strip order around each material draw.
        if (mesh) {
            draw_material_strip(strip, *mesh);
            return;
        }

        DrawState wanted{};

        wanted.material = strip.state;
        wanted.texture = strip_texture(strip);
        wanted.untextured = strip.untextured;
        wanted.surface = strip.surface;
        wanted.motion = strip.uv_motion;
        wanted.fog = EffectFog::of(strip);
        add(wanted, at, count, !strip.untextured);
        at += count;
    }

    // Draws the strips, timed on the GPU, in their authored order.
    void draw_strips() {
        std::optional<stats::Scope> strip_timing;

        // Empty strip lists need no GPU timer.
        if (!prepared.strip_counts.empty()) {
            strip_timing.emplace("Effect strips", stats::kGpu, std::source_location::current());
        }

        // Accepted strips keep their authored order.
        for (std::size_t i = 0; i < input.strips.size(); ++i) {
            const EffectStrip& strip = input.strips[i];

            // A strip under three vertices, past the vertex list or not for this part is skipped.
            if (strip.count < 3
                || static_cast<std::size_t>(strip.first) + strip.count > input.strip_vertices.size()
                || !r.draws(strip)) {
                continue;
            }

            // A mask strip is drawn with the light after it, unless the material has either.
            if (!prepared.layers.empty() && prepared.layers[i] != StripLayers::None
                && !prepared.meshes[strip_index] && !prepared.meshes[strip_index + 1]) {
                draw_layered(input.strips[i + 1], prepared.layers[i]);
                ++i;
                continue;
            }

            draw_strip(strip);
        }

        flush();
        strip_timing.reset();
        stats::gauge("effect plain strips", plain_strips);
        stats::gauge("effect strip shader switches", strip_switches);
    }

    // Starts the quads: their GPU timing and shader, the near cut and the stream.
    void begin_quads() {
        const bool quads = prepared.quads;

        // Only nonempty quad lists contribute a timed GPU section.
        if (quads) {
            quad_timing.emplace("Effect quads", stats::kGpu, std::source_location::current());
        }

        const bool plain =
            quads && r.m_quad_shader.id() && render_opt::enabled(render_opt::Opt::EffectQuadShader);

        // Quad specialization selects the same source-zero material behavior.
        if (plain || (quads && r.m_active_shader != &r.m_shader)) {
            r.use_shader(plain ? r.m_quad_shader : r.m_shader, view_projection, input.camera.view);
        }

        stats::gauge("effect quad shader", quads && r.m_active_shader == &r.m_quad_shader ? 1 : 0);
        // Quads are cut at the near plane, as the game's quad clipper cuts.
        r.m_quads_near_cut = true;
        r.m_active_shader->set(r.m_near_cut, 1);

        set.reset();
        quad_indices = quads && r.m_quad_indices.id() != 0;

        // With indices, the quad stream starts at its own first vertex.
        if (quad_indices) {
            r.make_inputs(r.m_quad_inputs, prepared.quads_from, r.m_quad_indices.id());
            gpu::use_inputs(r.m_quad_inputs.id());
        }

        at = quad_indices ? 0 : static_cast<int>(prepared.quads_from);
        quad_shader = r.m_active_shader;
    }

    // The vertices (or indices) quad `q` takes: six for each of its pieces (append_quads).
    int quad_count(const EffectQuad& q) const {
        const auto i = static_cast<std::size_t>(&q - input.effects.data());

        return 6 * static_cast<int>(r.m_quad_pieces[i]);
    }

    // The shader `q` draws with.
    Shader& shader_of(const EffectQuad& q, const EffectState& material) {
        const Compare compare = material.alpha_test.compare;

        // The vertex colours alone.
        if (q.untextured) {
            return r.m_untextured_shader;
        }

        // Only a test that keeps some pixels needs the shader that keeps the test.
        if (compare != Compare::Always && compare != Compare::Never && r.m_test_shader.id()) {
            ++tested_quads;
            return r.m_test_shader;
        }

        return *quad_shader;
    }

    // Counts why the batch splits before a draw of state `wanted`, for the gauges.
    void count_split(const DrawState& wanted) {
        // Only a batch with quads is split.
        if (batch.count == 0 || !set) {
            return;
        }

        const EffectState& a = wanted.material;
        const EffectState& b = set->material;

        texture_splits += wanted.texture != set->texture;
        sampler_splits += a.linear_mag != b.linear_mag || a.linear_min != b.linear_min
                          || a.repeat_s != b.repeat_s || a.repeat_t != b.repeat_t;
        blend_splits += a.blend != b.blend;
    }

    // Adds a quad with its state, or its pair run's, by the shader its alpha test needs.
    void add_quad(const EffectQuad& q) {
        const auto index = static_cast<std::size_t>(&q - input.effects.data());
        DrawState wanted{.material = q.state, .texture = prepared.quad_textures[index]};

        wanted.untextured = q.untextured;

        // The pass's snapshot of the frame.
        if (q.frame_copy) {
            wanted.texture = {.drawn = reads.frame_copy};
        }

        // The opaque part's quads pass every pixel (opaque_effect_quad).
        if (r.m_part == EffectPart::Opaque) {
            wanted.material.alpha_test = {};
        }

        // A quad of a pair run: the run's state, whichever of its two textures it samples.
        if (!prepared.quad_pairs.empty() && prepared.quad_pairs[index].second != 0) {
            const QuadPair& pair = prepared.quad_pairs[index];

            paired_quads += wanted.texture.image == pair.second;
            wanted.texture = {.image = pair.first};
            wanted.pair = pair.second;
        }

        Shader& shader = shader_of(q, wanted.material);

        // A shader change finishes the quads drawn so far first.
        if (r.m_active_shader != &shader) {
            switch_shader(shader);
        }

        count_split(wanted);
        const int count = quad_count(q);

        add(wanted, at, count, !q.untextured);
        at += count;
    }

    // Draws the quads in their captured order, which keeps back-to-front blending across shader
    // switches.
    void draw_quads() {
        // Each quad this part draws, in the captured order.
        for (const EffectQuad& q : prepared.quads ? input.effects : std::span<const EffectQuad>{}) {
            // A quad that is not for this part or with no sample is skipped.
            const auto index = static_cast<std::size_t>(&q - input.effects.data());

            if (!r.draws(q, input)
                || (!prepared.quad_visible.empty() && !prepared.quad_visible[index])) {
                continue;
            }

            // An untextured quad without its shader cannot be drawn.
            if (q.untextured && r.m_untextured_shader.id() == 0) {
                continue;
            }

            add_quad(q);
        }

        flush();
    }

    // The textures the quads will sample, each once, by name.
    std::vector<RasterTexture> quad_textures() {
        std::vector<RasterTexture> textures;
        std::set<TextureHandle> images;

        // The snapshot, when the pass has one.
        if (reads.frame_copy != 0) {
            textures.push_back({reads.frame_copy});
        }

        // Each quad's texture, once each.
        for (const EffectTexture& texture : prepared.quad_textures) {
            // A panel is its own texture; an image is the pool's.
            if (texture.drawn != 0) {
                textures.push_back({texture.drawn});
            } else if (texture.image != 0 && images.insert(texture.image).second) {
                const auto [name, mips] = state.textures.prepare_draw_texture(texture.image);
                textures.push_back({name, mips});
            }
        }

        std::ranges::sort(textures, {}, &RasterTexture::name);
        const auto distinct = std::ranges::unique(textures, {}, &RasterTexture::name);

        textures.erase(distinct.begin(), distinct.end());

        return textures;
    }

    // Draws the quads, in a raster pass of their own that declares every texture they sample
    // where the pass can know them all now.
    void record_quads() {
        // The texture set stays stable through every batch.
        if (prepared.quads_from < r.m_vertices.size() && !r.m_material
            && !renderer::enhanced_rendering_available() && !texture_pack::dumping()) {
            const std::vector<RasterTexture> textures = quad_textures();

            const RasterBuffer geometry[]{
                {r.m_stream.id(), r.m_vertices.size() * sizeof(Vertex)},
                {r.m_quad_indices.id(), r.m_quad_capacity * 6 * sizeof(std::uint32_t)}
            };
            // A newly prepared image can leave a different sampler binding than the strip batch
            // did.
            r.m_applied = AppliedState{};
            quads_declared = true;
            raster_pass(
                "effect quads",
                reads.target,
                {std::span(geometry).first(quad_indices ? 2 : 1),
                 textures,
                 ColourAttachments::ColourDepth},
                [this] { draw_quads(); }
            );
        } else {
            draw_quads();
        }
    }

    // Ends the pass: the pair unit emptied, the depth comparison, the gauges, the material's pass
    // and what begin turned on.
    void finish() {
        r.m_quads_near_cut = false;

        // Leave the pair unit empty for the next renderer.
        if (pair_bound) {
            unbind_pair();
        }

        // A quad may have changed the comparison: the next renderer finds the pass's.
        r.m_draw_state.depth = gpu::Compare::GreaterEqual;
        stats::gauge("effect quads alpha tested", tested_quads);
        stats::gauge("effect quads on a pair's second texture", paired_quads);

        // The quads' batch split counts.
        if (prepared.quads) {
            stats::gauge("effect quad texture splits", texture_splits);
            stats::gauge("effect quad sampler splits", sampler_splits);
            stats::gauge("effect quad blend splits", blend_splits);
        }

        // The material publishes counters after its final draw.
        if (r.m_material) {
            r.m_material->finish_pass();
        }

        // Turn off what this pass turned on.
        if (clamp) {
            gpu::set_depth_clamp(false);
        }
    }
};

void EffectRenderer::draw_prepared(
    const FrameInput& input,
    RenderState& state,
    const PreparedEffects& prepared,
    const EffectDrawInputs& reads,
    bool has_colour_pass
) {
    m_texture_filter = input.texture_filter;

    DrawPass pass(*this, input, state, prepared, reads);

    pass.has_colour_pass = has_colour_pass;
    pass.begin();
    pass.draw_strips();
    pass.begin_quads();
    pass.record_quads();
    pass.finish();
}

void EffectRenderer::bind_pair_texture(RenderState& state, const DrawState& wanted) {
    const EffectGpuState material = effect_gpu_state(wanted.material);

    // As apply sets the first texture: the wrap by the pool, the filter here.
    const unsigned drawn =
        state.textures.bind_wrapped(wanted.pair, kPairUnit, material.repeat_s, material.repeat_t);

    gpu::set_filter(drawn, material.mag_filter, material.min_filter);
}

}  // namespace openrac::renderer
