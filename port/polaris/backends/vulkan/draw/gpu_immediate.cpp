// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The target, the draw state, the inputs and the draws of record() callbacks (polaris/gpu/target.h,
// draw_state.h, vertex_inputs.h and submit.h) carried out with Vulkan. They live in the backend's
// State until the next draw reads them.

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include "polaris/backends/vulkan/draw/gpu_backend.h"
#include "polaris/backends/vulkan/draw/gpu_native.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/renderer.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::renderer::gpu::vulkan {

namespace {

using vk::detail::draw_state_changes;
using vk::detail::g;
using vk::detail::State;

// Sets `field`, a state draws read, and counts the change when it is one.
template <typename Field>
void set(Field& field, std::type_identity_t<Field> value) {
    // Renderers mostly set what is set already.
    if (field != value) {
        field = value;
        ++draw_state_changes.state;
    }
}

// Sets the rectangle `field` to `area`.
void set_rectangle(int (&field)[4], const Rect& area) {
    set(field[0], area.x);
    set(field[1], area.y);
    set(field[2], area.width);
    set(field[3], area.height);
}

// Returns the depth and stencil aspects of `pictures`.
VkImageAspectFlags depth_aspects(std::uint8_t pictures) {
    return ((pictures & kDepth) != 0 ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u)
           | ((pictures & kStencil) != 0 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
}

// Returns the aspects of `pictures`.
VkImageAspectFlags aspects(std::uint8_t pictures) {
    return depth_aspects(pictures) | ((pictures & kColour) != 0 ? VK_IMAGE_ASPECT_COLOR_BIT : 0u);
}

}  // namespace

// ---- The target ----

void VulkanBackend::set_framebuffer(unsigned framebuffer) {
    set(g->state.draw_framebuffer, framebuffer);
    g->state.read_framebuffer = framebuffer;
}

void VulkanBackend::set_area(const Rect& area) {
    set_rectangle(g->state.viewport, area);
}

void VulkanBackend::keep_inside(const std::optional<Rect>& area) {
    set(g->state.scissor_test, area.has_value());

    // Without one the last area does not matter.
    if (area) {
        set_rectangle(g->state.scissor, *area);
    }
}

unsigned VulkanBackend::target_framebuffer() const {
    return g->state.draw_framebuffer;
}

Rect VulkanBackend::target_area() const {
    const int (&area)[4] = g->state.viewport;

    return {area[0], area[1], area[2], area[3]};
}

int VulkanBackend::samples_of(unsigned framebuffer) const {
    return static_cast<int>(vk::detail::target_of(framebuffer).samples);
}

void VulkanBackend::attach_depth(unsigned framebuffer, unsigned texture) {
    vk::detail::Framebuffer& target = *g->framebuffers.find(framebuffer);

    target.depth_texture = texture;
    target.depth_renderbuffer = 0;
    ++draw_state_changes.state;
}

void VulkanBackend::clear(const Clear& values) {
    State& state = g->state;

    const std::uint8_t pictures = (values.colour ? kColour : 0) | (values.depth ? kDepth : 0)
                                  | (values.stencil ? kStencil : 0);

    // Every channel and the depth are written, whatever the last draw did.
    const std::array channels = std::to_array(state.colour_mask);
    const bool depth_mask = std::exchange(state.depth_mask, true);

    std::ranges::fill(state.colour_mask, true);
    std::ranges::copy(values.colour.value_or(std::array<float, 4>{}), state.clear_colour);
    state.clear_depth = values.depth.value_or(0.0f);
    state.clear_stencil = 0;
    vk::detail::prepare_frame();
    vk::detail::clear(aspects(pictures));
    std::ranges::copy(channels, state.colour_mask);
    state.depth_mask = depth_mask;
    ++draw_state_changes.state;
}

void VulkanBackend::drop(unsigned framebuffer, std::uint8_t pictures) {
    ++draw_state_changes.state;
    vk::detail::discard_attachments(
        vk::detail::target_of(framebuffer), (pictures & kColour) != 0, depth_aspects(pictures)
    );
}

void VulkanBackend::copy(const Copy& what) {
    const Rect& from = what.source;
    const Rect& to = what.place;

    ++draw_state_changes.state;
    vk::detail::copy_pictures(
        what.from,
        what.to,
        {from.x,
         from.y,
         from.x + from.width,
         from.y + from.height,
         to.x,
         to.y,
         to.x + to.width,
         to.y + to.height},
        aspects(what.pictures),
        what.smooth ? VK_FILTER_LINEAR : VK_FILTER_NEAREST
    );
}

// ---- The draw state ----

void VulkanBackend::set_draw_state(const DrawState& wanted) {
    State& state = g->state;
    const Blend& blend = wanted.blend;

    set(state.blend, blend != kReplace);
    set(state.blend_src_rgb, native(blend.source));
    set(state.blend_dst_rgb, native(blend.target));
    set(state.blend_src_a, native(blend.source_alpha));
    set(state.blend_dst_a, native(blend.target_alpha));
    set(state.blend_equation, native(blend.op));

    // The constant's and the target's four channels.
    for (int channel = 0; channel < 4; ++channel) {
        set(state.blend_colour[channel], wanted.blend_constant[channel]);
        set(state.colour_mask[channel], (wanted.channels >> channel & 1) != 0);
    }

    // The backend writes depth only while it tests it.
    set(state.depth_test, wanted.depth != Compare::Always || wanted.depth_write);
    set(state.depth_func, native(wanted.depth));
    set(state.depth_mask, wanted.depth_write);
    set(state.cull, wanted.cull != Cull::None);
    set(state.cull_face,
        wanted.cull == Cull::Front ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT);
    set(state.stencil_test, false);
}

void VulkanBackend::set_depth_clamp(bool on) {
    set(g->state.depth_clamp, on);
}

void VulkanBackend::set_precise_depth(bool on) {
    set(g->state.clip_zero_to_one, on);
}

void VulkanBackend::set_wireframe(bool on) {
    set(g->state.wireframe, on);
}

// ---- The inputs ----

unsigned VulkanBackend::make_inputs() {
    return g->vertex_arrays.add();
}

void VulkanBackend::write_inputs(
    unsigned name, std::span<const VertexStream> streams, unsigned indices
) {
    vk::detail::VertexArray inputs;

    // Each buffer brings some of the shader's inputs.
    for (const VertexStream& stream : streams) {
        // Each field goes to its place in the shader.
        for (const VertexField& field : stream.layout.fields) {
            vk::detail::Attribute input = native(field, stream.buffer, stream.layout.stride);

            input.offset += stream.start;
            input.divisor = stream.per_instance ? 1 : 0;
            inputs.attributes[field.location] = input;
        }
    }

    inputs.elements = indices;
    *g->vertex_arrays.find(name) = inputs;
    ++draw_state_changes.geometry;
}

void VulkanBackend::free_inputs(unsigned inputs) {
    g->vertex_arrays.erase(inputs);

    // The draws that follow read none.
    if (g->state.vertex_array == inputs) {
        g->state.vertex_array = 0;
    }

    ++draw_state_changes.geometry;
}

void VulkanBackend::use_inputs(unsigned inputs) {
    draw_state_changes.geometry += inputs != g->state.vertex_array ? 1u : 0u;
    g->state.vertex_array = inputs;
}

void VulkanBackend::use_indices(unsigned indices) {
    ++draw_state_changes.geometry;
    vk::detail::vertex_array().elements = indices;
}

// ---- The draws ----

void VulkanBackend::draw_vertices(
    Topology topology, unsigned first, unsigned count, unsigned instances
) {
    vk::detail::draw(
        native(topology),
        static_cast<int>(count),
        static_cast<int>(instances),
        false,
        VK_INDEX_TYPE_UINT16,
        0,
        static_cast<int>(first)
    );
}

void VulkanBackend::draw_indices(
    unsigned first, unsigned count, IndexType type, unsigned instances
) {
    vk::detail::draw(
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        static_cast<int>(count),
        static_cast<int>(instances),
        true,
        native(type),
        static_cast<std::uintptr_t>(first) * (type == IndexType::Bits32 ? 4 : 2),
        0
    );
}

void VulkanBackend::dispatch(unsigned x, unsigned y, unsigned z) {
    ++draw_state_changes.state;
    vk::detail::dispatch_compute(x, y, z);
}

void VulkanBackend::finish_writes() {
    ++draw_state_changes.state;
    vk::detail::memory_barrier();
}

void VulkanBackend::prepare_enhanced(bool on) {
    vk::prewarm_enhanced(on);
}

float VulkanBackend::prepare_draws(double seconds, Prepare wanted) {
    return vk::finish_pipelines(seconds, wanted == Prepare::Everything);
}

bool VulkanBackend::wants_programs() const {
    return vk::detail::programs_wait();
}

void VulkanBackend::programs_made() {
    vk::detail::settle_programs();
}

}  // namespace openrac::renderer::gpu::vulkan
