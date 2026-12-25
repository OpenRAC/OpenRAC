// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Private allocation bindings shared by graph execution and reflected compute-input capture.
#pragma once

#include <array>
#include <variant>

#include "polaris/backends/vulkan/graph/graph_execution.h"
#include "polaris/backends/vulkan/graph/prepared_dispatch.h"
#include "polaris/backends/vulkan/vk_internal.h"

namespace openrac::vk::detail {
// An imported image owner or stable storage-buffer region, retained for one execution.
struct GraphBinding {
    ImagePtr image;  // Pins renderer-owned image memory through all callbacks.
    // Owned by the imported buffer or the backend's frame-ring retirement.
    BufferRef buffer{};
    bool discard_image = false;    // Discard contents when the first live pass uses the image.
    bool transient_image = false;  // Made by create_transient_colour; memory comes at run time.
};

}  // namespace openrac::vk::detail

namespace openrac::vk::detail {
class GraphBarrierBatch;
}  // namespace openrac::vk::detail

namespace openrac::vk {
namespace graph = renderer::graph;

// Owns declarations and allocation bindings for one synchronous command recording.
struct GraphExecution::Recording {
    // The most spare recordings kept per thread for reuse.
    static constexpr std::size_t kSpareCount = 64;
    // Returns this thread's spare recordings; a slot is null when free.
    static std::array<std::unique_ptr<Recording>, kSpareCount>& spares();

    std::source_location site;              // The call site whose spare this recording becomes.
    graph::Graph graph;                     // Owns immutable declarations once execution starts.
    std::optional<graph::PlanCache> cache;  // Exact recurring plans from this builder's call site.
    graph::Plan compiled;                // Storage for plans with changing entry states or ranges.
    graph::Pass captured_reads;          // Reflected input scratch, reused across recordings.
    graph::ImageDesc image_description;  // Reuses import scratch for mixed subresource states.
    std::string attachment_label;        // Scratch for the names of captured attachments.
    std::vector<detail::GraphBinding> bindings;  // Indexed by the graph's canonical resource index.
    std::vector<unsigned> transient_images;      // Logical images without a backing allocation yet.
    // A pass's own work: transfer commands, or a compute dispatch prepared ahead.
    using Work = std::variant<graph::CommandBuffer, detail::PreparedDispatch>;

    // The work of the pass at `index`.
    struct Packet {
        unsigned index;  // The pass's place in the graph.
        Work work;       // What the pass records.
    };

    std::vector<Packet> packets;  // Owned work, appended in pass order and retained for reuse.
    bool executed = false;        // A compiled entry state can be consumed only once.
    bool trusted_reads = false;   // A shader-only import used the current buffer visibility epoch.
    VkCommandBuffer target = VK_NULL_HANDLE;  // Independent upload/readback stream, when supplied.

    // Returns the command buffer the work goes into: the target stream, or the frame's main one.
    [[nodiscard]] VkCommandBuffer command() const {
        return target != VK_NULL_HANDLE ? target : detail::frame().main;
    }

    // Returns whether some work pass, not culled by `plan` when one is given, has no work of its
    // own and so needs the record callback.
    [[nodiscard]] bool needs_callback(const graph::Plan* plan = nullptr) const;
    // Returns the work of the pass at `index`, or null when it has none.
    [[nodiscard]] const Work* work_at(unsigned index) const;
    // Empties the recording for reuse, keeping the capacity of its storage.
    void reset() noexcept;
    // Gives each transient image a backing image, sharing one between images whose lifetimes in
    // `plan` do not overlap. An error when a transient image is used other than as a whole transfer
    // target or source.
    [[nodiscard]] Result<void> allocate_transient_images(const graph::Plan& plan);
    // Canonicalises a borrowed allocation after pending attachment work has finished.
    // `written`: the open pass drew into it, so it holds that even while it is marked let go.
    Result<graph::ImageHandle> import_image(
        std::string_view name, detail::ImagePtr image, bool defined, VkImageAspectFlags written = 0
    );
    // Imports an allocation, preserving exact offsets for ring-backed read-only regions.
    Result<renderer::graph::BufferHandle> import_buffer(
        std::string_view name, detail::BufferRef region, bool defined, bool shader_read = false
    );
    // Imports one sampled image using the legacy whole-image layout.
    Result<graph::ImageUse> sampled_image(
        std::string_view name, const detail::Texture& texture, graph::Stage stages
    );
    // Ends earlier drawing and records this pass's exact entry dependencies.
    void enter(const graph::PlannedPass& pass);
    // Whether the main stream's reads of `barrier`'s buffer range already see its writes.
    [[nodiscard]] bool barrier_already_visible(
        const graph::Barrier& barrier, bool main_stream
    ) const;
    // Whether `barrier` only draws on into the open pass's own attachments, in their layout.
    [[nodiscard]] bool barrier_continues(const graph::Barrier& barrier) const;
    // Adds the barrier `transition` asks for to `batch`.
    void record_barrier(
        detail::GraphBarrierBatch& batch, const graph::Barrier& transition, bool main_stream
    );
};

}  // namespace openrac::vk
