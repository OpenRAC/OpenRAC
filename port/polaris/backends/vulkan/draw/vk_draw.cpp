// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Draws (vk_internal.h): one draw recorded into the frame's main command buffer. The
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
#include "polaris/backends/vulkan/draw/error_draw_state.h"
#include "polaris/backends/vulkan/draw/gpu_draw_sources.h"
#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/backends/vulkan/graph/graph_immediate_work.h"
#include "polaris/backends/vulkan/graph/graph_pipeline.h"
#include "polaris/backends/vulkan/graph/surface_batch.h"
#include "polaris/backends/vulkan/pipelines/material_shader_sources.h"
#include "polaris/backends/vulkan/pipelines/shader_compiler.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/gpu_draw.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk {
namespace {
// What a ScopedDrawSubmissionProfile lent this thread.
struct SubmissionScope {
    // The profile lent, or null; the caller owns it.
    DrawSubmissionProfile* profile = nullptr;
    // True when the draw before on this thread was a GPU-driven draw in the lent profile.
    bool previous_draw = false;
};

// This thread's submission scope.
SubmissionScope& submission_scope() {
    thread_local SubmissionScope scope;

    return scope;
}
}  // namespace

ScopedDrawSubmissionProfile::ScopedDrawSubmissionProfile(DrawSubmissionProfile& profile)
    : m_previous(std::exchange(submission_scope().profile, &profile)),
      m_previous_draw(std::exchange(submission_scope().previous_draw, false)) {}

ScopedDrawSubmissionProfile::~ScopedDrawSubmissionProfile() {
    submission_scope().profile = m_previous;
    submission_scope().previous_draw = m_previous_draw;
}
}  // namespace openrac::vk

namespace openrac::vk::detail {

namespace {

// ---- Draws ----

// Vertex array 0.
VertexArray& default_vertex_array() {
    static VertexArray array;

    return array;
}

// ---- Dynamic state, recorded when it changes ----

// Returns whether a draw leaves out the state its command buffer holds already (vk-state-skip).
// Off, every draw records all of it, as before; the tracker is kept up to date either way.
bool skip_repeats() {
    return renderer::render_opt::enabled(renderer::render_opt::Opt::VkStateSkip);
}

// Records the viewport and scissor, or a pass's indexed viewports with their scissors, one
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

// Fills `viewports` and `scissors` with the first `count` viewports and scissors a draw into `t`
// uses: the viewport and the scissor clipped to `t`, or the pass's indexed viewports.
void tracked_viewports(
    const Target& t,
    std::size_t count,
    std::array<VkViewport, kTrackedViewports>& viewports,
    std::array<VkRect2D, kTrackedViewports>& scissors
) {
    const State& s = g->state;

    // The viewport and scissor, unless a pass drew into indexed viewports, each its own scissor.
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
}

// Records into `cmd` the viewports and scissors a draw into `t` uses: the viewport and the
// scissor clipped to `t`, or the indexed viewports a pass set, each its own scissor. Each of the
// two commands is left out when it would set what `cmd` holds.
void record_viewports(VkCommandBuffer cmd, const Target& t) {
    const std::size_t count = std::max<std::size_t>(1, g->indexed_viewports.size());

    // A draw into more viewports than the tracker holds is recorded in full.
    if (count > kTrackedViewports) {
        record_viewports_untracked(cmd);
        return;
    }

    std::array<VkViewport, kTrackedViewports> viewports{};
    std::array<VkRect2D, kTrackedViewports> scissors{};

    tracked_viewports(t, count, viewports, scissors);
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

// Records into `cmd` the blend constants and the three stencil states of the state, each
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
        && std::memcmp(
               static_cast<const void*>(buffers),
               static_cast<const void*>(recorded.vertex_buffers.data()),
               count * sizeof(VkBuffer)
           ) == 0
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
// Records into `cmd` the depth test, write and compare of `f` that differ from `last`, or all of
// them when `all`.
void record_depth_state(
    VkCommandBuffer cmd, bool all, const FixedState& last, const FixedState& f
) {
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
}

// Records into `cmd` the stencil ops `ops` and compare `func` of the faces `face`.
void record_stencil_face(
    VkCommandBuffer cmd,
    VkStencilFaceFlags face,
    std::span<const std::uint32_t, 3> ops,
    std::uint32_t func
) {
    NativeCommandEncoder{cmd}.set_stencil_op(
        face,
        static_cast<VkStencilOp>(ops[0]),
        static_cast<VkStencilOp>(ops[1]),
        static_cast<VkStencilOp>(ops[2]),
        static_cast<VkCompareOp>(func)
    );
    count_command(Command::DynamicState);
}

// Records into `cmd` the stencil ops of `f` that differ from `last`, or both faces' when `all`:
// both faces in one command where they are the same.
void record_stencil_ops(
    VkCommandBuffer cmd, bool all, const FixedState& last, const FixedState& f
) {
    const bool front = all || last.stencil_func != f.stencil_func
                       || !std::ranges::equal(last.front_ops, f.front_ops);
    const bool back = all || last.stencil_func != f.stencil_func
                      || !std::ranges::equal(last.back_ops, f.back_ops);

    // The stencil ops, both faces in one command where they are the same.
    if (front && back && std::ranges::equal(f.front_ops, f.back_ops)) {
        record_stencil_face(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, f.front_ops, f.stencil_func);
        return;
    }

    // Each face that changed, on its own.
    if (front) {
        record_stencil_face(cmd, VK_STENCIL_FACE_FRONT_BIT, f.front_ops, f.stencil_func);
    }

    // The back faces.
    if (back) {
        record_stencil_face(cmd, VK_STENCIL_FACE_BACK_BIT, f.back_ops, f.stencil_func);
    }
}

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

    record_depth_state(cmd, all, last, f);

    // The stencil test.
    if (all || last.stencil != f.stencil) {
        NativeCommandEncoder{cmd}.set_stencil_test_enable(f.stencil);
        count_command(Command::DynamicState);
    }

    record_stencil_ops(cmd, all, last, f);
    recorded.fixed = f;
}

}  // namespace

// ---- Draws ----

VertexArray& vertex_array() {
    // With no vertex array bound, the backend's own one is used.
    if (VertexArray* va = g->vertex_arrays.find(g->state.vertex_array)) {
        return *va;
    }

    return default_vertex_array();
}

#include "polaris/backends/vulkan/draw/gpu_materials.inc"

namespace {

// The inputs of one draw as draw() takes them; a full-screen stand-in rewrites some of them.
struct DrawCall {
    VkPrimitiveTopology mode = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    int count = 0;         // Vertices or indices.
    int instances = 0;     // Instances.
    bool indexed = false;  // Whether it reads the element buffer.
    VkIndexType index_type = VK_INDEX_TYPE_UINT16;
    std::uintptr_t index_offset = 0;  // Where the indices start in it.
    int first = 0;                    // First vertex, or base vertex for an indexed draw.
    GpuPage* gpu_page = nullptr;      // A GPU-driven draw's page; null for any other.
    unsigned gpu_command = 0;         // A GPU-driven draw's command in the page.
    unsigned indirect_buffer = 0;     // A compute-written command's buffer; 0 for none.
    unsigned gpu_draw_count = 0;      // A GPU-driven draw's draws.
};

// The draw's count, and its time for the vk_draw_ms gauge. The two clock reads are taken only
// while the debug tools measure (vk-draw-clock): the gauge is published only then.
class DrawTimer {
public:
    DrawTimer() = default;
    DrawTimer(const DrawTimer&) = delete;
    DrawTimer& operator=(const DrawTimer&) = delete;
    DrawTimer(DrawTimer&&) = delete;
    DrawTimer& operator=(DrawTimer&&) = delete;

    ~DrawTimer() {
        // An untimed draw adds nothing to draw_s, which stays 0 for an unmeasured frame.
        if (m_on) {
            g->measures.draw_s += seconds_since(m_start);
        }

        ++g->measures.draws;
    }

private:
    // Whether this draw is timed: always on the reference path.
    bool m_on =
        !renderer::render_opt::enabled(renderer::render_opt::Opt::VkDrawClock) || stats::enabled();
    // When the draw began; unread when it is not timed.
    Clock::time_point m_start = m_on ? Clock::now() : Clock::time_point{};
};

// The time of a draw's stages, put into the profile a ScopedDrawSubmissionProfile lent this
// thread; nothing is timed when none is lent.
class DrawStages {
public:
    DrawStages()
        : m_profile(submission_scope().profile),
          m_previous_in_scope(
              m_profile != nullptr && std::exchange(submission_scope().previous_draw, false)
          ),
          m_start(m_profile != nullptr ? Clock::now() : Clock::time_point{}) {}

    // The lent profile, or null.
    [[nodiscard]] DrawSubmissionProfile* profile() const { return m_profile; }

    // Whether the draw before on this thread was a GPU-driven draw in the lent profile.
    [[nodiscard]] bool previous_in_scope() const { return m_previous_in_scope; }

    // Adds the time since the last stage ended to `metric`.
    void end(Clock::duration DrawSubmissionProfile::* metric) {
        // Time is taken only while a profile is borrowed.
        if (m_profile) {
            const auto now = Clock::now();

            m_profile->*metric += now - m_start;
            m_start = now;
        }
    }

private:
    DrawSubmissionProfile* m_profile;  // The lent profile, or null.
    bool m_previous_in_scope;          // See previous_in_scope().
    Clock::time_point m_start;         // When the current stage began.
};

// What every step of one draw reads: its program and target, and how it samples.
struct DrawContext {
    Program* p = nullptr;               // The linked program.
    Target t;                           // The draw framebuffer's target.
    DrawStages* stages = nullptr;       // The stage timer.
    bool reuse_sampled_images = false;  // vk-sampled-image-reuse.
};

// The vertex inputs of a draw: each from its own binding, or (0, 0, 0, 1).
struct VertexInputs {
    std::array<Input, kAttributes> inputs{};          // The pipeline's inputs.
    std::array<VkBuffer, kAttributes> buffers{};      // Each input's buffer.
    std::array<VkDeviceSize, kAttributes> offsets{};  // And its offset.
    std::uint32_t count = 0;                          // The inputs used.
};

// The element buffer an indexed draw binds and its first index.
struct DrawIndex {
    BufferRef index{};                        // The indices.
    VkIndexType type = VK_INDEX_TYPE_UINT32;  // Their type.
    std::uint32_t first = 0;                  // The first index the draw reads.
};

// What a draw records once its state is worked out.
struct DrawRecord {
    VkPipeline pipeline = VK_NULL_HANDLE;  // The pipeline.
    VkDescriptorSet set = VK_NULL_HANDLE;  // The program's set 0.
    MaterialBinding material;              // The material page and the draw's index in it.
    bool dynamic_fixed = false;            // Whether the fixed state is dynamic.
    FixedState fixed{};                    // That state.
    VertexInputs inputs;                   // The vertex inputs.
    DrawIndex index;                       // The element buffer.
    BufferRef indirect{};                  // A compute-written command.
    VkDeviceSize argument_offset = 0;      // A GPU-driven draw's command in its page.
};

// What the last draw worked out, for the next one to start from while nothing it came from changed
// (vk-draw-state-kept). It is only read when `state` is still the count of changes, so its
// pointers are never followed after what they name is gone.
struct KeptDraw {
    std::uint64_t state = 0;     // draw_state_changes.state at the draw; 0 for no draw.
    std::uint64_t geometry = 0;  // draw_state_changes.geometry.
    std::uint64_t textures = 0;  // draw_state_changes.textures.
    std::uint64_t mesh = 0;      // VertexArray::mesh of the array it read,
    VkPrimitiveTopology mode = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;  // its primitive,
    std::optional<VkIndexType> index_type;  // and the type of its indices, when it has them.
    const Program* program = nullptr;
    const GpuPage* page = nullptr;         // The page its instances were read from, or null.
    Target target;                         // The draw's target.
    DrawRecord record;                     // What it recorded.
    std::vector<Sampled> samplers;         // What set 0 samples.
    MaterialTextures material_textures{};  // What its material samples,
    std::array<unsigned, kMaterialSamplers.size()> names{};  // and the textures bound for it.
};

KeptDraw& kept_draw() {
    static KeptDraw kept;

    return kept;
}

// Makes `call` the full-screen stand-in an unknown program draws.
void use_stand_in(DrawCall& call) {
    call.mode = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    call.count = 3;
    call.instances = 1;
    call.indexed = false;
    call.first = 0;
    call.gpu_page = nullptr;
    call.indirect_buffer = 0;
}

// Fills `samplers` with what the draw samples, each image checked against the target and moved
// to a readable layout.
void gather_samplers(const DrawContext& c, std::vector<Sampled>& samplers) {
    const Program& p = *c.p;

    samplers.clear();

    // Each sampler uniform the compiler gave a binding: what its unit holds now.
    for (const auto i : p.bound_samplers) {
        samplers.push_back(sampled(p, i, false, c.reuse_sampled_images, c.stages->profile()));
    }

    // Each sampled image is checked against the target and moved to a readable layout.
    for (Sampled& sm : samplers) {
        Image* image = sm.image;

        // A texture the draw also writes cannot be sampled in Vulkan.
        if (image != nullptr && (image == c.t.colour || image == c.t.depth)) {
            // A texture that is also what the draw writes, left bound to a unit the draw does not
            // read (the 2D path's untextured quads keep the frame's texture on unit 0): a read of
            // it is undefined, and Vulkan cannot describe an attachment as sampled. The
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
}

// The format the default (0, 0, 0, 1) is read in for an input of kind `kind` (input_kind).
VkFormat default_input_format(int kind) {
    // Floats, unsigned integers, or signed integers.
    if (kind == 0) {
        return VK_FORMAT_R32G32B32A32_SFLOAT;
    }

    return kind == 1 ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32B32A32_SINT;
}

// Adds to `out` the input at `a` read from the enabled attribute `attr` and its buffer `b`.
void add_buffer_input(
    VertexInputs& out,
    const CompiledProgram::Attribute& a,
    const Attribute& attr,
    Buffer& b,
    const GpuPage* gpu_page
) {
    // Small persistent instance buffers corrupt vertex fetches on the AMD Windows driver. Keep
    // instance data in the frame ring; large per-vertex and index buffers can still use
    // persistent storage. Compute-written storage must keep its device backing rather than upload
    // a stale CPU mirror.
    const BufferRef r = gpu_page != nullptr && attr.divisor
                            ? BufferRef{gpu_page->output.buffer, 0, gpu_page->output.size}
                            : resolve(b, attr.divisor == 0 || b.storage);
    const std::uint32_t n = out.count;

    out.inputs[n] =
        {static_cast<std::uint32_t>(a.location),
         static_cast<std::uint32_t>(attr.format),
         attr.stride,
         attr.divisor != 0 ? 1u : 0u};
    out.buffers[n] = r.buffer;
    out.offsets[n] = r.offset + attr.offset;
}

// The vertex inputs: one per attribute the program reads, up to kAttributes.
VertexInputs vertex_inputs(const Program& p, const GpuPage* gpu_page) {
    const VertexArray& va = vertex_array();
    VertexInputs out;

    // One vertex input per attribute the program reads, up to kAttributes.
    for (const CompiledProgram::Attribute& a : p.compiled.attributes) {
        // An attribute at no valid location, or past the inputs there is room for, is skipped.
        if (a.location < 0 || a.location >= kAttributes || out.count >= kAttributes) {
            continue;
        }

        const Attribute& attr = va.attributes[static_cast<std::size_t>(a.location)];
        Buffer* b = attr.enabled ? g->buffers.find(attr.buffer) : nullptr;
        const VkFormat format = attr.enabled ? attr.format : VK_FORMAT_UNDEFINED;

        // An enabled attribute with a buffer reads it; any other reads the dummy buffer's defaults.
        if (b != nullptr && format != VK_FORMAT_UNDEFINED) {
            add_buffer_input(out, a, attr, *b, gpu_page);
        } else {
            const int kind = input_kind(a.type);

            out.inputs[out.count] =
                {static_cast<std::uint32_t>(a.location),
                 static_cast<std::uint32_t>(default_input_format(kind)),
                 0u,
                 0u};
            out.buffers[out.count] = g->dummy_buffer;
            out.offsets[out.count] = kind == 0 ? kDefaultFloat : kDefaultInteger;
        }

        ++out.count;
    }

    return out;
}

// Works out the draw's material binding and program set, with their time and counts in the
// borrowed profile.
void draw_descriptors(
    const DrawContext& c,
    const DrawCall& call,
    std::span<const Sampled> samplers,
    MaterialTextures& textures,
    DrawRecord& rec
) {
    DrawSubmissionProfile* profile = c.stages->profile();
    const auto sets_before = profile ? g->submission.descriptor_sets : 0;
    const auto reuses_before = profile ? g->submission.descriptor_reuses : 0;

    // The material pages, for the programs that read them.
    if (c.p->gpu_materials) {
        material_textures(*c.p, c.t, c.reuse_sampled_images, profile, textures);
        rec.material =
            material_binding(*c.p, textures, call.gpu_page ? call.gpu_draw_count : 1, profile);
    }

    const auto descriptor_start = profile ? Clock::now() : Clock::time_point{};

    rec.set = descriptors(*c.p, samplers);

    // The descriptor time and counts go into the borrowed profile.
    if (profile) {
        profile->descriptor_lookup += Clock::now() - descriptor_start;
        ++profile->draws;
        profile->descriptor_sets += g->submission.descriptor_sets - sets_before;
        profile->descriptor_reuses += g->submission.descriptor_reuses - reuses_before;
    }
}

// Marks each storage block program `p` may write as no longer visible to graph reads: graphics
// storage descriptors can write through bindings outside the declared read set.
void invalidate_storage_writes(const Program& p) {
    // Nothing is tracked for graph reads.
    if (g->buffer_visibility.empty()) {
        return;
    }

    // Storage blocks the program may write are each marked as no longer visible to graph reads.
    for (const auto& block : p.compiled.storage) {
        const auto* buffer = !block.read_only && block.binding < kUniformBindings
                                 ? g->buffers.find(g->state.storage_bindings[block.binding])
                                 : nullptr;

        // Only a buffer with a copy of its own is tracked for graph reads.
        if (buffer && buffer->own) {
            invalidate_graph_buffer_reads(buffer->own, {0, buffer->size});
        }
    }
}

// Returns the bytes of an index of `type`.
std::uint32_t index_bytes(VkIndexType type) {
    return type == VK_INDEX_TYPE_UINT16 ? 2 : 4;
}

// The element buffer an indexed draw binds; false when there is nothing to index.
bool draw_index(const DrawCall& call, DrawIndex& out) {
    Buffer* eb = g->buffers.find(vertex_array().elements);

    // With no element buffer, or an empty one, there is nothing to index.
    if (eb == nullptr || eb->size == 0) {
        return false;
    }

    out.index = resolve(*eb);
    out.type = call.index_type;
    out.first = static_cast<std::uint32_t>(call.index_offset / index_bytes(out.type));

    return true;
}

// The compute-written command of `call`, in `out`; false when it is not a whole
// VkDrawIndexedIndirectCommand in GPU-written storage.
bool draw_indirect(const DrawCall& call, BufferRef& out) {
    // No compute-written command.
    if (!call.indirect_buffer) {
        return true;
    }

    auto* arguments = g->buffers.find(call.indirect_buffer);

    // The command must be a whole VkDrawIndexedIndirectCommand in GPU-written storage.
    if (!arguments || !arguments->storage
        || arguments->size < sizeof(VkDrawIndexedIndirectCommand)) {
        return false;
    }

    // Compute-written commands retain the same storage backing used by their dispatch.
    out = resolve(*arguments);

    return true;
}

// The bindings a GPU-driven draw is merged by.
GpuEngine::Bindings gpu_bindings_of(const DrawContext& c, const DrawRecord& rec) {
    const State& s = g->state;
    const Program& p = *c.p;
    GpuEngine::Bindings b;

    b.pipeline = rec.pipeline;
    b.descriptors = rec.set;
    b.materials = rec.material.set;
    b.dynamic_offset = static_cast<std::uint32_t>(p.uniforms_offset);

    // The opted-in draw integer is part of the bindings: draws with other values do not merge.
    if (p.draw_uniform_offset >= 0) {
        std::memcpy(&b.draw_uniform, p.uniforms.data() + p.draw_uniform_offset, 4);
    }

    b.inputs = rec.inputs.count;
    std::copy_n(rec.inputs.buffers.begin(), rec.inputs.count, b.vertices.begin());
    std::copy_n(rec.inputs.offsets.begin(), rec.inputs.count, b.offsets.begin());
    b.index = rec.index.index.buffer;
    b.index_offset = rec.index.index.offset;
    b.index_type = rec.index.type;
    std::copy_n(s.viewport, 4, b.viewport.begin());
    const auto sc = scissor_rect(c.t);

    b.scissor = {sc.offset.x, sc.offset.y, int(sc.extent.width), int(sc.extent.height)};
    std::copy_n(s.blend_colour, 4, b.blend.begin());
    b.stencil = {static_cast<unsigned>(s.stencil_ref), s.stencil_value_mask, s.stencil_write_mask};
    b.fixed = rec.fixed;

    return b;
}

// Whether the pending draws' arguments run on into this GPU-driven draw's.
bool arguments_follow(const GpuEngine& pending, const GpuPage& page, VkDeviceSize offset) {
    return pending.pending_arguments == page.arguments.buffer
           && offset == pending.pending_offset + VkDeviceSize{pending.pending_count} * 20;
}

// Whether the draw's material record follows the pending draws' records.
bool material_follows(const GpuEngine& pending, const MaterialBinding& material) {
    return material.draw == pending.pending_material_base + pending.pending_count;
}

// Counts in the borrowed profile the reasons this GPU-driven draw did not merge with the one
// before.
void count_profile_breaks(
    const DrawStages& stages,
    const DrawCall& call,
    const DrawRecord& rec,
    const GpuEngine::Bindings& after
) {
    DrawSubmissionProfile* profile = stages.profile();
    const GpuEngine& pending = g->gpu;

    submission_scope().previous_draw = true;

    // The neighbour counts only when both draws are in the profile's scope.
    if (!stages.previous_in_scope() || !pending.pending_count) {
        return;
    }

    const auto& before = pending.pending_bindings;

    ++profile->indirect_neighbors;
    profile->pipeline_breaks += before.pipeline != rec.pipeline;
    profile->descriptor_breaks += before.descriptors != rec.set;
    profile->uniform_breaks +=
        before.dynamic_offset != after.dynamic_offset || before.draw_uniform != after.draw_uniform;
    profile->geometry_breaks += before.vertices != after.vertices || before.offsets != after.offsets
                                || before.index != rec.index.index.buffer
                                || before.index_offset != rec.index.index.offset
                                || before.index_type != rec.index.type;
    profile->material_breaks += before.materials != rec.material.set
                                || (rec.material.set && !material_follows(pending, rec.material));
    profile->argument_breaks += !arguments_follow(pending, *call.gpu_page, rec.argument_offset);
}

// Counts each reason the pending batch broke at this GPU-driven draw, with stats on.
void count_batch_breaks(
    const DrawCall& call, const DrawRecord& rec, const GpuEngine::Bindings& after
) {
    GpuEngine& pending = g->gpu;
    const auto& before = pending.pending_bindings;

    const std::array<bool, 10> reasons = {
        before.pipeline != after.pipeline,
        before.descriptors != after.descriptors,
        before.dynamic_offset != after.dynamic_offset || before.draw_uniform != after.draw_uniform,
        before.vertices != after.vertices || before.offsets != after.offsets,
        before.index != after.index || before.index_offset != after.index_offset,
        before.materials != after.materials,
        before.viewport != after.viewport || before.scissor != after.scissor,
        before.blend != after.blend || before.stencil != after.stencil
            || before.fixed != after.fixed,
        !arguments_follow(pending, *call.gpu_page, rec.argument_offset),
        rec.material.set && material_follows(pending, rec.material) == false,
    };

    // One count per reason that held.
    for (std::size_t i = 0; i < pending.batch_breaks.size(); ++i) {
        pending.batch_breaks[i] += reasons[i] ? 1u : 0u;
    }
}

// Merges a GPU-driven draw with the pending indirect draws when their bindings match; true when
// it was merged and there is nothing more to record.
bool merge_gpu_draw(
    const DrawContext& c, const DrawCall& call, const DrawRecord& rec, GpuEngine::Bindings& out
) {
    out = gpu_bindings_of(c, rec);
    GpuEngine& pending = g->gpu;

    // With a profile, the reasons this draw did not merge with the one before are counted.
    if (c.stages->profile()) {
        count_profile_breaks(*c.stages, call, rec, out);
    }

    // With stats on, each reason the batch broke is counted.
    if (stats::enabled() && pending.pending_count) {
        count_batch_breaks(call, rec, out);
    }

    // The draw joins the pending ones only when one call can draw them all and nothing differs.
    if (!g->features.multiDrawIndirect || !pending.pending_count
        || pending.pending_count + call.gpu_draw_count > g->properties.limits.maxDrawIndirectCount
        || !arguments_follow(pending, *call.gpu_page, rec.argument_offset)
        || !(pending.pending_bindings == out)
        || (rec.material.set && !material_follows(pending, rec.material))) {
        return false;
    }

    pending.pending_count += call.gpu_draw_count;
    pending.pending_argument_range = call.gpu_page->indirect_range();
    pending.merged += call.gpu_draw_count;

    // Merged draws count in the profile only within its scope.
    if (c.stages->profile() && c.stages->previous_in_scope()) {
        c.stages->profile()->merged += call.gpu_draw_count;
    }

    return true;
}

// Binds into `cmd` what the draw reads: its pipeline, fixed state, sets, vertex inputs,
// viewports, blend and stencil.
void record_draw_state(VkCommandBuffer cmd, const DrawContext& c, const DrawRecord& rec) {
    const Program& p = *c.p;

    // The pipeline is bound only when it changed.
    if (rec.pipeline != g->bound_pipeline) {
        NativeCommandEncoder{cmd}.bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, rec.pipeline);
        count_command(Command::BindPipeline);
        g->bound_pipeline = rec.pipeline;
    }

    record_fixed_state(cmd, rec.dynamic_fixed, rec.fixed);
    // Sets bound with another program's layout are not trusted for this one.
    g->recorded.use_layout(p.layout);

    // The opted-in scalar is immutable command data for this draw, separate from the shared UBO.
    if (p.draw_uniform_offset >= 0) {
        NativeCommandEncoder{cmd}.push_constants(
            p.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 4, p.uniforms.data() + p.draw_uniform_offset
        );
        count_command(Command::Other);
    }

    // The program's set 0: its uniforms and textures, when it has any.
    if (rec.set != VK_NULL_HANDLE) {
        record_program_set(cmd, p, rec.set);
    }

    // The material pages and the draw's index into them, on the native material path.
    if (rec.material.set) {
        record_material(cmd, p.layout, rec.material.set, rec.material.draw);
    }

    // The vertex inputs, when the program reads any.
    if (rec.inputs.count > 0) {
        record_vertex_buffers(
            cmd, rec.inputs.count, rec.inputs.buffers.data(), rec.inputs.offsets.data()
        );
    }

    record_viewports(cmd, c.t);
    record_blend_and_stencil(cmd);
}

// Records an indexed draw into `cmd`: a compute-written command, a pending GPU-driven draw, or a
// plain indexed draw.
void record_indexed_draw(
    VkCommandBuffer cmd,
    const DrawCall& call,
    const DrawRecord& rec,
    const GpuEngine::Bindings& bindings
) {
    record_index_buffer(cmd, rec.index.index, rec.index.type);

    // A compute-written command.
    if (rec.indirect.buffer) {
        record_pipeline_command(
            cmd,
            renderer::graph::DrawIndexedIndirect{
                rec.indirect.offset, 1, sizeof(VkDrawIndexedIndirectCommand)
            },
            rec.indirect.buffer
        );
        count_command(Command::Draw);
        ++g->measures.native_draws;
        return;
    }

    // A GPU-driven draw waits, pending, for the draws that may merge with it.
    if (call.gpu_page) {
        g->gpu.pending_bindings = bindings;
        g->gpu.pending_arguments = call.gpu_page->arguments.buffer;
        g->gpu.pending_argument_range = call.gpu_page->indirect_range();
        g->gpu.pending_offset = rec.argument_offset;
        g->gpu.pending_count = call.gpu_draw_count;
        g->gpu.merged += call.gpu_draw_count - 1;
        g->gpu.pending_material_base = rec.material.draw;
        return;
    }

    record_pipeline_command(
        cmd,
        renderer::graph::DrawIndexed{
            static_cast<std::uint32_t>(call.count),
            static_cast<std::uint32_t>(call.instances),
            rec.index.first,
            call.first,
            0
        }
    );
    count_command(Command::Draw);
    ++g->measures.native_draws;
}

// Records a plain draw into `cmd`.
void record_plain_draw(VkCommandBuffer cmd, const DrawCall& call) {
    record_pipeline_command(
        cmd,
        renderer::graph::Draw{
            static_cast<std::uint32_t>(call.count),
            static_cast<std::uint32_t>(call.instances),
            static_cast<std::uint32_t>(call.first),
            0
        }
    );
    count_command(Command::Draw);
    ++g->measures.native_draws;
}

// Whether a draw into `t` can draw anything: the target has an image and an area, and the
// viewport covers a pixel.
bool target_drawable(const Target& t) {
    const State& s = g->state;

    return (t.colour != nullptr || t.depth != nullptr) && t.width > 0 && t.height > 0
           && s.viewport[2] > 0 && s.viewport[3] > 0;
}

// Whether the draw `call` into `c.t` goes ahead; an unknown program's draw becomes the full-screen
// stand-in, with `error_state` set for it. Throws std::logic_error outside a graph pass.
bool draw_allowed(
    const DrawContext& c, DrawCall& call, std::optional<ErrorDrawState>& error_state
) {
    // A target with no image or no area, or an empty viewport, takes no draw.
    if (!target_drawable(c.t)) {
        return false;
    }

    // The pass must own the valid draw before binding any native state.
    if (!graph_pipeline_active()) {
        throw std::logic_error("draw requires an owning graph pass");
    }

    // Unknown geometry cannot contribute depth. Defer its diagnostic to a writable colour pass.
    if (c.p->compiled.fallback == GraphicsFallback::Fullscreen) {
        // Without a colour write the stand-in has nowhere to show, so the draw is dropped.
        if (!graph_colour_write_allowed(c.t)) {
            return false;
        }

        error_state.emplace(g->state);
        use_stand_in(call);
    }

    return true;
}

// Works out the draw's pipeline, descriptors and buffers into `rec`, after its samplers are in
// `samplers`; false when the draw is dropped.
bool prepare_draw(
    const DrawContext& c,
    DrawCall& call,
    std::span<const Sampled> samplers,
    MaterialTextures& textures,
    DrawRecord& rec
) {
    DrawStages& stages = *c.stages;

    rec.inputs = vertex_inputs(*c.p, call.gpu_page);
    stages.end(&DrawSubmissionProfile::geometry);
    // The cull, front face, depth and stencil state, when the pipeline takes it as dynamic state.
    rec.dynamic_fixed = fixed_state_dynamic();
    rec.fixed = rec.dynamic_fixed ? fixed_state(c.t) : FixedState{};
    rec.pipeline = pipeline_for(*c.p, call.mode, c.t, rec.inputs.inputs.data(), rec.inputs.count);
    stages.end(&DrawSubmissionProfile::pipelines);

    // No pipeline could be made for this state, so the draw is dropped.
    if (rec.pipeline == VK_NULL_HANDLE) {
        return false;
    }

    draw_descriptors(c, call, samplers, textures, rec);
    stages.end(&DrawSubmissionProfile::descriptors);
    invalidate_storage_writes(*c.p);

    // An indexed draw binds the element buffer; with none there is nothing to index.
    if (call.indexed && !draw_index(call, rec.index)) {
        return false;
    }

    // A compute-written command that is not whole drops the draw.
    if (!draw_indirect(call, rec.indirect)) {
        return false;
    }

    stages.end(&DrawSubmissionProfile::geometry);

    return true;
}

// Records the prepared draw `rec` into the open pass, or merges a GPU-driven
// draw with the pending ones.
void record_draw(const DrawContext& c, const DrawCall& call, DrawRecord& rec) {
    VkCommandBuffer cmd = frame().main;
    GpuEngine::Bindings gpu_bindings;

    rec.argument_offset = (VkDeviceSize{kGpuPageGroups} + VkDeviceSize{5} * call.gpu_command) * 4;

    // A GPU-driven draw is merged with the pending indirect draws when their bindings match.
    if (call.gpu_page && merge_gpu_draw(c, call, rec, gpu_bindings)) {
        return;
    }

    gpu_flush_draws();
    record_draw_state(cmd, c, rec);

    // Indexed draws take the index buffer and one of three indexed draw forms.
    if (call.indexed) {
        record_indexed_draw(cmd, call, rec, gpu_bindings);
    } else {
        record_plain_draw(cmd, call);
    }
}

// The number of what a GPU-driven draw reads of `va` (VertexArray::mesh). The instances come from
// the draw's page, so the buffers of the per-instance attributes do not count.
std::uint64_t mesh_inputs(VertexArray& va) {
    // Worked out already.
    if (va.mesh != 0) {
        return va.mesh;
    }

    MeshInputs& known = g->mesh_inputs;
    MeshInputs::Attributes attributes = va.attributes;

    // The page stands in for the buffer of a per-instance attribute.
    for (Attribute& a : attributes) {
        a.buffer = a.divisor != 0 ? 0 : a.buffer;
    }

    const auto found =
        std::ranges::find(known.entries, attributes, [](const auto& entry) { return entry.first; });

    // The first array to read these.
    if (found == known.entries.end()) {
        // Old levels' buffers fill the list; an array keeps the number it has.
        if (known.entries.size() == MeshInputs::kCapacity) {
            known.entries.clear();
        }

        known.entries.emplace_back(attributes, ++known.last);
        va.mesh = known.last;
    } else {
        va.mesh = found->second;
    }

    return va.mesh;
}

// Whether a draw of program `p` may leave its state for the next one: a draw that writes no
// storage, whose command and indices need no work of their own.
bool keeps_state(const Program& p, const DrawCall& call) {
    return !call.indirect_buffer && fixed_state_dynamic()
           && std::ranges::all_of(p.compiled.storage, &ProgramBlock::read_only)
           && renderer::render_opt::enabled(renderer::render_opt::Opt::VkDrawStateKept);
}

// The textures bound for the material roles of `p`.
std::array<unsigned, kMaterialSamplers.size()> material_names(const Program& p) {
    std::array<unsigned, kMaterialSamplers.size()> names{};

    // Each role's unit, clamped as sampled() clamps it.
    for (const auto& material : p.material_samplers) {
        const int unit = std::clamp(p.units[material.uniform], 0, kUnits - 1);

        names[material.slot] = g->state.unit_2d[static_cast<std::size_t>(unit)];
    }

    return names;
}

// Keeps what a draw worked out for the next one.
void keep_draw(
    const DrawContext& c,
    const DrawCall& call,
    std::span<const Sampled> samplers,
    const MaterialTextures& textures,
    const DrawRecord& rec
) {
    KeptDraw& kept = kept_draw();

    kept.geometry = draw_state_changes.geometry;
    kept.textures = draw_state_changes.textures;
    kept.mesh = mesh_inputs(vertex_array());
    kept.mode = call.mode;
    kept.index_type = call.indexed ? std::optional(call.index_type) : std::nullopt;
    kept.program = c.p;
    kept.page = call.gpu_page;
    kept.target = c.t;
    kept.record = rec;
    kept.samplers.assign(samplers.begin(), samplers.end());
    kept.material_textures = textures;
    kept.names = material_names(*c.p);
    draw_state_changes.sampled_units = 0;

    // Another texture on one of these units is looked up by the next draw.
    for (const auto i : c.p->bound_samplers) {
        draw_state_changes.sampled_units |= 1u << std::clamp(c.p->units[i], 0, kUnits - 1);
    }

    kept.state = draw_state_changes.state;
}

// Brings the kept draw's vertex inputs and element buffer up to date with `call`; false when the
// pipeline reads other inputs, or there is nothing to index.
bool update_kept_inputs(KeptDraw& kept, const Program& p, DrawCall& call) {
    DrawRecord& rec = kept.record;
    const std::optional index_type = call.indexed ? std::optional(call.index_type) : std::nullopt;

    // The page and the vertex array of the last draw: only the indices it draws differ.
    if (kept.geometry == draw_state_changes.geometry && kept.page == call.gpu_page
        && kept.index_type == index_type) {
        // A plain draw has no indices.
        if (call.indexed) {
            rec.index.first =
                static_cast<std::uint32_t>(call.index_offset / index_bytes(call.index_type));
        }

        return true;
    }

    const std::uint64_t mesh = mesh_inputs(vertex_array());

    // Another mesh's buffers, or other instances: a page's, or an array's own.
    if (mesh != kept.mesh || kept.page != call.gpu_page || !call.gpu_page) {
        const VertexInputs inputs = vertex_inputs(p, call.gpu_page);

        // Another layout needs another pipeline.
        if (inputs.count != rec.inputs.count
            || std::memcmp(
                   inputs.inputs.data(), rec.inputs.inputs.data(), sizeof(Input) * inputs.count
               ) != 0) {
            return false;
        }

        rec.inputs = inputs;
    }

    // An empty element buffer has nothing to index.
    if (call.indexed && !draw_index(call, rec.index)) {
        return false;
    }

    kept.geometry = draw_state_changes.geometry;
    kept.mesh = mesh;
    kept.index_type = index_type;
    kept.page = call.gpu_page;

    return true;
}

// Draws `call` from the state the draw before it kept, working out again only what a texture, a
// material, a model or a uniform changes; false, with nothing recorded, when that state no longer
// holds.
bool draw_from_kept(Program& p, DrawCall& call, DrawStages& stages) {
    KeptDraw& kept = kept_draw();

    // Another state, or one never kept.
    if (kept.state != draw_state_changes.state || kept.program != &p || kept.mode != call.mode
        || !g->rendering || !keeps_state(p, call)) {
        return false;
    }

    const DrawContext c{
        &p,
        kept.target,
        &stages,
        renderer::render_opt::enabled(renderer::render_opt::Opt::VkSampledImageReuse)
    };
    const bool textures_changed = kept.textures != draw_state_changes.textures;

    // Other textures are looked up again.
    if (textures_changed) {
        gather_samplers(c, kept.samplers);
        stages.end(&DrawSubmissionProfile::samples);

        // One that was not ready ended the pass for its barrier: the whole path starts the next.
        if (kept.state != draw_state_changes.state || !g->rendering) {
            return false;
        }
    }

    // Another vertex layout, or nothing to index.
    if (!update_kept_inputs(kept, p, call)) {
        return false;
    }

    DrawRecord& rec = kept.record;

    stages.end(&DrawSubmissionProfile::geometry);

    // A mode was written: another pipeline, perhaps.
    if (p.key_modes_stale) {
        rec.pipeline =
            pipeline_for(p, call.mode, kept.target, rec.inputs.inputs.data(), rec.inputs.count);

        // No pipeline could be made for this state: the whole path says so and drops the draw.
        if (rec.pipeline == VK_NULL_HANDLE) {
            kept.state = 0;
            return false;
        }
    }

    stages.end(&DrawSubmissionProfile::pipelines);

    const bool uniforms_changed = p.uniforms_dirty;

    // The material pages, for the programs that read them.
    if (p.gpu_materials) {
        const auto names = material_names(p);

        // Other textures, or a uniform that says whether one of them is ready.
        if (uniforms_changed || textures_changed || names != kept.names) {
            material_textures(
                p, kept.target, c.reuse_sampled_images, stages.profile(), kept.material_textures
            );
            kept.names = names;
        }

        rec.material = material_binding(
            p, kept.material_textures, call.gpu_page ? call.gpu_draw_count : 1, stages.profile()
        );
    }

    // Other textures, or uniforms that go to the GPU again at another offset.
    if (uniforms_changed || textures_changed) {
        rec.set = descriptors(p, kept.samplers);
        kept.textures = draw_state_changes.textures;
    }

    // The draw counts as the whole path's do.
    if (stages.profile()) {
        ++stages.profile()->draws;
    }

    stages.end(&DrawSubmissionProfile::descriptors);
    ++g->measures.kept_draws;
    record_draw(c, call, rec);

    return true;
}

// Draws `call`: draw() with its inputs in one place.
void draw_call(DrawCall call) {
    require_surface_execution();

    // A draw of no vertices or no instances draws nothing.
    if (call.count <= 0 || call.instances <= 0) {
        return;
    }

    const DrawTimer timed;
    DrawStages stages;
    Program* p = g->programs.find(g->state.program);

    // Without a linked program there is nothing to draw with.
    if (p == nullptr || !p->linked) {
        return;
    }

    prepare_frame();

    // The usual draw: only its model, material or texture differs from the last one's.
    if (draw_from_kept(*p, call, stages)) {
        return;
    }

    // This draw may take up a uniform or mode change that the kept state has not seen.
    kept_draw().state = 0;

    const DrawContext c{
        p,
        target_of(g->state.draw_framebuffer),
        &stages,
        renderer::render_opt::enabled(renderer::render_opt::Opt::VkSampledImageReuse)
    };

    std::optional<ErrorDrawState> error_state;

    // A draw that cannot show is dropped.
    if (!draw_allowed(c, call, error_state)) {
        return;
    }

    validate_pipeline_draw(c.t);
    // What it samples, in the layout for sampling: moved before the drawing begins. The list is
    // the Context's, kept for its capacity (vk-draw-cache), or a vector of the draw's own.
    std::vector<Sampled> own_samplers;

    std::vector<Sampled>& samplers =
        renderer::render_opt::enabled(renderer::render_opt::Opt::VkDrawCache) ? g->scratch.samplers
                                                                              : own_samplers;

    gather_samplers(c, samplers);
    stages.end(&DrawSubmissionProfile::samples);
    DrawRecord rec;
    MaterialTextures textures{};

    // A draw whose state cannot be made is dropped.
    if (!prepare_draw(c, call, samplers, textures, rec)) {
        return;
    }

    ensure_rendering(c.t);
    record_draw(c, call, rec);

    // The next draw may start from this one's state.
    if (!error_state && keeps_state(*p, call)) {
        keep_draw(c, call, samplers, textures, rec);
    }
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): the backend's draw entry, declared in vk_internal.h with eleven inputs for its callers
void draw(
    VkPrimitiveTopology mode,
    int count,
    int instances,
    bool indexed,
    VkIndexType index_type,
    std::uintptr_t index_offset,
    int first,
    GpuPage* gpu_page,
    unsigned gpu_command,
    unsigned indirect_buffer,
    unsigned gpu_draw_count
) {
    draw_call(
        {mode,
         count,
         instances,
         indexed,
         index_type,
         index_offset,
         first,
         gpu_page,
         gpu_command,
         indirect_buffer,
         gpu_draw_count}
    );
}

#include "polaris/backends/vulkan/draw/gpu_draw.inc"

}  // namespace openrac::vk::detail
