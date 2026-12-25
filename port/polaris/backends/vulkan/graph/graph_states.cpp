// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Applies graph barriers to frame-owned resources and updates renderer tracking and counters.
#include <algorithm>
#include <array>
#include <bit>

#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk::detail {
namespace graph = renderer::graph;

namespace {
constexpr std::array kAspects{graph::Aspect::Colour, graph::Aspect::Depth, graph::Aspect::Stencil};

std::size_t cell(const Image& image, graph::Aspect aspect, unsigned mip, unsigned layer) {
    const auto slot = std::countr_zero(static_cast<unsigned>(aspect));

    return (std::size_t(slot) * image.layers + layer) * image.levels + mip;
}

template <typename Function>
void visit_range(const graph::ImageRange& range, Function visit) {
    // Visit every aspect, layer and mip the range covers.
    for (auto aspect : kAspects) {
        // Aspects outside the range are skipped.
        if (!(static_cast<unsigned>(range.aspects) & static_cast<unsigned>(aspect))) {
            continue;
        }

        // Each layer of the range.
        for (unsigned layer = range.first_layer; layer < range.first_layer + range.layer_count;
             ++layer) {
            // Each mip of the layer.
            for (unsigned mip = range.first_mip; mip < range.first_mip + range.mip_count; ++mip) {
                visit(aspect, mip, layer);
            }
        }
    }
}

template <typename Function>
void update_range(Image& image, const graph::ImageRange& range, Function update) {
    // While the whole image is in one state, a change may keep it so.
    if (image.subresource_contents.empty()) {
        auto updated = image.uniform_contents;

        update(updated);

        // A change that leaves the state as it was needs nothing.
        if (updated == image.uniform_contents) {
            return;
        }

        // A change to the whole image keeps one state for all of it.
        if (range == whole_image(image)) {
            image.uniform_contents = updated;
            image.layout = layout_of(updated.state.layout);
            return;
        }

        image.subresource_contents
            .resize(3 * std::size_t(image.levels) * image.layers, image.uniform_contents);
    }

    visit_range(range, [&](auto aspect, auto mip, auto layer) {
        update(image.subresource_contents[cell(image, aspect, mip, layer)]);
    });

    const auto first_aspect = static_cast<graph::Aspect>(image.aspect & (~image.aspect + 1));
    const auto first = image.subresource_contents[cell(image, first_aspect, 0, 0)];
    bool uniform = true;
    bool uniform_layout = true;

    visit_range(whole_image(image), [&](auto aspect, auto mip, auto layer) {
        const auto& contents = image.subresource_contents[cell(image, aspect, mip, layer)];
        uniform &= contents == first;
        uniform_layout &= contents.state.layout == first.state.layout;
    });
    image.layout = uniform_layout ? layout_of(first.state.layout) : VK_IMAGE_LAYOUT_MAX_ENUM;

    // When every subresource agrees again, the image goes back to one state.
    if (uniform) {
        image.uniform_contents = first;
        image.subresource_contents.clear();
    }
}

constexpr graph::Stage kShaderStages =
    graph::Stage::VertexShader | graph::Stage::FragmentShader | graph::Stage::ComputeShader;
}  // namespace

bool tracks_subresources(const Image& image) {
    return image.levels > 1 || image.layers > 1;
}

graph::ImageRange whole_image(const Image& image) {
    return {
        static_cast<graph::Aspect>(image.aspect),
        0,
        static_cast<unsigned>(image.levels),
        0,
        image.layers
    };
}

graph::ImageContents image_contents(
    const Image& image, graph::Aspect aspect, unsigned mip, unsigned layer
) {
    return image.subresource_contents.empty()
               ? image.uniform_contents
               : image.subresource_contents[cell(image, aspect, mip, layer)];
}

bool image_has_layout(const Image& image, const graph::ImageRange& range, VkImageLayout layout) {
    // An image in one known layout answers at once; otherwise each subresource is checked.
    if (image.layout != VK_IMAGE_LAYOUT_MAX_ENUM) {
        return image.layout == layout;
    }

    bool matches = true;

    visit_range(range, [&](auto aspect, auto mip, auto layer) {
        matches &= layout_of(image_contents(image, aspect, mip, layer).state.layout) == layout;
    });

    return matches;
}

bool image_contents_defined(const Image& image, const graph::ImageRange& range) {
    // An image without per-subresource tracking keeps a layout and a discarded mask.
    if (!tracks_subresources(image)) {
        return image.layout != VK_IMAGE_LAYOUT_UNDEFINED
               && !(image.discarded & static_cast<VkImageAspectFlags>(range.aspects));
    }

    // An image in one state answers from that state.
    if (image.subresource_contents.empty()) {
        return image.uniform_contents.defined;
    }

    bool defined = true;

    visit_range(range, [&](auto aspect, auto mip, auto layer) {
        defined &= image_contents(image, aspect, mip, layer).defined;
    });

    return defined;
}

bool image_settled(const Image& image) {
    using renderer::render_opt::Opt;

    // An image some pass writes needs its reads ordered after the writer.
    if (image.pass_written || !renderer::render_opt::enabled(Opt::VkSettledTextures)) {
        return false;
    }

    // An image without per-subresource tracking keeps a layout and a discarded mask.
    if (!tracks_subresources(image)) {
        return image.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && image.discarded == 0;
    }

    constexpr auto kStages = graph::Stage::VertexShader | graph::Stage::FragmentShader;
    const auto& contents = image.uniform_contents;

    // Every mip and layer is in one state, which already covers both shader stages.
    return image.subresource_contents.empty() && contents.defined
           && contents.state.layout == graph::Layout::Sampled
           && contents.state.access == graph::Access::Read
           && (contents.state.stages | kStages) == contents.state.stages;
}

void set_whole_image_state(Image& image, graph::State state) {
    update_range(image, whole_image(image), [state](auto& contents) {
        contents.state = state;

        // A move to the undefined layout drops the contents.
        if (state.layout == graph::Layout::Undefined) {
            contents.defined = false;
        }
    });
}

void discard_image_contents(Image& image, const graph::ImageRange& range) {
    // Tracked images mark the range undefined; others mark the discarded aspects.
    if (tracks_subresources(image)) {
        update_range(image, range, [](auto& contents) { contents.defined = false; });
    } else {
        image.discarded |= static_cast<VkImageAspectFlags>(range.aspects);
    }
}

void record_graph_image_access(Image& image, const graph::ImageUse& use, bool completed) {
    // An image without per-subresource tracking keeps only its discarded aspects.
    if (!tracks_subresources(image)) {
        // Only writes change what is defined.
        if (use.state.access != graph::Access::Write
            && use.state.access != graph::Access::ReadWrite) {
            return;
        }

        const auto aspects = static_cast<VkImageAspectFlags>(use.range.aspects);

        // A failed, discarded or partly discarded write leaves the aspects undefined.
        if (!completed || use.store == graph::Store::Discard
            || (use.partial_write && use.load == graph::Load::Discard)) {
            // The deferred pass still needs its original load state. Discard at the store so
            // closing the pass cannot publish an output that the graph considers undefined.
            if (g->rendering && g->pass.deferred && g->rendering_target.colour == &image) {
                g->pass.drop_colour |= aspects;
            } else if (g->rendering && g->pass.deferred && g->rendering_target.depth == &image) {
                g->pass.drop_depth |= aspects;
            } else {
                image.discarded |= aspects;
            }
        } else if (use.state.layout != graph::Layout::ColourAttachment
                   && use.state.layout != graph::Layout::DepthAttachment && !use.partial_write) {
            // Native rendering owns successful attachment writes and depth resolves.
            image.discarded &= ~aspects;
        }

        return;
    }

    update_range(image, use.range, [&](auto& contents) {
        auto state = use.state;

        // Reads in the same layout add their stages to the readers already there.
        if (contents.state.layout == state.layout && contents.state.access == graph::Access::Read
            && state.access == graph::Access::Read) {
            state.stages = state.stages | contents.state.stages;
        }

        // A write defines the contents only when it is done, stored, and covers or loads what it
        // keeps.
        if (state.access == graph::Access::Write || state.access == graph::Access::ReadWrite) {
            contents.defined = completed && use.store != graph::Store::Discard
                               && (use.load == graph::Load::Clear || !use.partial_write
                                   || (use.load != graph::Load::Discard && contents.defined));
        }
        contents.state = state;
    });
}

void record_sampled_image_access(const Sampled& sampled, graph::Stage stages) {
    record_graph_image_access(
        *sampled.image, {{}, sampled.range, {stages, graph::Access::Read, graph::Layout::Sampled}}
    );
}

graph::ImageRange sampled_range(const Image& image, int base, int top) {
    base = std::clamp(base, 0, image.levels - 1);
    top = std::clamp(top, base, image.levels - 1);
    auto range = whole_image(image);

    // A depth-stencil image is sampled through its depth aspect.
    if (image.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) {
        range.aspects = graph::Aspect::Depth;
    }

    range.first_mip = static_cast<unsigned>(base);
    range.mip_count = static_cast<unsigned>(top - base + 1);

    return range;
}

namespace {
bool overlaps(std::uint64_t a, std::uint64_t a_size, std::uint64_t b, std::uint64_t b_size) {
    return a <= b ? b - a < a_size : a - b < b_size;
}

bool overlaps(const VkImageSubresourceRange& a, const VkImageSubresourceRange& b) {
    return (a.aspectMask & b.aspectMask) != 0
           && overlaps(a.baseMipLevel, a.levelCount, b.baseMipLevel, b.levelCount)
           && overlaps(a.baseArrayLayer, a.layerCount, b.baseArrayLayer, b.layerCount);
}
}  // namespace

GraphBarrierBatch::~GraphBarrierBatch() {
    flush();
}

void GraphBarrierBatch::flush() {
    // An empty batch records no barrier.
    if (m_image_count == 0 && m_buffer_count == 0 && m_writes.sType == 0) {
        return;
    }

    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};

    dependency.memoryBarrierCount = m_writes.sType != 0 ? 1u : 0u;
    dependency.pMemoryBarriers = &m_writes;
    dependency.bufferMemoryBarrierCount = m_buffer_count;
    dependency.pBufferMemoryBarriers = m_buffers.data();
    dependency.imageMemoryBarrierCount = m_image_count;
    dependency.pImageMemoryBarriers = m_images.data();
    NativeCommandEncoder{m_command}.pipeline_barrier2(dependency);
    count_barrier(m_sources, m_destinations);
    m_image_count = m_buffer_count = 0;
    m_writes = {};
    m_sources = m_destinations = 0;
}

void GraphBarrierBatch::add(const BufferWritesBarrier& writes) {
    // Without synchronization2 the barrier is recorded at once.
    if (!g->synchronization2) {
        NativeCommandEncoder{m_command}.pipeline_barrier(
            writes.source, writes.destination, 0, 1, &writes.memory, 0, nullptr, 0, nullptr
        );
        count_barrier(writes.source, writes.destination, "buffer writes");
        return;
    }

    m_writes =
        {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
         nullptr,
         writes.source,
         writes.memory.srcAccessMask,
         writes.destination,
         writes.memory.dstAccessMask};
    m_sources |= writes.source;
    m_destinations |= writes.destination;
}

void GraphBarrierBatch::add(
    VkPipelineStageFlags source,
    VkPipelineStageFlags destination,
    const VkImageMemoryBarrier& barrier
) {
    // Without synchronization2 the barrier is recorded at once.
    if (!g->synchronization2) {
        NativeCommandEncoder{m_command}
            .pipeline_barrier(source, destination, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        count_barrier(source, destination);
        return;
    }

    // Coupled depth/stencil aspects can produce successive transitions for the same subresources.
    if (m_image_count == m_images.size()
        || std::any_of(
            m_images.begin(), m_images.begin() + m_image_count, [&](const auto& pending) {
                return pending.image == barrier.image
                       && overlaps(pending.subresourceRange, barrier.subresourceRange);
            }
        )) {
        flush();
    }

    m_images[m_image_count++] =
        {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
         nullptr,
         source,
         barrier.srcAccessMask,
         destination,
         barrier.dstAccessMask,
         barrier.oldLayout,
         barrier.newLayout,
         barrier.srcQueueFamilyIndex,
         barrier.dstQueueFamilyIndex,
         barrier.image,
         barrier.subresourceRange};
    m_sources |= source;
    m_destinations |= destination;
}

void GraphBarrierBatch::add(
    VkPipelineStageFlags source,
    VkPipelineStageFlags destination,
    const VkBufferMemoryBarrier& barrier
) {
    // Without synchronization2 the barrier is recorded at once.
    if (!g->synchronization2) {
        NativeCommandEncoder{m_command}
            .pipeline_barrier(source, destination, 0, 0, nullptr, 1, &barrier, 0, nullptr);
        count_barrier(source, destination);
        return;
    }

    // A full batch, or one with an overlapping barrier on the same buffer, is flushed first.
    if (m_buffer_count == m_buffers.size()
        || std::any_of(
            m_buffers.begin(), m_buffers.begin() + m_buffer_count, [&](const auto& pending) {
                return pending.buffer == barrier.buffer
                       && overlaps(pending.offset, pending.size, barrier.offset, barrier.size);
            }
        )) {
        flush();
    }

    m_buffers[m_buffer_count++] =
        {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
         nullptr,
         source,
         barrier.srcAccessMask,
         destination,
         barrier.dstAccessMask,
         barrier.srcQueueFamilyIndex,
         barrier.dstQueueFamilyIndex,
         barrier.buffer,
         barrier.offset,
         barrier.size};
    m_sources |= source;
    m_destinations |= destination;
}

namespace {

// Sets the old layout of a barrier on a packed depth-stencil image to the layout the image is
// really in after the other aspect's transition, adding what that layout allows to its source.
void keep_packed_layout(
    VkImageMemoryBarrier& barrier,
    VkPipelineStageFlags& source,
    const Image& image,
    const graph::ImageRange& range,
    bool tracked
) {
    const auto old_layout =
        tracked
            ? layout_of(
                  image_contents(image, graph::Aspect::Depth, range.first_mip, range.first_layer)
                      .state.layout
              )
            : image.layout;

    // The tracked layout matches the one the plan expected.
    if (barrier.oldLayout == old_layout) {
        return;
    }

    barrier.oldLayout = old_layout;

    // Add the accesses the actual layout allows to the barrier's source.
    if (const auto actual = imported_state(old_layout)) {
        // Keep the logical producer and include accesses allowed by the actual layout
        // after the other aspect's transition.
        barrier.srcAccessMask |= access_of(*actual);
        source |= stages_of(actual->stages);
    } else {
        barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        source = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    }
}

// The barrier `transition` asks for on `aspects` of `image`, before its destination access.
VkImageMemoryBarrier image_barrier(
    const graph::Barrier& transition, const Image& image, VkImageAspectFlags aspects
) {
    const auto& range = std::get<graph::ImageRange>(transition.range);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};

    barrier.srcAccessMask = access_of(transition.before);
    barrier.oldLayout = layout_of(transition.before.layout);
    barrier.newLayout = layout_of(transition.after.layout);
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image.image;
    barrier.subresourceRange =
        {aspects, range.first_mip, range.mip_count, range.first_layer, range.layer_count};

    return barrier;
}

// Returns `after` with the stages a later graph may read the same layout in: a later graph may
// sample it in a shader stage absent from this plan.
graph::State widened_after(graph::State after) {
    // Only reads are widened.
    if (after.access != graph::Access::Read) {
        return after;
    }

    // Sampled and general reads add every shader stage; depth reads add the depth tests too.
    if (after.layout == graph::Layout::Sampled || after.layout == graph::Layout::General) {
        after.stages = after.stages | kShaderStages;
    } else if (after.layout == graph::Layout::DepthReadOnly) {
        after.stages = after.stages | kShaderStages | graph::Stage::DepthTests;
    }

    return after;
}

// Makes a layout change of a packed image's barrier synchronise the other aspect's accesses too,
// including its writes.
void cover_both_aspects(
    VkImageMemoryBarrier& barrier, std::array<VkPipelineStageFlags, 2>& stages
) {
    constexpr auto kMemory = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;

    barrier.srcAccessMask = barrier.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : kMemory;
    barrier.dstAccessMask = kMemory;
    stages = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
}

// Adds `barrier` between `stages` (source, destination) to `batch`, or records it at once.
void submit_image_barrier(
    VkCommandBuffer command,
    GraphBarrierBatch* batch,
    std::array<VkPipelineStageFlags, 2> stages,
    const VkImageMemoryBarrier& barrier
) {
    // A batch collects the barrier; without one it is recorded at once.
    if (batch) {
        batch->add(stages[0], stages[1], barrier);
    } else {
        NativeCommandEncoder{command}
            .pipeline_barrier(stages[0], stages[1], 0, 0, nullptr, 0, nullptr, 1, &barrier);
        count_barrier(stages[0], stages[1]);
    }
}

// Each subresource of `range` that changes layout to `layout` loses its last access.
void forget_changed_layouts(Image& image, const graph::ImageRange& range, graph::Layout layout) {
    update_range(image, range, [&](auto& contents) {
        // A subresource that changes layout loses its last access.
        if (contents.state.layout != layout) {
            contents.state = {graph::Stage::None, graph::Access::None, layout};
        }
    });
}

}  // namespace

void record_graph_image_barrier(
    VkCommandBuffer command,
    const graph::Barrier& transition,
    Image& image,
    VkPipelineStageFlags external_source,
    GraphBarrierBatch* batch
) {
    const auto& range = std::get<graph::ImageRange>(transition.range);
    const bool tracked = tracks_subresources(image);
    const bool packed = has_stencil(image.format);

    // A tracked depth-stencil range over several mips or layers may hold mixed layouts, so each
    // subresource gets its own barrier.
    if (tracked && packed && (range.mip_count > 1 || range.layer_count > 1)) {
        // Prior aspect transitions may have left different physical layouts in this range.
        visit_range(range, [&](auto aspect, auto mip, auto layer) {
            auto single = transition;
            single.range = graph::ImageRange{aspect, mip, 1, layer};
            record_graph_image_barrier(command, single, image, external_source, batch);
        });
        return;
    }

    // Whole-image imports share the legacy layout, including stencil beside sampled depth.
    const auto aspects = packed ? image.aspect : static_cast<VkImageAspectFlags>(range.aspects);
    VkImageMemoryBarrier barrier = image_barrier(transition, image, aspects);

    VkPipelineStageFlags source =
        external_source != 0 ? external_source : stages_of(transition.before.stages);

    // Combined depth/stencil layouts move together. A barrier for the second
    // aspect must preserve the first aspect's transition rather than replaying
    // its old (possibly UNDEFINED) layout over both aspects.
    if (packed) {
        keep_packed_layout(barrier, source, image, range, tracked);
    }

    // The queue has no stage after handing an acquired image back to presentation.
    const auto after = widened_after(transition.after);

    barrier.dstAccessMask = access_of(after);
    const VkPipelineStageFlags destination = after.layout == graph::Layout::Present
                                                 ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT
                                                 : stages_of(after.stages);

    std::array<VkPipelineStageFlags, 2> stages = {source, destination};

    // Moving a depth-stencil image's layout moves both aspects, so the barrier covers all memory.
    if (packed && barrier.oldLayout != barrier.newLayout) {
        cover_both_aspects(barrier, stages);
    }

    submit_image_barrier(command, batch, stages, barrier);

    // An image without per-subresource tracking keeps only its layout.
    if (!tracked) {
        image.layout = barrier.newLayout;
        return;
    }

    auto transitioned = range;

    transitioned.aspects = static_cast<graph::Aspect>(aspects);
    forget_changed_layouts(image, transitioned, after.layout);
}

void record_coupled_image_layout(
    VkCommandBuffer command, Image& image, const graph::ImageUse& use
) {
    // The CPU planner keeps aspect histories separate. A partner transition can change the
    // actual layout even when this aspect's logical history needs no barrier.
    if (!tracks_subresources(image)) {
        const auto old = imported_state(image.layout).value();

        record_graph_image_barrier(command, {0, use.range, old, use.state}, image);
        return;
    }

    const auto layout = layout_of(use.state.layout);
    auto range = use.range;

    range.aspects = graph::Aspect::Depth;
    visit_range(range, [&](auto aspect, auto mip, auto layer) {
        const auto old = image_contents(image, aspect, mip, layer).state;

        // Only subresources not yet in the layout need a barrier.
        if (layout_of(old.layout) != layout) {
            record_graph_image_barrier(
                command, {0, graph::ImageRange{aspect, mip, 1, layer}, old, use.state}, image
            );
        }
    });
}

bool graph_buffer_reads_visible(VkBuffer buffer, const graph::Barrier& transition) {
    // Only a read of an imported buffer can be already visible.
    if (!transition.from_import || transition.after.access != graph::Access::Read) {
        return false;
    }

    const auto found = g->buffer_visibility.find(buffer);

    // Visibility recorded in another recording does not count.
    if (found == g->buffer_visibility.end() || found->second.recording != g->recording) {
        return false;
    }

    const auto& visibility = found->second;
    const auto& bytes = std::get<graph::BufferRange>(transition.range);
    const auto stages = static_cast<unsigned>(transition.after.stages);

    return std::any_of(
        visibility.ranges.begin(),
        visibility.ranges.begin() + visibility.count,
        [&](const auto& range) {
            return (static_cast<unsigned>(range.stages) & stages) == stages
                   && range.bytes.offset <= bytes.offset
                   && range.bytes.offset + range.bytes.size >= bytes.offset + bytes.size;
        }
    );
}

void invalidate_graph_buffer_reads(VkBuffer buffer, graph::BufferRange bytes) {
    const auto found = g->buffer_visibility.find(buffer);

    // Visibility recorded in another recording has nothing to drop.
    if (found == g->buffer_visibility.end() || found->second.recording != g->recording) {
        return;
    }

    auto& visibility = found->second;
    const auto end = bytes.offset + bytes.size;
    auto remaining = visibility;

    remaining.count = 0;
    const auto keep = [&](graph::BufferRange range, graph::Stage stages) {
        // Ranges past the fixed table's size are dropped.
        if (remaining.count < remaining.ranges.size()) {
            remaining.ranges[remaining.count++] = {range, stages};
        }
    };

    // Drop the written bytes from each visible range and keep what is left.
    for (unsigned i = 0; i < visibility.count; ++i) {
        const auto& range = visibility.ranges[i];
        const auto first = range.bytes.offset;
        const auto last = first + range.bytes.size;

        // A range outside the written bytes stays as it is.
        if (last <= bytes.offset || first >= end) {
            keep(range.bytes, range.stages);
            continue;
        }

        // Keep the part before the written bytes.
        if (first < bytes.offset) {
            keep({first, bytes.offset - first}, range.stages);
        }

        // Keep the part after the written bytes.
        if (last > end) {
            keep({end, last - end}, range.stages);
        }
    }

    visibility = remaining;
}

namespace {
void publish_graph_buffer_reads(VkBuffer buffer, const graph::Barrier& transition) {
    const auto stages = static_cast<unsigned>(transition.after.stages);

    // Only a write followed by a shader read is recorded as visible.
    if ((transition.before.access != graph::Access::Write
         && transition.before.access != graph::Access::ReadWrite)
        || transition.after.access != graph::Access::Read
        || (stages & ~static_cast<unsigned>(kShaderStages)) != 0) {
        return;
    }

    const auto found = g->buffer_visibility.find(buffer);

    // Only buffers that track visibility are recorded.
    if (found == g->buffer_visibility.end()) {
        return;
    }

    auto& visibility = found->second;

    // The first record in a new recording clears the old ones.
    if (visibility.recording != g->recording) {
        visibility.recording = g->recording;
        visibility.count = 0;
    }

    const auto& bytes = std::get<graph::BufferRange>(transition.range);

    // The same range adds the new stages to what it has.
    for (unsigned i = 0; i < visibility.count; ++i) {
        auto& range = visibility.ranges[i];

        // The same bytes as this barrier.
        if (range.bytes.offset == bytes.offset && range.bytes.size == bytes.size) {
            range.stages = range.stages | transition.after.stages;
            return;
        }
    }

    // New ranges past the fixed table's size are not recorded.
    if (visibility.count < visibility.ranges.size()) {
        visibility.ranges[visibility.count++] = {bytes, transition.after.stages};
    }
}
}  // namespace

void record_graph_buffer_barrier(
    GraphBarrierBatch& batch,
    const graph::Barrier& transition,
    const BufferRef& buffer,
    graph::BufferKind kind
) {
    const bool tight = kind == graph::BufferKind::Data
                       && renderer::render_opt::enabled(renderer::render_opt::Opt::VkTightSync);
    const auto barrier =
        graph_buffer_barrier(transition, buffer.buffer, buffer.offset, kind, tight);
    const VkPipelineStageFlags source = graph_buffer_source_stages(transition, tight);
    const VkPipelineStageFlags destination = stages_of(transition.after.stages);

    batch.add(source, destination, barrier);

    // Only barriers on the main stream count as visible to later main-stream reads.
    if (!g->buffer_visibility.empty() && batch.command() == frame().main) {
        publish_graph_buffer_reads(buffer.buffer, transition);
    }
}

}  // namespace openrac::vk::detail
