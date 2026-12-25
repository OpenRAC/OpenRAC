// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The active pass contract and its native pipeline recording boundary.
#pragma once

#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/graph/command_buffer.h"
#include "polaris/core/graph/recording_scope.h"

namespace openrac::vk::detail {
struct GraphBinding;

// Returns whether a compiled graph pass is being recorded on this thread.
[[nodiscard]] bool graph_pipeline_active();
// A viewport diagnostic may write only an attachment declared writable by the owning pass.
[[nodiscard]] bool graph_colour_write_allowed(const Target& target);
// Returns whether the pass being recorded writes to `command`: its target stream, or the frame's
// main command buffer when it has none.
[[nodiscard]] bool graph_pipeline_records(VkCommandBuffer command);

// Exposes a dispatch's declarations during descriptor preparation without authorizing GPU work.
class ComputeBindingScope {
public:
    // Makes `pass` and its `bindings` the compute declarations checked on this thread.
    ComputeBindingScope(const renderer::graph::Pass& pass, std::span<const GraphBinding> bindings);
    // Restores the scope that was active before this one.
    ~ComputeBindingScope();
    ComputeBindingScope(const ComputeBindingScope&) = delete;
    ComputeBindingScope& operator=(const ComputeBindingScope&) = delete;

    const renderer::graph::Pass& pass;             // The dispatch's declaration.
    const std::span<const GraphBinding> bindings;  // The graph's bindings, by resource index.

private:
    const ComputeBindingScope* m_previous;  // The enclosing scope, or null.
};

// Returns whether the compute pass being prepared reads only uniform blocks.
[[nodiscard]] bool compute_metadata_only();
// Throws when the compute pass being prepared samples an image or range it did not declare.
void validate_compute_sampler(const Sampled& sampled);
// Throws when a bindless material sample is not declared by the active pass, or reads contents
// nothing has written.
void validate_material_sampler(const Sampled& sampled);
// Throws when the compute pass being prepared declares a write to a buffer `storage` does not bind.
void validate_compute_outputs(std::span<const BufferRef> storage);
// Returns the storage binding of `block` for the compute pass being prepared. Throws when the
// pass's declared ranges for `buffer` do not cover the block or lack the access it needs.
[[nodiscard]] BufferRef compute_storage_binding(const ProgramBlock& block, BufferRef buffer);
// Throws when the active graph pass does not declare this access to `range` of `image`. Outside a
// graph pass any access is allowed.
void validate_graph_image_access(
    const Image& image,
    renderer::graph::ImageRange range,
    renderer::graph::State state,
    bool partial_write
);
// Throws when the active graph pass does not declare this access to `range` of `buffer`. Outside a
// graph pass any access is allowed.
void validate_graph_buffer_access(
    VkBuffer buffer, renderer::graph::BufferRange range, renderer::graph::State state
);

// Valid only while the executor is recording one compiled pass on this thread.
class GraphPipelineScope {
public:
    // Makes `pass` the pass being recorded on this thread. Throws when `pass` is not the one the
    // graph compiled as `scheduled`.
    GraphPipelineScope(
        const renderer::graph::Pass& pass,
        std::span<const GraphBinding> bindings,
        const renderer::graph::PlannedPass& scheduled,
        VkCommandBuffer target = VK_NULL_HANDLE
    );
    // Restores the pass that was being recorded before this one.
    ~GraphPipelineScope();
    GraphPipelineScope(const GraphPipelineScope&) = delete;
    GraphPipelineScope& operator=(const GraphPipelineScope&) = delete;

    const renderer::graph::Pass& pass;             // The pass's declaration.
    const std::span<const GraphBinding> bindings;  // The graph's bindings, by resource index.
    const VkCommandBuffer target;  // Null follows the main stream, including deferred secondaries.
    const std::uint64_t material_scope;  // Marks the images already checked in this pass.

private:
    renderer::graph::RecordingScope m_commands;  // The boundary native GPU work requires.
    const GraphPipelineScope* m_previous;        // The enclosing scope, or null.
};

// The native target and argument buffer have already been bound by the backend.
void record_pipeline_command(
    VkCommandBuffer buffer,
    const renderer::graph::PipelineCommand& command,
    VkBuffer indirect = VK_NULL_HANDLE,
    std::optional<renderer::graph::BufferRange> generated_arguments = std::nullopt
);
// Throws when the draw's attachments or its colour, depth and stencil use are not what the active
// pass declares. Outside a graph pass it checks nothing.
void validate_pipeline_draw(const Target& target);
// Checks only the aspects cleared after masks are applied.
void validate_pipeline_clear(const Target& target, VkImageAspectFlags aspects);
}  // namespace openrac::vk::detail
