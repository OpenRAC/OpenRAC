// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Enhanced compute graph execution.

#include "polaris/enhanced/renderer/compute_graph.h"

#include <utility>

#include "polaris/backends/vulkan/graph/graph_execution.h"

namespace openrac::enhanced {
namespace {
namespace graph = renderer::graph;
// Every shader stage may consume masks and cached lighting after these compute dispatches.
constexpr graph::Stage kShaders =
    graph::Stage::VertexShader | graph::Stage::FragmentShader | graph::Stage::ComputeShader;

// Declares whole overwritten outputs and captures inputs from the bound shader descriptors.
Result<graph::Pass> compute_pass(
    vk::GraphExecution& execution,
    std::string_view name,
    std::span<const ComputeOutput> outputs,
    ComputeInputs inputs
) {
    auto pass = execution.make_pass(name);

    // Output allocations stay stable through synchronous recording.
    for (const auto& output : outputs) {
        const auto handle = execution.import_buffer(
            "compute output",
            output.buffer,
            vk::InitialContents::Discard,
            output.track_shader_reads ? vk::BufferVisibility::TrackShaderReads
                                      : vk::BufferVisibility::Conservative
        );

        // A transient or missing output cannot be written through a graph import.
        if (!handle) {
            return unexpected(handle.error());
        }

        pass.buffers.push_back(
            {*handle,
             {0, output.bytes},
             {graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::Buffer}}
        );
    }

    // Combined shortlist kernels declare image samplers that their shortlist branch never reads.
    auto capture = vk::ComputeInputs::All;

    if (inputs == ComputeInputs::UniformBlocks) {
        capture = vk::ComputeInputs::UniformBlocks;
    } else if (inputs == ComputeInputs::WithReadOnlyStorage) {
        capture = vk::ComputeInputs::WithReadOnlyStorage;
    }

    const auto captured = execution.capture_compute_reads(pass, capture);

    // Invalid descriptors must fail before the output dispatch is recorded.
    if (!captured) {
        return unexpected(captured.error());
    }

    return pass;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): six parameters, a public API with defaults
bool run_compute_graph(
    std::string_view name,
    std::span<const ComputeOutput> outputs,
    const std::function<void()>& record,
    std::string& error,
    ComputeInputs inputs,
    SampledInputExports sampled_exports
) {
    vk::GraphExecution execution;
    auto pass = compute_pass(execution, name, outputs, inputs);

    // Reject the declaration before invoking the borrowed callback.
    if (!pass) {
        error = pass.error().message;
        return false;
    }

    auto consumers = execution.make_pass(name);

    consumers.name.append(" consumers");
    graph::shader_read_export(consumers, *pass, kShaders);

    // Sampled inputs can carry on from the pass before.
    if (sampled_exports == SampledInputExports::Continuation) {
        // Each image carries on.
        for (auto& image : consumers.images) {
            image.continuation = true;
        }
    }

    execution.add_pass(std::move(*pass));
    execution.add_pass(std::move(consumers));
    // The executor calls this on the render thread before returning.
    const auto result =
        execution.run([&](unsigned) { record(); }, graph::PlanCache::Imports::Rebind);

    // Compilation and recording errors leave the caller on its existing lighting fallback.
    if (!result) {
        error = result.error().message;
        return false;
    }

    return true;
}
}  // namespace openrac::enhanced
