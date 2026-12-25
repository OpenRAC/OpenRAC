// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadow phases of shadow_graph.h: shadow graph phases, importing current attachment and
// sampler states.

#include "polaris/features/scene/shadow_graph.h"

#include <string>
#include <utility>

#include "polaris/backends/vulkan/graph/graph_execution.h"
#include "polaris/gpu/device.h"

namespace openrac::scene {
namespace {
namespace graph = renderer::graph;
// Early lighting and fallback material shaders can sample any completed shadow map.
constexpr graph::Stage kShaders =
    graph::Stage::VertexShader | graph::Stage::FragmentShader | graph::Stage::ComputeShader;

// Declares depth testing against clear or retained contents, leaving physical clears to the
// callback.
graph::Pass depth_write(
    vk::GraphExecution& execution, std::string_view name, graph::ImageHandle depth, bool clear
) {
    auto pass = execution.make_pass(name);

    pass.images.push_back(
        {depth,
         {graph::Aspect::Depth},
         {graph::Stage::DepthTests, graph::Access::ReadWrite, graph::Layout::DepthAttachment},
         clear ? graph::Load::Clear : graph::Load::Preserve}
    );

    return pass;
}

// Keeps cached copies transfer-ready and all lighting maps readable by every shader stage.
graph::State consumer_state(ShadowDepthConsumer consumer) {
    // Static caches feed the depth copy before any lighting sampler consumes their contents.
    if (consumer == ShadowDepthConsumer::Copy) {
        return {graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource};
    }

    return {kShaders, graph::Access::Read, graph::Layout::Sampled};
}

// Declares complete source/destination image accesses for the unchanged depth copy command.
graph::Pass depth_copy(graph::ImageHandle source, graph::ImageHandle destination) {
    return {
        "static shadow depth copy",
        {{source,
          {graph::Aspect::Depth},
          {graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource}},
         {destination,
          {graph::Aspect::Depth},
          {graph::Stage::Transfer, graph::Access::Write, graph::Layout::TransferDestination}}}
    };
}
}  // namespace

Result<void> shadow_depth_pass(
    std::string_view name,
    unsigned framebuffer,
    ShadowDepthContents contents,
    const std::function<void()>& record,
    ShadowDepthConsumer consumer
) {
    // It sees what the last pass wrote without being told.
    if (!renderer::gpu::limits().ordered_passes) {
        record();
        return {};
    }

    const bool clear = contents == ShadowDepthContents::Clear;
    vk::GraphExecution execution;

    const auto depth = execution.import_attachment(
        name,
        framebuffer,
        graph::Aspect::Depth,
        clear ? vk::InitialContents::Discard : vk::InitialContents::Preserve
    );

    // Missing or undefined preserved depth cannot satisfy this phase before any callback.
    if (!depth) {
        return unexpected(depth.error());
    }

    auto write = depth_write(execution, name, *depth, clear);

    write.separate = contents == ShadowDepthContents::PreserveSeparate;
    execution.add_pass(std::move(write));
    auto boundary = execution.make_pass(name);

    boundary.name.append(" consumers");
    boundary.images.push_back({*depth, {graph::Aspect::Depth}, consumer_state(consumer)});
    boundary.kind = graph::PassKind::Export;
    execution.add_pass(std::move(boundary));

    // Copy the callback; its explicit captures survive through an enclosing shared plan.
    return execution.run_prepared(record);
}

Result<void> shadow_depth_copy(
    unsigned source,
    unsigned destination,
    const std::function<void()>& record,
    bool preserve_destination
) {
    // It sees what the last pass wrote without being told.
    if (!renderer::gpu::limits().ordered_passes) {
        record();
        return {};
    }

    // The copy waits for what wrote its source and target; the draws after it wait for the copy.
    vk::GraphExecution execution;

    const auto from =
        execution.import_attachment("static shadow copy source", source, graph::Aspect::Depth);
    const auto to = execution.import_attachment(
        "shadow atlas copy target",
        destination,
        graph::Aspect::Depth,
        preserve_destination ? vk::InitialContents::Preserve : vk::InitialContents::Discard
    );

    // Both complete depth allocations must exist before recording a transfer.
    if (!from || !to) {
        return unexpected(!from ? from.error() : to.error());
    }

    auto transfer = depth_copy(*from, *to);

    // A partial copy leaves the other views' depth as it is.
    transfer.images.back().partial_write = preserve_destination;

    execution.add_pass(std::move(transfer));
    execution.add_pass(
        {"shadow atlas attachment",
         {{*to,
           {graph::Aspect::Depth},
           {graph::Stage::DepthTests, graph::Access::Read, graph::Layout::DepthAttachment}}},
         {},
         graph::PassKind::Export}
    );

    // The copied transfer callback records on the owning thread after its shared dependencies.
    return execution.run_prepared(record);
}

Result<void> shadow_depth_ready(unsigned framebuffer, const std::function<void()>& record) {
    // The passes before it have run already.
    if (!renderer::gpu::limits().ordered_passes) {
        record();
        return {};
    }

    // Final cleanup follows shadow writers and composition without declaring another depth writer.
    vk::GraphExecution execution;

    const auto depth =
        execution.import_attachment("completed shadow atlas", framebuffer, graph::Aspect::Depth);

    // A completion callback cannot advertise an unavailable atlas to lighting.
    if (!depth) {
        return unexpected(depth.error());
    }

    auto completion = execution.make_pass("shadow atlas completion");

    completion.images.push_back(
        {*depth, {graph::Aspect::Depth}, {kShaders, graph::Access::Read, graph::Layout::Sampled}}
    );
    execution.add_pass(std::move(completion));

    // The copied callback owns its bookkeeping snapshots until the enclosing plan finishes.
    return execution.run_prepared(record);
}
}  // namespace openrac::scene
