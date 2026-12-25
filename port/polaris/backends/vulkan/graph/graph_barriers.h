// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Native graph state translation and whole-image barrier recording.
#pragma once
#include "polaris/backends/vulkan/graph/graph_state_translation.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/graph/command_buffer.h"

namespace openrac::vk::detail {
// Batches independent transitions at one pass boundary, retaining each entry's stage masks.
class GraphBarrierBatch {
public:
    // Starts an empty batch that records into `command`.
    explicit GraphBarrierBatch(VkCommandBuffer command) : m_command(command) {}

    // Records whatever barriers are still pending.
    ~GraphBarrierBatch();
    GraphBarrierBatch(const GraphBarrierBatch&) = delete;
    GraphBarrierBatch& operator=(const GraphBarrierBatch&) = delete;

    // Adds an image barrier with its stage masks. Without synchronization2 it is recorded at once.
    void add(
        VkPipelineStageFlags source,
        VkPipelineStageFlags destination,
        const VkImageMemoryBarrier& barrier
    );
    // Adds a buffer barrier with its stage masks. A full batch, or one with an overlapping barrier
    // on the same buffer, is flushed first. Without synchronization2 it is recorded at once.
    void add(
        VkPipelineStageFlags source,
        VkPipelineStageFlags destination,
        const VkBufferMemoryBarrier& barrier
    );
    // Adds the global barrier that makes earlier buffer writes visible.
    void add(const BufferWritesBarrier& writes);

    // Returns the command buffer the batch records into.
    [[nodiscard]] VkCommandBuffer command() const { return m_command; }

private:
    // Records the pending barriers as one dependency and empties the batch.
    void flush();

    // The command buffer the barriers go into.
    VkCommandBuffer m_command;
    // Fixed capacity keeps pass recording allocation-free even for highly fragmented resources.
    std::array<VkImageMemoryBarrier2, 8> m_images;
    // Pending buffer barriers; same capacity as `m_images`.
    std::array<VkBufferMemoryBarrier2, 8> m_buffers;
    // The pending global write barrier; an sType of 0 means none.
    VkMemoryBarrier2 m_writes{};
    // Number of pending image barriers.
    unsigned m_image_count = 0;
    // Number of pending buffer barriers.
    unsigned m_buffer_count = 0;
    // Union of the source stages of the pending barriers, counted at the flush.
    VkPipelineStageFlags m_sources = 0;
    // Union of the destination stages of the pending barriers, counted at the flush.
    VkPipelineStageFlags m_destinations = 0;
};

// Returns whether an imported buffer's earlier barrier in this recording already made
// `transition`'s bytes visible to its read stages.
[[nodiscard]] bool graph_buffer_reads_visible(
    VkBuffer buffer, const renderer::graph::Barrier& transition
);
// Forgets the visible reads that overlap `bytes`, after they are written again.
void invalidate_graph_buffer_reads(VkBuffer buffer, renderer::graph::BufferRange bytes);
// Records an exact buffer transition on the command buffer that owns its producer.
void record_graph_buffer_barrier(
    GraphBarrierBatch& batch,
    const renderer::graph::Barrier& transition,
    const BufferRef& buffer,
    renderer::graph::BufferKind kind = renderer::graph::BufferKind::Data
);
// Tracks ranged textures independently of single-level framebuffer attachment bookkeeping.
[[nodiscard]] bool tracks_subresources(const Image& image);
// Returns the range that covers every aspect, mip and layer of `image`.
[[nodiscard]] renderer::graph::ImageRange whole_image(const Image& image);
// Returns the tracked state and defined flag of one subresource of `image`.
[[nodiscard]] renderer::graph::ImageContents image_contents(
    const Image& image, renderer::graph::Aspect aspect, unsigned mip, unsigned layer
);
// Returns whether every subresource of `range` is in `layout`.
[[nodiscard]] bool image_has_layout(
    const Image& image, const renderer::graph::ImageRange& range, VkImageLayout layout
);
// Returns whether every subresource of `range` holds written contents.
[[nodiscard]] bool image_contents_defined(
    const Image& image, const renderer::graph::ImageRange& range
);
// Returns whether shaders may sample all of `image` with no declaration: no pass writes it, and its
// upload is complete and visible to them. Always false with vk-settled-textures off.
[[nodiscard]] bool image_settled(const Image& image);
// Sets the whole of `image` to `state`; an undefined layout also drops its contents.
void set_whole_image_state(Image& image, renderer::graph::State state);
// Marks the contents of `range` as undefined.
void discard_image_contents(Image& image, const renderer::graph::ImageRange& range);
// Records the state `use` leaves the image in. `completed` is false for work that failed, which
// leaves written contents undefined.
void record_graph_image_access(
    Image& image, const renderer::graph::ImageUse& use, bool completed = true
);
// Records a shader read of `sampled` by `stages` in the sampled layout.
void record_sampled_image_access(const Sampled& sampled, renderer::graph::Stage stages);
// Moves a depth-stencil image's other aspect along with `use`, since both aspects share one layout.
void record_coupled_image_layout(
    VkCommandBuffer command, Image& image, const renderer::graph::ImageUse& use
);
// Returns the range of mips `base` to `top` of `image`, clamped to its levels; depth-stencil images
// give their depth aspect.
[[nodiscard]] renderer::graph::ImageRange sampled_range(const Image& image, int base, int top);
// Records a subresource transition, keeping packed depth/stencil layouts coupled.
void record_graph_image_barrier(
    VkCommandBuffer command,
    const renderer::graph::Barrier& transition,
    Image& image,
    VkPipelineStageFlags external_source = 0,
    GraphBarrierBatch* batch = nullptr
);
// Checks that a graph blit fits both images and writes the whole target or clears it. `deferred`
// allows images whose Vulkan image is not made yet.
[[nodiscard]] Result<void> validate_graph_blit(
    const renderer::graph::BlitRegion& region,
    const Image& source,
    const Image& destination,
    bool deferred = false
);
// Records a graph blit, clearing the destination first when the region asks for it.
void record_graph_blit(
    VkCommandBuffer command,
    const renderer::graph::BlitRegion& region,
    const Image& source,
    Image& destination
);
}  // namespace openrac::vk::detail
