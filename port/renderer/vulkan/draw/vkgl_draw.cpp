// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Draws (vkgl_internal.h): one GL draw call recorded into the frame's main command buffer. The
// native material path (gpu_materials.inc) and the GPU-driven instances (gpu_draw.inc) are included
// into this file and share its state.

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <regex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <volk.h>

#include "common/log.h"
#include "common/stats.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/gpu_draw.h"
#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/draw/error_draw_state.h"
#include "renderer/vulkan/draw/gpu_draw_sources.h"
#include "renderer/vulkan/graph/graph_barriers.h"
#include "renderer/vulkan/graph/graph_immediate_work.h"
#include "renderer/vulkan/graph/graph_pipeline.h"
#include "renderer/vulkan/graph/surface_batch.h"
#include "renderer/vulkan/pipelines/material_shader_sources.h"
#include "renderer/vulkan/pipelines/shader_compiler.h"
#include "renderer/vulkan/vkgl_internal.h"

namespace openrac::vkgl {
namespace {
// The profile a ScopedDrawSubmissionProfile lent this thread, or null; the caller owns it.
thread_local DrawSubmissionProfile* submission_profile = nullptr;
// True when the draw before on this thread was a GPU-driven draw in the lent profile.
thread_local bool previous_profile_draw = false;
}  // namespace

ScopedDrawSubmissionProfile::ScopedDrawSubmissionProfile(DrawSubmissionProfile& profile)
    : m_previous(std::exchange(submission_profile, &profile)),
      m_previous_draw(std::exchange(previous_profile_draw, false)) {}

ScopedDrawSubmissionProfile::~ScopedDrawSubmissionProfile() {
    submission_profile = m_previous;
    previous_profile_draw = m_previous_draw;
}
}  // namespace openrac::vkgl

namespace openrac::vkgl::detail {

using namespace openrac::gl;

namespace {

// ---- Draws ----

VertexArray g_default_vertex_array;  // vertex array 0

// ---- Dynamic state, recorded when it changes ----

// Returns whether a draw leaves out the state its command buffer holds already (vk-state-skip).
// Off, every draw records all of it, as before; the tracker is kept up to date either way.
bool skip_repeats() {
    return renderer::render_opt::enabled(renderer::render_opt::Opt::VkStateSkip);
}

// Records the GL viewport and scissor, or a pass's indexed viewports with their scissors, one
// command each, into `cmd` without RecordedState: for more viewports than it can remember.
void record_viewports_untracked(VkCommandBuffer cmd) {
    std::vector<VkViewport> viewports;
    std::vector<VkRect2D> scissors;

    // Each indexed viewport is its own scissor too.
    for (const auto& r : g->indexed_viewports) {
        const auto x = static_cast<float>(r[0]);
        const auto y = static_cast<float>(r[1]);
        const auto width = static_cast<float>(r[2]);
        const auto height = static_cast<float>(r[3]);

        viewports.push_back({x, y, width, height, 0.0f, 1.0f});
        scissors.push_back(
            {{r[0], r[1]}, {static_cast<std::uint32_t>(r[2]), static_cast<std::uint32_t>(r[3])}}
        );
    }

    NativeCommandEncoder{cmd}
        .set_viewport(0, static_cast<std::uint32_t>(viewports.size()), viewports.data());
    NativeCommandEncoder{cmd}
        .set_scissor(0, static_cast<std::uint32_t>(scissors.size()), scissors.data());
    count_command(Command::DynamicState, 2);  // the viewports and the scissors
    g->recorded.viewport_count = 0;
    g->recorded.scissor_count = 0;
}

// Records into `cmd` the viewports and scissors a draw into `t` uses: the GL viewport and the
// scissor clipped to `t`, or the indexed viewports a pass set, each its own scissor. Each of the
// two commands is left out when it would set what `cmd` holds.
void record_viewports(VkCommandBuffer cmd, const Target& t) {
    const std::size_t count = std::max<std::size_t>(1, g->indexed_viewports.size());

    // A draw into more viewports than the tracker holds is recorded in full.
    if (count > kTrackedViewports) {
        record_viewports_untracked(cmd);
        return;
    }

    const State& s = g->state;
    std::array<VkViewport, kTrackedViewports> viewports{};
    std::array<VkRect2D, kTrackedViewports> scissors{};

    // The GL viewport and scissor, unless a pass drew into indexed viewports, each its own scissor.
    if (g->indexed_viewports.empty()) {
        viewports[0] =
            {static_cast<float>(s.viewport[0]),
             static_cast<float>(s.viewport[1]),
             static_cast<float>(s.viewport[2]),
             static_cast<float>(s.viewport[3]),
             0.0f,
             1.0f};
        scissors[0] = scissor_rect(t);
    } else {
        // Each of the pass's viewports.
        for (std::size_t n = 0; n < count; ++n) {
            const auto& r = g->indexed_viewports[n];

            viewports[n] =
                {static_cast<float>(r[0]),
                 static_cast<float>(r[1]),
                 static_cast<float>(r[2]),
                 static_cast<float>(r[3]),
                 0.0f,
                 1.0f};
            scissors[n] = {
                {r[0], r[1]}, {static_cast<std::uint32_t>(r[2]), static_cast<std::uint32_t>(r[3])}
            };
        }
    }

    RecordedState& recorded = g->recorded;
    const auto n = static_cast<std::uint32_t>(count);
    const bool skip = skip_repeats();

    // VkViewport and VkRect2D have no padding, so equal bytes are equal state.
    if (!skip || recorded.viewport_count != n
        || std::memcmp(viewports.data(), recorded.viewports.data(), count * sizeof(VkViewport))
               != 0) {
        NativeCommandEncoder{cmd}.set_viewport(0, n, viewports.data());
        count_command(Command::DynamicState);
        recorded.viewport_count = n;
        recorded.viewports = viewports;
    }

    // The scissors, apart: a 2D draw often moves the scissor and keeps the viewport.
    if (!skip || recorded.scissor_count != n
        || std::memcmp(scissors.data(), recorded.scissors.data(), count * sizeof(VkRect2D)) != 0) {
        NativeCommandEncoder{cmd}.set_scissor(0, n, scissors.data());
        count_command(Command::DynamicState);
        recorded.scissor_count = n;
        recorded.scissors = scissors;
    }
}

// Records `value` into `known` and returns true when it differs from what `known` holds, or
// when vk-state-skip is off; false when the command that sets it can be left out.
template <typename Value>
bool changes(std::optional<Value>& known, const Value& value, bool skip) {
    // The command buffer holds this value already.
    if (skip && known == value) {
        return false;
    }

    known = value;

    return true;
}

// Records into `cmd` the blend constants and the three stencil states of the GL state, each
// command left out when it would set what `cmd` holds.
void record_blend_and_stencil(VkCommandBuffer cmd) {
    const State& s = g->state;
    RecordedState& recorded = g->recorded;
    const bool skip = skip_repeats();
    std::array<std::uint32_t, 4> blend_bits{};

    std::memcpy(blend_bits.data(), s.blend_colour, sizeof blend_bits);

    // The blend constants, by their bits.
    if (changes(recorded.blend_bits, blend_bits, skip)) {
        NativeCommandEncoder{cmd}.set_blend_constants(s.blend_colour);
        count_command(Command::DynamicState);
    }

    const auto reference = static_cast<std::uint32_t>(s.stencil_ref);

    // The stencil reference, compare mask and write mask, one command each, for both faces.
    if (changes(recorded.stencil_reference, reference, skip)) {
        NativeCommandEncoder{cmd}.set_stencil_reference(VK_STENCIL_FACE_FRONT_AND_BACK, reference);
        count_command(Command::DynamicState);
    }

    // The compare mask.
    if (changes(recorded.stencil_compare_mask, s.stencil_value_mask, skip)) {
        NativeCommandEncoder{cmd}
            .set_stencil_compare_mask(VK_STENCIL_FACE_FRONT_AND_BACK, s.stencil_value_mask);
        count_command(Command::DynamicState);
    }

    // The write mask.
    if (changes(recorded.stencil_write_mask, s.stencil_write_mask, skip)) {
        NativeCommandEncoder{cmd}
            .set_stencil_write_mask(VK_STENCIL_FACE_FRONT_AND_BACK, s.stencil_write_mask);
        count_command(Command::DynamicState);
    }
}

// ---- Binds, recorded when they change ----

// Binds `set` as set 0 of program `p` into `cmd`, with the program's uniform offset when its
// uniforms are dynamic; left out when `cmd` holds that set at that offset with that layout.
void record_program_set(VkCommandBuffer cmd, const Program& p, VkDescriptorSet set) {
    RecordedState& recorded = g->recorded;
    const auto offset = static_cast<std::uint32_t>(p.uniforms_offset);

    const std::optional<std::uint32_t> dynamic =
        p.dynamic_uniforms ? std::optional<std::uint32_t>(offset) : std::nullopt;

    // The set is bound already, at the same offset (use_layout forgot it on a change of layout).
    if (skip_repeats() && recorded.set == set && recorded.dynamic_offset == dynamic) {
        return;
    }

    NativeCommandEncoder{cmd}.bind_descriptor_sets(
        VK_PIPELINE_BIND_POINT_GRAPHICS,
        p.layout,
        0,
        1,
        &set,
        dynamic ? 1u : 0u,
        dynamic ? &offset : nullptr
    );
    count_command(Command::BindDescriptors);
    recorded.set = set;
    recorded.dynamic_offset = dynamic;
}

// Binds the material pages' `set` as set 1 of `layout` into `cmd` and pushes the material draw's
// index `draw`, each left out when `cmd` holds it already.
void record_material(
    VkCommandBuffer cmd, VkPipelineLayout layout, VkDescriptorSet set, std::uint32_t draw
) {
    RecordedState& recorded = g->recorded;
    const bool skip = skip_repeats();

    // The material set, bound once for the pass's draws of this layout.
    if (!skip || recorded.material_set != set) {
        NativeCommandEncoder{cmd}
            .bind_descriptor_sets(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &set, 0, nullptr);
        count_command(Command::BindDescriptors);
        recorded.material_set = set;
    }

    // The draw's index into the material pages, which changes from draw to draw.
    if (changes(recorded.push_constant, draw, skip)) {
        NativeCommandEncoder{cmd}
            .push_constants(layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof draw, &draw);
        count_command(Command::BindDescriptors);
    }
}

// Binds the draw's `count` vertex buffers `buffers` at `offsets` from binding 0 into `cmd`; left
// out when `cmd` holds the same buffers at the same offsets.
void record_vertex_buffers(
    VkCommandBuffer cmd, std::uint32_t count, const VkBuffer* buffers, const VkDeviceSize* offsets
) {
    RecordedState& recorded = g->recorded;

    // The same buffers at the same offsets: handles and offsets have no padding to compare.
    if (skip_repeats() && recorded.vertex_count == count
        && std::memcmp(buffers, recorded.vertex_buffers.data(), count * sizeof(VkBuffer)) == 0
        && std::memcmp(offsets, recorded.vertex_offsets.data(), count * sizeof(VkDeviceSize))
               == 0) {
        return;
    }

    NativeCommandEncoder{cmd}.bind_vertex_buffers(0, count, buffers, offsets);
    count_command(Command::BindBuffers);
    recorded.vertex_count = count;
    std::copy_n(buffers, count, recorded.vertex_buffers.begin());
    std::copy_n(offsets, count, recorded.vertex_offsets.begin());
}

// Binds `index` as the index buffer, of `type`, into `cmd`; left out when `cmd` holds it already.
void record_index_buffer(VkCommandBuffer cmd, const BufferRef& index, VkIndexType type) {
    RecordedState& recorded = g->recorded;

    // The same buffer at the same offset with the same index type.
    if (skip_repeats() && recorded.index_buffer == index.buffer
        && recorded.index_offset == index.offset && recorded.index_type == type) {
        return;
    }

    NativeCommandEncoder{cmd}.bind_index_buffer(index.buffer, index.offset, type);
    count_command(Command::BindBuffers);
    recorded.index_buffer = index.buffer;
    recorded.index_offset = index.offset;
    recorded.index_type = type;
}

// ---- The fixed state as dynamic state (R-11) ----

// Records into `cmd` the fixed state `f` the bound pipeline takes as dynamic state, each of its
// seven commands left out when `cmd` holds that value; with `dynamic` false (the pipeline bakes
// it) nothing, but a pipeline that bakes it overrides what was recorded, so the tracker forgets.
void record_fixed_state(VkCommandBuffer cmd, bool dynamic, const FixedState& f) {
    RecordedState& recorded = g->recorded;

    // Another kind of pipeline than the last: what the command buffer holds is not known.
    if (recorded.fixed_dynamic != dynamic) {
        recorded.fixed.reset();
        recorded.fixed_dynamic = dynamic;
    }

    // Baked into the pipeline.
    if (!dynamic) {
        return;
    }

    const bool all = !skip_repeats() || !recorded.fixed.has_value();
    const FixedState last = recorded.fixed.value_or(FixedState{});

    // The cull mode.
    if (all || last.cull != f.cull) {
        NativeCommandEncoder{cmd}.set_cull_mode(f.cull);
        count_command(Command::DynamicState);
    }

    // The front face.
    if (all || last.front != f.front) {
        NativeCommandEncoder{cmd}.set_front_face(static_cast<VkFrontFace>(f.front));
        count_command(Command::DynamicState);
    }

    // The depth test.
    if (all || last.depth_test != f.depth_test) {
        NativeCommandEncoder{cmd}.set_depth_test_enable(f.depth_test);
        count_command(Command::DynamicState);
    }

    // The depth write.
    if (all || last.depth_write != f.depth_write) {
        NativeCommandEncoder{cmd}.set_depth_write_enable(f.depth_write);
        count_command(Command::DynamicState);
    }

    // The depth compare, ALWAYS while the test is off, as create_graphics_pipeline bakes it.
    const auto compare = [](const FixedState& state) {
        return state.depth_test != 0 ? static_cast<VkCompareOp>(state.depth_func)
                                     : VK_COMPARE_OP_ALWAYS;
    };

    // The compare op.
    if (all || compare(last) != compare(f)) {
        NativeCommandEncoder{cmd}.set_depth_compare_op(compare(f));
        count_command(Command::DynamicState);
    }

    // The stencil test.
    if (all || last.stencil != f.stencil) {
        NativeCommandEncoder{cmd}.set_stencil_test_enable(f.stencil);
        count_command(Command::DynamicState);
    }

    const bool front = all || last.stencil_func != f.stencil_func
                       || !std::ranges::equal(last.front_ops, f.front_ops);
    const bool back = all || last.stencil_func != f.stencil_func
                      || !std::ranges::equal(last.back_ops, f.back_ops);

    // The stencil ops, both faces in one command where they are the same.
    if (front && back && std::ranges::equal(f.front_ops, f.back_ops)) {
        NativeCommandEncoder{cmd}.set_stencil_op(
            VK_STENCIL_FACE_FRONT_AND_BACK,
            static_cast<VkStencilOp>(f.front_ops[0]),
            static_cast<VkStencilOp>(f.front_ops[1]),
            static_cast<VkStencilOp>(f.front_ops[2]),
            static_cast<VkCompareOp>(f.stencil_func)
        );
        count_command(Command::DynamicState);
    } else {
        // Each face that changed, on its own.
        if (front) {
            NativeCommandEncoder{cmd}.set_stencil_op(
                VK_STENCIL_FACE_FRONT_BIT,
                static_cast<VkStencilOp>(f.front_ops[0]),
                static_cast<VkStencilOp>(f.front_ops[1]),
                static_cast<VkStencilOp>(f.front_ops[2]),
                static_cast<VkCompareOp>(f.stencil_func)
            );
            count_command(Command::DynamicState);
        }

        // The back faces.
        if (back) {
            NativeCommandEncoder{cmd}.set_stencil_op(
                VK_STENCIL_FACE_BACK_BIT,
                static_cast<VkStencilOp>(f.back_ops[0]),
                static_cast<VkStencilOp>(f.back_ops[1]),
                static_cast<VkStencilOp>(f.back_ops[2]),
                static_cast<VkCompareOp>(f.stencil_func)
            );
            count_command(Command::DynamicState);
        }
    }

    recorded.fixed = f;
}

}  // namespace

// ---- Draws ----

VertexArray& vertex_array() {
    // With no vertex array bound, GL's default one is used.
    if (VertexArray* va = g->vertex_arrays.find(g->state.vertex_array)) {
        return *va;
    }

    return g_default_vertex_array;
}

#include "renderer/vulkan/draw/gpu_materials.inc"

void draw(
    GLenum mode,
    GLsizei count,
    GLsizei instances,
    bool indexed,
    GLenum index_type,
    std::uintptr_t index_offset,
    GLint first,
    GpuPage* gpu_page,
    unsigned gpu_command,
    unsigned indirect_buffer,
    unsigned gpu_draw_count
) {
    require_surface_execution();

    // A draw of no vertices or no instances draws nothing.
    if (count <= 0 || instances <= 0) {
        return;
    }

    // The draw's count, and its time for the vk_draw_ms gauge. The two clock reads are taken only
    // while the debug tools measure (vk-draw-clock): the gauge is published only then.
    struct Timed {
        // Whether this draw is timed: always on the reference path.
        bool on = !renderer::render_opt::enabled(renderer::render_opt::Opt::VkDrawClock)
                  || stats::enabled();

        // When the draw began; unread when it is not timed.
        Clock::time_point start = on ? Clock::now() : Clock::time_point{};

        ~Timed() {
            // An untimed draw adds nothing to draw_s, which stays 0 for an unmeasured frame.
            if (on) {
                g->measures.draw_s += seconds_since(start);
            }

            ++g->measures.draws;
        }
    } timed;

    auto* profile = submission_profile;
    const bool previous_in_scope = profile && std::exchange(previous_profile_draw, false);
    auto stage_start = profile ? Clock::now() : Clock::time_point{};

    const auto end_stage = [&](Clock::duration DrawSubmissionProfile::* metric) {
        // Time is taken only while a profile is borrowed.
        if (profile) {
            const auto now = Clock::now();

            profile->*metric += now - stage_start;
            stage_start = now;
        }
    };

    Program* p = g->programs.find(g->state.program);

    // Without a linked program there is nothing to draw with.
    if (p == nullptr || !p->linked || count <= 0 || instances <= 0) {
        return;
    }

    prepare_frame();
    const Target t = target_of(g->state.draw_framebuffer);

    // A target with no image or no area takes no draw.
    if ((t.colour == nullptr && t.depth == nullptr) || t.width <= 0 || t.height <= 0) {
        return;
    }

    const State& s = g->state;

    // An empty viewport covers no pixel.
    if (s.viewport[2] <= 0 || s.viewport[3] <= 0) {
        return;
    }

    // The pass must own the valid draw before binding any native state.
    if (!graph_pipeline_active()) {
        throw std::logic_error("draw requires an owning graph pass");
    }

    std::optional<ErrorDrawState> error_state;

    // Unknown geometry cannot contribute depth. Defer its diagnostic to a writable colour pass.
    if (p->compiled.fallback == GraphicsFallback::Fullscreen) {
        // Without a colour write the stand-in has nowhere to show, so the draw is dropped.
        if (!graph_colour_write_allowed(t)) {
            return;
        }

        error_state.emplace(g->state);
        mode = GL_TRIANGLES;
        count = 3;
        instances = 1;
        indexed = false;
        first = 0;
        gpu_page = nullptr;
        indirect_buffer = 0;
    }

    validate_pipeline_draw(t);
    // What it samples, in the layout for sampling: moved before the drawing begins. The list is
    // the Context's, kept for its capacity (vk-draw-cache), or a vector of the draw's own.
    std::vector<Sampled> own_samplers;

    std::vector<Sampled>& samplers =
        renderer::render_opt::enabled(renderer::render_opt::Opt::VkDrawCache) ? g->scratch.samplers
                                                                              : own_samplers;
    samplers.clear();
    const bool reuse_sampled_images =
        renderer::render_opt::enabled(renderer::render_opt::Opt::VkSampledImageReuse);

    // Each sampler uniform the compiler gave a binding.
    for (std::size_t i = 0; i < p->compiled.uniforms.size(); ++i) {
        // A sampler with a binding: what its unit holds now.
        if (p->compiled.uniforms[i].sampler && p->compiled.uniforms[i].binding >= 0) {
            samplers.push_back(sampled(*p, i, false, reuse_sampled_images, profile));
        }
    }

    // Each sampled image is checked against the target and moved to a readable layout.
    for (Sampled& sm : samplers) {
        Image* image = sm.image;

        // A texture the draw also writes cannot be sampled in Vulkan.
        if (image != nullptr && (image == t.colour || image == t.depth)) {
            // A texture that is also what the draw writes, left bound to a unit the draw does not
            // read (the 2D path's untextured quads keep the frame's texture on unit 0): GL leaves
            // a read of it undefined, and Vulkan cannot describe an attachment as sampled. GL's
            // incomplete texture stands in.
            sm.image = g->dummy_image.get();
            sm.view = sample_view(*sm.image, 0, 0);
            continue;
        }

        // A buffer texture has no image to move.
        if (image == nullptr) {
            continue;
        }

        // An image not yet in the read layout leaves the pass for the barrier that moves it.
        if (!image_has_layout(*image, sm.range, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)) {
            end_rendering(PassEnd::Sample);
            barrier(frame().main, *image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }

        record_sampled_image_access(
            sm, renderer::graph::Stage::VertexShader | renderer::graph::Stage::FragmentShader
        );
        image->touched = g->recording;
    }

    end_stage(&DrawSubmissionProfile::samples);

    // The vertex inputs: each from its own binding, or GL's (0, 0, 0, 1).
    const VertexArray& va = vertex_array();
    Input inputs[kAttributes];
    VkBuffer buffers[kAttributes];
    VkDeviceSize offsets[kAttributes];
    std::uint32_t n = 0;

    // One vertex input per attribute the program reads, up to kAttributes.
    for (const CompiledProgram::Attribute& a : p->compiled.attributes) {
        // An attribute at no valid location, or past the inputs there is room for, is skipped.
        if (a.location < 0 || a.location >= kAttributes || n >= kAttributes) {
            continue;
        }

        const Attribute& attr = va.attributes[static_cast<std::size_t>(a.location)];
        Buffer* b = attr.enabled ? g->buffers.find(attr.buffer) : nullptr;
        const VkFormat format = attr.enabled ? attr.format : VK_FORMAT_UNDEFINED;

        // An enabled attribute with a buffer reads it; any other reads the dummy buffer's defaults.
        if (b != nullptr && format != VK_FORMAT_UNDEFINED) {
            // Small persistent instance buffers corrupt vertex fetches on the
            // AMD Windows driver. Keep instance data in the frame ring; large
            // per-vertex and index buffers can still use persistent storage.
            // Compute-written storage must keep its device backing rather than upload a stale CPU
            // mirror.
            const BufferRef r = gpu_page && attr.divisor
                                    ? BufferRef{gpu_page->output.buffer, 0, gpu_page->output.size}
                                    : resolve(*b, attr.divisor == 0 || b->storage);
            const GLsizei stride =
                attr.stride != 0 ? attr.stride : attr.size * type_bytes(attr.type);
            inputs[n] =
                {static_cast<std::uint32_t>(a.location),
                 static_cast<std::uint32_t>(format),
                 static_cast<std::uint32_t>(stride),
                 attr.divisor != 0 ? 1u : 0u};
            buffers[n] = r.buffer;
            offsets[n] = r.offset + attr.offset;
        } else {
            const int kind = input_kind(a.gl_type);

            inputs[n] =
                {static_cast<std::uint32_t>(a.location),
                 static_cast<std::uint32_t>(
                     kind == 0   ? VK_FORMAT_R32G32B32A32_SFLOAT
                     : kind == 1 ? VK_FORMAT_R32G32B32A32_UINT
                                 : VK_FORMAT_R32G32B32A32_SINT
                 ),
                 0u,
                 0u};
            buffers[n] = g->dummy_buffer;
            offsets[n] = kind == 0 ? kDefaultFloat : kDefaultInteger;
        }

        ++n;
    }

    end_stage(&DrawSubmissionProfile::geometry);

    // The cull, front face, depth and stencil state, when the pipeline takes it as dynamic state.
    const bool dynamic_fixed = fixed_state_dynamic();
    const FixedState fixed = dynamic_fixed ? fixed_state(t) : FixedState{};
    const VkPipeline pipeline = pipeline_for(*p, mode, t, inputs, n);

    end_stage(&DrawSubmissionProfile::pipelines);

    // No pipeline could be made for this state, so the draw is dropped.
    if (pipeline == VK_NULL_HANDLE) {
        return;
    }

    const auto sets_before = profile ? g->submission.descriptor_sets : 0;
    const auto reuses_before = profile ? g->submission.descriptor_reuses : 0;

    const auto material =
        material_binding(*p, t, gpu_page ? gpu_draw_count : 1, reuse_sampled_images, profile);
    const auto descriptor_start = profile ? Clock::now() : Clock::time_point{};
    const VkDescriptorSet set = descriptors(*p, samplers);

    // The descriptor time and counts go into the borrowed profile.
    if (profile) {
        profile->descriptor_lookup += Clock::now() - descriptor_start;
        ++profile->draws;
        profile->descriptor_sets += g->submission.descriptor_sets - sets_before;
        profile->descriptor_reuses += g->submission.descriptor_reuses - reuses_before;
    }

    end_stage(&DrawSubmissionProfile::descriptors);

    // Graphics storage descriptors can write through bindings outside the declared read set.
    if (!g->buffer_visibility.empty()) {
        // Storage blocks the program may write are each marked as no longer visible to graph reads.
        for (const auto& block : p->compiled.storage) {
            const auto* buffer = !block.read_only && block.binding < kUniformBindings
                                     ? g->buffers.find(g->state.storage_bindings[block.binding])
                                     : nullptr;

            // Only a buffer with a copy of its own is tracked for graph reads.
            if (buffer && buffer->own) {
                invalidate_graph_buffer_reads(buffer->own, {0, buffer->size});
            }
        }
    }

    BufferRef index{};
    VkIndexType vk_index = VK_INDEX_TYPE_UINT32;
    std::uint32_t first_index = 0;

    // An indexed draw binds the element buffer, made 16-bit first when it holds bytes.
    if (indexed) {
        Buffer* eb = g->buffers.find(va.elements);

        // With no element buffer, or an empty one, there is nothing to index.
        if (eb == nullptr || eb->size == 0) {
            return;
        }

        // Vulkan has no core 8-bit index type.
        if (index_type == GL_UNSIGNED_BYTE) {
            // No renderer draws 8-bit indices (REPORT C6): said once if one ever does, so the
            // emulation below can go when nothing has said it.
            if (!g->byte_indices_logged) {
                log::warn("vulkan: a draw with 8-bit indices, which the backend makes 16-bit");
                g->byte_indices_logged = true;
            }

            // Vulkan's 8-bit indices are an extension: made 16-bit, from the CPU's copy.
            const std::vector<std::uint8_t>& bytes = buffer_bytes(*eb);
            const std::size_t from = std::min<std::size_t>(index_offset, bytes.size());

            const std::size_t have =
                std::min<std::size_t>(static_cast<std::size_t>(count), bytes.size() - from);
            Slice sl = ring(static_cast<VkDeviceSize>(have * 2));
            auto* out = reinterpret_cast<std::uint16_t*>(sl.data);

            // Each byte becomes a 16-bit index; 0xFF, the 8-bit restart index, becomes 0xFFFF.
            for (std::size_t i = 0; i < have; ++i) {
                const std::uint8_t v = bytes[from + i];

                out[i] = v == 0xFF ? 0xFFFF : v;
            }

            index = {sl.buffer, sl.offset, have * 2};
            vk_index = VK_INDEX_TYPE_UINT16;
            count = static_cast<GLsizei>(have);
        } else {
            index = resolve(*eb);
            const std::uint32_t bytes = index_type == GL_UNSIGNED_SHORT ? 2 : 4;

            vk_index = bytes == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            first_index = static_cast<std::uint32_t>(index_offset / bytes);
        }
    }

    BufferRef indirect{};

    // Compute-written commands retain the same storage backing used by their dispatch.
    if (indirect_buffer) {
        auto* arguments = g->buffers.find(indirect_buffer);

        // The command must be a whole VkDrawIndexedIndirectCommand in GPU-written storage.
        if (!arguments || !arguments->storage
            || arguments->size < sizeof(VkDrawIndexedIndirectCommand)) {
            return;
        }

        indirect = resolve(*arguments);
    }

    end_stage(&DrawSubmissionProfile::geometry);

    ensure_rendering(t);
    VkCommandBuffer cmd = frame().main;
    GpuEngine::Bindings gpu_bindings;
    VkDeviceSize argument_offset = VkDeviceSize(kGpuPageGroups + 5 * gpu_command) * 4;

    // A GPU-driven draw is merged with the pending indirect draws when their bindings match.
    if (gpu_page) {
        gpu_bindings.pipeline = pipeline;
        gpu_bindings.descriptors = set;
        gpu_bindings.materials = material.set;
        gpu_bindings.dynamic_offset = static_cast<std::uint32_t>(p->uniforms_offset);

        // The opted-in draw integer is part of the bindings: draws with other values do not merge.
        if (p->draw_uniform_offset >= 0) {
            std::memcpy(&gpu_bindings.draw_uniform, p->uniforms.data() + p->draw_uniform_offset, 4);
        }

        gpu_bindings.inputs = n;
        std::copy_n(buffers, n, gpu_bindings.vertices.begin());
        std::copy_n(offsets, n, gpu_bindings.offsets.begin());
        gpu_bindings.index = index.buffer;
        gpu_bindings.index_offset = index.offset;
        gpu_bindings.index_type = vk_index;
        std::copy_n(s.viewport, 4, gpu_bindings.viewport.begin());
        const auto sc = scissor_rect(t);

        gpu_bindings
            .scissor = {sc.offset.x, sc.offset.y, int(sc.extent.width), int(sc.extent.height)};
        std::copy_n(s.blend_colour, 4, gpu_bindings.blend.begin());
        gpu_bindings.stencil =
            {static_cast<unsigned>(s.stencil_ref), s.stencil_value_mask, s.stencil_write_mask};
        gpu_bindings.fixed = fixed;
        auto& pending = g->gpu;

        // With a profile, the reasons this draw did not merge with the one before are counted.
        if (profile) {
            previous_profile_draw = true;

            // The neighbour counts only when both draws are in the profile's scope.
            if (previous_in_scope && pending.pending_count) {
                const auto& before = pending.pending_bindings;

                ++profile->indirect_neighbors;
                profile->pipeline_breaks += before.pipeline != pipeline;
                profile->descriptor_breaks += before.descriptors != set;
                profile->uniform_breaks += before.dynamic_offset != gpu_bindings.dynamic_offset
                                           || before.draw_uniform != gpu_bindings.draw_uniform;
                profile->geometry_breaks +=
                    before.vertices != gpu_bindings.vertices
                    || before.offsets != gpu_bindings.offsets || before.index != index.buffer
                    || before.index_offset != index.offset || before.index_type != vk_index;
                profile->material_breaks +=
                    before.materials != material.set
                    || (material.set
                        && material.draw != pending.pending_material_base + pending.pending_count);
                profile->argument_breaks +=
                    pending.pending_arguments != gpu_page->arguments.buffer
                    || argument_offset != pending.pending_offset + pending.pending_count * 20;
            }
        }

        // With stats on, each reason the batch broke is counted.
        if (stats::enabled() && pending.pending_count) {
            const auto& before = pending.pending_bindings;
            const auto& after = gpu_bindings;

            const bool reasons[] =
                {before.pipeline != after.pipeline,
                 before.descriptors != after.descriptors,
                 before.dynamic_offset != after.dynamic_offset
                     || before.draw_uniform != after.draw_uniform,
                 before.vertices != after.vertices || before.offsets != after.offsets,
                 before.index != after.index || before.index_offset != after.index_offset,
                 before.materials != after.materials,
                 before.viewport != after.viewport || before.scissor != after.scissor,
                 before.blend != after.blend || before.stencil != after.stencil
                     || before.fixed != after.fixed,
                 pending.pending_arguments != gpu_page->arguments.buffer
                     || argument_offset != pending.pending_offset + pending.pending_count * 20,
                 material.set
                     && material.draw != pending.pending_material_base + pending.pending_count};

            // One count per reason that held.
            for (std::size_t i = 0; i < pending.batch_breaks.size(); ++i) {
                pending.batch_breaks[i] += reasons[i] ? 1u : 0u;
            }
        }

        // The draw joins the pending ones when one call can draw them all and nothing differs.
        if (g->features.multiDrawIndirect && pending.pending_count
            && pending.pending_count + gpu_draw_count <= g->properties.limits.maxDrawIndirectCount
            && pending.pending_arguments == gpu_page->arguments.buffer
            && argument_offset == pending.pending_offset + pending.pending_count * 20
            && pending.pending_bindings == gpu_bindings
            && (!material.set
                || material.draw == pending.pending_material_base + pending.pending_count)) {
            pending.pending_count += gpu_draw_count;
            pending.pending_argument_range = gpu_page->indirect_range();
            pending.merged += gpu_draw_count;

            // Merged draws count in the profile only within its scope.
            if (profile && previous_in_scope) {
                profile->merged += gpu_draw_count;
            }

            return;
        }
    }

    gpu_flush_draws();

    // The pipeline is bound only when it changed.
    if (pipeline != g->bound_pipeline) {
        NativeCommandEncoder{cmd}.bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        count_command(Command::BindPipeline);
        g->bound_pipeline = pipeline;
    }

    record_fixed_state(cmd, dynamic_fixed, fixed);
    // Sets bound with another program's layout are not trusted for this one.
    g->recorded.use_layout(p->layout);

    // The opted-in scalar is immutable command data for this draw, separate from the shared UBO.
    if (p->draw_uniform_offset >= 0) {
        NativeCommandEncoder{cmd}.push_constants(
            p->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 4, p->uniforms.data() + p->draw_uniform_offset
        );
        count_command(Command::Other);
    }

    // The program's set 0: its uniforms and textures, when it has any.
    if (set != VK_NULL_HANDLE) {
        record_program_set(cmd, *p, set);
    }

    // The material pages and the draw's index into them, on the native material path.
    if (material.set) {
        record_material(cmd, p->layout, material.set, material.draw);
    }

    // The vertex inputs, when the program reads any.
    if (n > 0) {
        record_vertex_buffers(cmd, n, buffers, offsets);
    }

    record_viewports(cmd, t);
    record_blend_and_stencil(cmd);

    // Indexed draws take the index buffer and one of three indexed draw forms.
    if (indexed) {
        record_index_buffer(cmd, index, vk_index);

        // A compute-written command, a pending GPU-driven draw, or a plain indexed draw.
        if (indirect.buffer) {
            record_pipeline_command(
                cmd,
                renderer::graph::DrawIndexedIndirect{
                    indirect.offset, 1, sizeof(VkDrawIndexedIndirectCommand)
                },
                indirect.buffer
            );
            count_command(Command::Draw);
            ++g->measures.native_draws;
        } else if (gpu_page) {
            g->gpu.pending_bindings = gpu_bindings;
            g->gpu.pending_arguments = gpu_page->arguments.buffer;
            g->gpu.pending_argument_range = gpu_page->indirect_range();
            g->gpu.pending_offset = argument_offset;
            g->gpu.pending_count = gpu_draw_count;
            g->gpu.merged += gpu_draw_count - 1;
            g->gpu.pending_material_base = material.draw;
        } else {
            record_pipeline_command(
                cmd,
                renderer::graph::DrawIndexed{
                    static_cast<std::uint32_t>(count),
                    static_cast<std::uint32_t>(instances),
                    first_index,
                    0,
                    0
                }
            );
            count_command(Command::Draw);
            ++g->measures.native_draws;
        }
    } else {
        record_pipeline_command(
            cmd,
            renderer::graph::Draw{
                static_cast<std::uint32_t>(count),
                static_cast<std::uint32_t>(instances),
                static_cast<std::uint32_t>(first),
                0
            }
        );
        count_command(Command::Draw);
        ++g->measures.native_draws;
    }
}

#include "renderer/vulkan/draw/gpu_draw.inc"

}  // namespace openrac::vkgl::detail
