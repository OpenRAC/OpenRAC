// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Compute work: its images made ready, its dispatch and its barriers.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>
#include <volk.h>

#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/backends/vulkan/graph/graph_pipeline.h"
#include "polaris/backends/vulkan/graph/prepared_dispatch.h"
#include "polaris/backends/vulkan/graph/surface_batch.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk::detail {

void record_prepared_dispatch(const PreparedDispatch& packet) {
    NativeCommandEncoder{frame().main}
        .bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, packet.pipeline);
    count_command(Command::BindPipeline);
    const auto dynamic_offset = packet.uniform_offset;

    NativeCommandEncoder{frame().main}.bind_descriptor_sets(
        VK_PIPELINE_BIND_POINT_COMPUTE,
        packet.layout,
        0,
        1,
        &packet.descriptors,
        packet.dynamic_uniforms ? 1u : 0u,
        packet.dynamic_uniforms ? &dynamic_offset : nullptr
    );
    count_command(Command::BindDescriptors);
    record_pipeline_command(frame().main, packet.command);
    count_command(Command::Dispatch);
    note_buffer_write();  // its storage blocks
    g->bound_pipeline = VK_NULL_HANDLE;
}

namespace {

// Resolves each bound sampler of compute program `p` into the scratch's compute samplers, and
// returns them.
std::vector<Sampled>& compute_samplers(const Program& p) {
    auto& samplers = g->scratch.compute_samplers;

    samplers.clear();
    const bool metadata_only = compute_metadata_only();

    // Resolve each bound sampler of the program.
    for (std::size_t i = 0; i < p.compiled.uniforms.size(); ++i) {
        const auto& u = p.compiled.uniforms[i];

        // Samplers with no binding are not used by the shader.
        if (!u.sampler || u.binding < 0) {
            continue;
        }

        auto sm = sampled(p, i, metadata_only);

        validate_compute_sampler(sm);
        samplers.push_back(sm);
    }

    return samplers;
}

// Fills `storage` with the buffers of compute program `p`'s storage blocks, each read at its
// binding (or the dummy buffer), checked, and turned into the binding the dispatch uses.
void compute_storage(const Program& p, std::array<BufferRef, kUniformBindings>& storage) {
    const std::size_t count = p.compiled.storage.size();

    // The storage bindings must fit the fixed array.
    if (count > storage.size()) {
        throw std::runtime_error("compute shader exceeds the storage binding limit");
    }

    // Each storage block reads the buffer at its binding.
    for (std::size_t index = 0; index < count; ++index) {
        const auto& block = p.compiled.storage[index];

        auto* bound = block.binding >= 0 && block.binding < kUniformBindings
                          ? g->buffers.find(g->state.storage_bindings[block.binding])
                          : nullptr;
        storage[index] = bound ? resolve(*bound) : dummy_buffer_ref();
    }

    validate_compute_outputs(std::span(storage).first(count));

    // Each storage binding is turned into the one the dispatch uses.
    for (std::size_t index = 0; index < count; ++index) {
        storage[index] = compute_storage_binding(p.compiled.storage[index], storage[index]);
    }
}

// Makes each image of `samplers` readable by the shader; with a collector the shared plan supplies
// the transitions after all dispatch bindings are frozen.
void prepare_compute_images(const std::vector<Sampled>& samplers, bool collecting) {
    // Each sampled image must be readable by the shader.
    for (const auto& sm : samplers) {
        // Texel buffer samplers have no image.
        if (!sm.image) {
            continue;
        }

        // The shared plan supplies transitions after all dispatch bindings are frozen.
        if (!collecting) {
            // The image moves to shader-read layout before the dispatch.
            if (!image_has_layout(*sm.image, sm.range, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)) {
                barrier(frame().main, *sm.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }

            record_sampled_image_access(sm, renderer::graph::Stage::ComputeShader);
        }

        sm.image->touched = g->recording;
    }
}

}  // namespace

void dispatch_compute(unsigned x, unsigned y, unsigned z) {
    const auto& limits = g->properties.limits.maxComputeWorkGroupCount;

    // Reject oversized grids before recording an invalid dispatch for any enhanced pass.
    if (x > limits[0] || y > limits[1] || z > limits[2]) {
        refuse(Refusal::Size);
        return;
    }

    const bool collecting = collecting_surface_chain();
    auto* p = g->programs.find(g->state.program);

    // A dispatch needs a linked compute program and a non-empty group count.
    if (!p || !p->linked || !p->compute_pipeline || !x || !y || !z) {
        return;
    }

    // A collector freezes dispatch packets for its compiled pass to record later.
    if (!collecting && !graph_pipeline_active()) {
        throw std::logic_error("compute dispatch requires an owning graph pass");
    }

    prepare_frame();
    end_rendering(PassEnd::Compute);
    const auto& samplers = compute_samplers(*p);
    std::array<BufferRef, kUniformBindings> storage;

    compute_storage(*p, storage);
    PreparedDispatch packet{
        p->compute_pipeline, p->layout, VK_NULL_HANDLE, 0, p->dynamic_uniforms, {{x, y, z}}
    };

    prepare_compute_images(samplers, collecting);

    packet.descriptors =
        descriptors(*p, samplers, std::span(storage).first(p->compiled.storage.size()));
    packet.uniform_offset = static_cast<std::uint32_t>(p->uniforms_offset);

    // Without a collector, preserve immediate native recording.
    if (!collect_surface_dispatch(packet)) {
        record_prepared_dispatch(packet);
    }
}

void memory_barrier() {
    require_surface_execution();
    prepare_frame();
    end_rendering(PassEnd::Barrier);

    // Shader writes (compute's, the only shaders that write) before every later use of what they
    // wrote: shader and uniform reads, vertices and indices, indirect arguments, copies (the R-08
    // table). The reference path: every stage.
    const bool tight = renderer::render_opt::enabled(renderer::render_opt::Opt::VkTightSync);

    const VkPipelineStageFlags shaders = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                                         | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                         | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    const VkPipelineStageFlags source = tight ? shaders : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

    const VkPipelineStageFlags destination = tight ? shaders | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT
                                                         | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT
                                                         | VK_PIPELINE_STAGE_TRANSFER_BIT
                                                   : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};

    b.srcAccessMask =
        VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    b.dstAccessMask =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT;

    // The narrow form also names the reads the reference path's every-stage scope covered.
    if (tight) {
        b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        b.dstAccessMask |= VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT
                           | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    }

    NativeCommandEncoder{frame().main}
        .pipeline_barrier(source, destination, 0, 1, &b, 0, nullptr, 0, nullptr);
    count_barrier(source, destination, "compute writes");
}

}  // namespace openrac::vk::detail
