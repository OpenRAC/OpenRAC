// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The draws of polaris/gpu carried out with Vulkan (gpu_backend.h).
//
// Renderers that still set their state piece by piece share the backend's State with these draws.
// A draw therefore starts from a clean State, fills in what it says, and the State that was there
// before comes back after the last one.

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "polaris/backends/vulkan/draw/gpu_backend.h"
#include "polaris/backends/vulkan/draw/gpu_native.h"
#include "polaris/backends/vulkan/draw/gpu_state.h"
#include "polaris/backends/vulkan/pipelines/programs.h"
#include "polaris/backends/vulkan/pipelines/shader_compiler.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/gpu/draw.h"

namespace openrac::renderer::gpu::vulkan {
namespace {

using vk::detail::draw_state_changes;
using vk::detail::g;
using vk::detail::Program;
using vk::detail::State;

// Makes `geometry` what the next draws read. The State names no vertex array, so they read the
// backend's own one.
void read_from(const Geometry& geometry) {
    vk::detail::VertexArray inputs;

    // A draw without buffers has no inputs.
    if (geometry.layout != nullptr) {
        // Each value of a vertex goes to its place in the shader.
        for (const VertexField& field : geometry.layout->fields) {
            inputs.attributes[field.location] =
                native(field, geometry.vertices->id(), geometry.layout->stride);
        }
    }

    inputs.elements = geometry.indices != nullptr ? geometry.indices->id() : 0;
    vk::detail::vertex_array() = inputs;
    ++draw_state_changes.geometry;
}

// Keeps what `state` draws or clears inside `area`.
void set_scissor(State& state, const Rect& area) {
    state.scissor_test = true;
    state.scissor[0] = area.x;
    state.scissor[1] = area.y;
    state.scissor[2] = area.width;
    state.scissor[3] = area.height;
}

// Makes `state` work on the stencil as `stencil` says.
void set_stencil(State& state, Stencil stencil) {
    state.stencil_test = stencil != Stencil::Unused;

    // A count changes it, a test only reads it.
    switch (stencil) {
        case Stencil::Unused:
            break;
        case Stencil::CountVolumes:
            state.stencil_back.dpfail = VK_STENCIL_OP_INCREMENT_AND_WRAP;
            state.stencil_front.dpfail = VK_STENCIL_OP_DECREMENT_AND_WRAP;
            break;
        case Stencil::WhereCounted:
            state.stencil_func = VK_COMPARE_OP_NOT_EQUAL;
            state.stencil_write_mask = 0;
            break;
    }
}

// Returns the State `draw` asks for, into part `viewport` of `framebuffer`.
State state_of(unsigned framebuffer, const Rect& viewport, const Draw& draw) {
    State state;

    state.draw_framebuffer = framebuffer;
    state.program = draw.program->id();
    state.blend = draw.blend != kReplace;
    state.blend_src_rgb = native(draw.blend.source);
    state.blend_dst_rgb = native(draw.blend.target);
    state.blend_src_a = native(draw.blend.source_alpha);
    state.blend_dst_a = native(draw.blend.target_alpha);
    state.blend_equation = native(draw.blend.op);
    state.blend_colour[3] = draw.blend_constant;
    // The backend writes depth only while it tests it.
    state.depth_test = draw.depth != Compare::Always || draw.depth_write;
    state.depth_func = native(draw.depth);
    state.depth_mask = draw.depth_write;
    state.colour_mask[0] = (draw.channels & kRed) != 0;
    state.colour_mask[1] = (draw.channels & kGreen) != 0;
    state.colour_mask[2] = (draw.channels & kBlue) != 0;
    state.colour_mask[3] = (draw.channels & kAlpha) != 0;
    state.viewport[0] = viewport.x;
    state.viewport[1] = viewport.y;
    state.viewport[2] = viewport.width;
    state.viewport[3] = viewport.height;

    // Without one the whole viewport is drawn into.
    if (draw.scissor) {
        set_scissor(state, *draw.scissor);
    }

    set_stencil(state, draw.stencil);

    std::ranges::copy(draw.textures, state.unit_2d.begin());
    std::ranges::transform(draw.samplers, state.unit_sampler.begin(), name_of);

    return state;
}

}  // namespace

std::optional<std::size_t> VulkanBackend::constant_place(
    unsigned program, std::string_view name, std::size_t size
) const {
    const Program& p = *g->programs.find(program);
    const auto found = std::ranges::find(p.compiled.uniforms, name, &vk::ProgramUniform::name);

    // Samplers have no place in the block.
    if (found == p.compiled.uniforms.end() || found->offset < 0) {
        return std::nullopt;
    }

    const int element = vk::glsl::element_bytes(found->type);

    // An array in the struct has no gaps, so its elements must have none in the block.
    if (static_cast<std::size_t>(element * found->array_size) != size
        || (found->array_size > 1 && found->array_stride != element)) {
        return std::nullopt;
    }

    return static_cast<std::size_t>(found->offset);
}

int VulkanBackend::place_of(unsigned program, const char* name) const {
    return vk::detail::uniform_location(program, name);
}

void VulkanBackend::set_constant(unsigned program, int place, std::span<const std::byte> values) {
    vk::detail::set_uniform(*g->programs.find(program), place, values);
}

void VulkanBackend::record_draws(
    unsigned framebuffer, const Rect& viewport, std::span<const Draw> draws
) {
    const KeptState kept;
    const Geometry* geometry = nullptr;

    // Each draw says all it needs.
    for (const Draw& draw : draws) {
        g->state = state_of(framebuffer, viewport, draw);
        ++draw_state_changes.state;

        // Draws that follow each other mostly read the same buffers.
        if (geometry == nullptr || *geometry != draw.geometry) {
            geometry = &draw.geometry;
            read_from(*geometry);
        }

        Program& program = *g->programs.find(draw.program->id());

        // The bytes go to the uniforms' block, and only a change makes a new copy for the GPU.
        for (const ConstantRun& run : draw.program->constants()) {
            vk::detail::write_constants(
                program, run.to, draw.constants.subspan(run.from, run.size)
            );
        }

        const bool indexed = draw.geometry.indices != nullptr;
        const bool wide = draw.geometry.index_type == IndexType::Bits32;

        vk::detail::draw(
            native(draw.topology),
            static_cast<int>(draw.count),
            1,
            indexed,
            native(draw.geometry.index_type),
            indexed ? static_cast<std::uintptr_t>(draw.first) * (wide ? 4 : 2) : 0,
            indexed ? draw.base_vertex : static_cast<int>(draw.first)
        );
    }
}

void VulkanBackend::clear_stencil(unsigned framebuffer, const Rect& area) {
    const KeptState kept;

    g->state = State{};
    g->state.draw_framebuffer = framebuffer;
    set_scissor(g->state, area);
    vk::detail::prepare_frame();
    vk::detail::clear(VK_IMAGE_ASPECT_STENCIL_BIT);
}

void VulkanBackend::clear_whole(
    unsigned framebuffer, const std::array<float, 4>& colour, std::optional<float> depth
) {
    const KeptState kept;

    g->state = State{};
    g->state.draw_framebuffer = framebuffer;
    g->state.clear_depth = depth.value_or(0.0f);
    std::ranges::copy(colour, g->state.clear_colour);
    vk::detail::prepare_frame();
    vk::detail::clear(VK_IMAGE_ASPECT_COLOR_BIT | (depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u));
}

}  // namespace openrac::renderer::gpu::vulkan
