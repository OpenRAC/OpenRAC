// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Typed transfer recording on allocations already imported and ordered by GraphExecution.
#include <algorithm>
#include <cstdlib>

#include "polaris/backends/vulkan/graph/attachment_copy.h"
#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/backends/vulkan/graph/graph_execution.h"
#include "polaris/backends/vulkan/graph/graph_execution_internal.h"
#include "polaris/core/graph/breadcrumbs.h"

namespace openrac::vk::detail {
Result<void> validate_graph_blit(
    const renderer::graph::BlitRegion& region,
    const Image& source,
    const Image& destination,
    bool deferred
) {
    const auto fits = [](const auto& begin, const auto& end, const Image& image) {
        return begin[0] != end[0] && begin[1] != end[1] && std::min(begin[0], end[0]) >= 0
               && std::min(begin[1], end[1]) >= 0 && std::max(begin[0], end[0]) <= image.width
               && std::max(begin[1], end[1]) <= image.height;
    };
    const bool full =
        std::abs(std::int64_t{region.destination_end[0]} - region.destination_begin[0])
            == destination.width
        && std::abs(std::int64_t{region.destination_end[1]} - region.destination_begin[1])
               == destination.height;

    // A graph blit takes two separate single-sample colour images with transfer usage, in-bounds
    // regions, and a write that covers the target or clears it.
    if ((!deferred && (!source.image || !destination.image)) || &source == &destination
        || (source.image && source.image == destination.image)
        || source.aspect != VK_IMAGE_ASPECT_COLOR_BIT
        || destination.aspect != VK_IMAGE_ASPECT_COLOR_BIT
        || source.samples != VK_SAMPLE_COUNT_1_BIT || destination.samples != VK_SAMPLE_COUNT_1_BIT
        || !(source.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
        || !(destination.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)
        || !fits(region.source_begin, region.source_end, source)
        || !fits(region.destination_begin, region.destination_end, destination)
        || (!full && !region.clear)) {
        return unexpected(Error{"graph blit requires valid colour regions and a complete write"});
    }

    return {};
}

void record_graph_blit(
    VkCommandBuffer command,
    const renderer::graph::BlitRegion& region,
    const Image& source,
    Image& destination
) {
    namespace graph = renderer::graph;

    // A blit with a clear value clears the destination before the blit.
    if (region.clear) {
        VkClearColorValue clear{};

        std::ranges::copy(*region.clear, clear.float32);
        constexpr VkImageSubresourceRange kRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

        NativeCommandEncoder{command}.clear_color_image(
            destination.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &kRange
        );
        count_command(Command::Copy);
        // The blit can overwrite pixels initialized by the clear in the same command.
        constexpr graph::State kWrite{
            graph::Stage::Transfer, graph::Access::Write, graph::Layout::TransferDestination
        };
        record_graph_image_barrier(command, {0, graph::ImageRange{}, kWrite, kWrite}, destination);
    }

    constexpr VkImageSubresourceLayers kLayer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};

    const VkImageBlit blit{
        kLayer,
        {{region.source_begin[0], region.source_begin[1], 0},
         {region.source_end[0], region.source_end[1], 1}},
        kLayer,
        {{region.destination_begin[0], region.destination_begin[1], 0},
         {region.destination_end[0], region.destination_end[1], 1}},
    };
    NativeCommandEncoder{command}.blit_image(
        source.image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &blit,
        region.linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST
    );
    destination.discarded = 0;
    count_copy(
        static_cast<std::uint32_t>(
            std::abs(region.destination_end[0] - region.destination_begin[0])
        ),
        static_cast<std::uint32_t>(
            std::abs(region.destination_end[1] - region.destination_begin[1])
        )
    );
}
}  // namespace openrac::vk::detail

namespace openrac::vk {
Result<void> GraphExecution::validate_commands(const graph::CommandBuffer& commands) {
    // Check each command without recording it.
    for (const auto& command : commands.commands()) {
        const auto checked = transfer_command(command, false);

        // The first invalid command stops the check.
        if (!checked) {
            return checked;
        }
    }

    return {};
}

Result<void> GraphExecution::execute(const graph::CommandBuffer& commands) {
    graph::BreadcrumbScope operation{"graph commands"};

    // Record each command.
    for (const auto& command : commands.commands()) {
        const auto recorded = transfer_command(command, true);

        // The first failed command stops the recording.
        if (!recorded) {
            return recorded;
        }
    }

    operation.complete();

    return {};
}

Result<void> GraphExecution::transfer_command(const graph::Command& command, bool encode) {
    // Buffer copies.
    if (const auto* copy = std::get_if<graph::BufferCopy>(&command)) {
        return transfer_buffer(*copy, encode);
    }

    // Buffer to image copies.
    if (const auto* copy = std::get_if<graph::BufferToImageCopy>(&command)) {
        return transfer_buffer_to_image(*copy, encode);
    }

    // Image blits.
    if (const auto* blit = std::get_if<graph::ImageBlit>(&command)) {
        return transfer_image_blit(*blit, encode);
    }

    return transfer_full_image(std::get<graph::FullImageTransfer>(command), encode);
}

Result<void> GraphExecution::transfer_buffer(const graph::BufferCopy& copy, bool encode) {
    using namespace detail;
    const auto& bindings = m_recording->bindings;

    // Both handles must name bindings of this graph.
    if (copy.source.index >= bindings.size() || copy.destination.index >= bindings.size()) {
        return unexpected(Error{"buffer copy requires valid graph handles"});
    }

    const auto source = bindings[copy.source.index].buffer;
    const auto destination = bindings[copy.destination.index].buffer;

    // The ranges must fit both buffers and the offsets must be 4-byte aligned.
    if (!source.buffer || !destination.buffer || !copy.bytes.size || copy.bytes.offset > source.size
        || copy.bytes.size > source.size - copy.bytes.offset
        || copy.destination_offset > destination.size
        || copy.bytes.size > destination.size - copy.destination_offset
        || ((source.offset + copy.bytes.offset) % 4) != 0
        || ((destination.offset + copy.destination_offset) % 4) != 0) {
        return unexpected(Error{"buffer copy range or alignment is invalid"});
    }

    // Checking alone records nothing.
    if (encode) {
        const VkBufferCopy region{
            source.offset + copy.bytes.offset,
            destination.offset + copy.destination_offset,
            copy.bytes.size
        };
        NativeCommandEncoder{m_recording->command()}
            .copy_buffer(source.buffer, destination.buffer, 1, &region);
        count_command(Command::Copy);
    }

    return {};
}

namespace detail {
namespace {

// An error unless the aspects of `transfer` exist in both images, a copy's images have equal
// samples, and a resolve goes from a multisampled image of its kind to a single-sample one.
Result<void> check_full_transfer(
    const renderer::graph::FullImageTransfer& transfer,
    const Image& source,
    const Image& destination
) {
    using Kind = renderer::graph::ImageTransferKind;
    const bool depth = (source.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;
    const bool copy = transfer.kind == Kind::Copy;
    const bool depth_resolve = transfer.kind == Kind::ResolveDepth;
    const auto aspects = static_cast<VkImageAspectFlags>(transfer.aspect);

    // The aspects must exist in both images; copies need equal samples and resolves a single-sample
    // target.
    if (!aspects || (aspects & source.aspect) != aspects
        || (aspects & destination.aspect) != aspects
        || (copy && source.samples != destination.samples)
        || (!copy
            && (depth != depth_resolve || source.samples == VK_SAMPLE_COUNT_1_BIT
                || destination.samples != VK_SAMPLE_COUNT_1_BIT))) {
        return unexpected(Error{"surface transfer has incompatible aspects or sample counts"});
    }

    return {};
}

// Records a whole-image copy of `aspects`, one region per aspect: layouts are coupled, but copies
// must touch only the declared aspects.
void record_full_copy(
    VkCommandBuffer command,
    Image& source,
    Image& destination,
    VkImageAspectFlags aspects,
    VkExtent3D extent
) {
    std::array<VkImageCopy, 2> regions{};
    std::size_t count = 0;

    // Layouts are coupled, but copies must touch only the declared aspects.
    for (auto aspect :
         {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT}) {
        // Copy only the aspects asked for.
        if ((aspects & aspect) != 0) {
            const VkImageSubresourceLayers layer{static_cast<VkImageAspectFlags>(aspect), 0, 0, 1};

            regions[count++] = {layer, {}, layer, {}, extent};
        }
    }

    record_image_copy(command, source, destination, std::span(regions).first(count));
}

// Records a checked whole-image copy or resolve; the images must be in the layouts the plan gave
// them.
Result<void> record_full_transfer(
    VkCommandBuffer command,
    const renderer::graph::FullImageTransfer& transfer,
    Image& source,
    Image& destination
) {
    namespace graph = renderer::graph;
    const bool copy = transfer.kind == graph::ImageTransferKind::Copy;
    const bool depth_resolve = transfer.kind == graph::ImageTransferKind::ResolveDepth;
    const auto aspects = static_cast<VkImageAspectFlags>(transfer.aspect);
    const auto from = layout_of(attachment_copy_state(depth_resolve, graph::Access::Read).layout);
    const auto to = layout_of(attachment_copy_state(depth_resolve, graph::Access::Write).layout);

    // The images must be in the layouts the plan gave them.
    if (!image_has_layout(source, {transfer.aspect}, from)
        || !image_has_layout(destination, {transfer.aspect}, to)) {
        return unexpected(Error{"surface transfer requires the compiled image layouts"});
    }

    const VkExtent3D extent{
        static_cast<std::uint32_t>(source.width), static_cast<std::uint32_t>(source.height), 1
    };

    // A depth resolve and a copy record different commands.
    if (depth_resolve) {
        record_depth_resolve(
            command, source, destination, {{0, 0}, {extent.width, extent.height}}, aspects
        );
    } else if (!copy) {
        const VkImageSubresourceLayers layer{aspects, 0, 0, 1};

        record_colour_resolve(command, source, destination, {layer, {}, layer, {}, extent});
    } else {
        record_full_copy(command, source, destination, aspects, extent);
    }

    return {};
}

}  // namespace
}  // namespace detail

Result<void> GraphExecution::transfer_full_image(
    const graph::FullImageTransfer& transfer, bool encode
) {
    using namespace detail;
    const auto& bindings = m_recording->bindings;

    // A surface transfer needs an open context and handles of this graph.
    if (!g || !g->open || transfer.source.index >= bindings.size()
        || transfer.destination.index >= bindings.size()) {
        return unexpected(Error{"surface transfer requires valid image handles"});
    }

    const auto& source = bindings[transfer.source.index].image;
    const auto& destination = bindings[transfer.destination.index].image;

    // Both images must exist, differ, and share format and a non-empty size.
    if (!source || !destination || source == destination || source->format != destination->format
        || source->width != destination->width || source->height != destination->height
        || source->width <= 0 || source->height <= 0) {
        return unexpected(
            Error{"surface transfer requires matching independent image allocations"}
        );
    }

    // The aspects or sample counts do not allow the transfer.
    if (auto compatible = check_full_transfer(transfer, *source, *destination); !compatible) {
        return compatible;
    }

    // Checking alone records nothing.
    if (!encode) {
        return {};
    }

    return record_full_transfer(m_recording->command(), transfer, *source, *destination);
}

Result<void> GraphExecution::transfer_image_blit(const graph::ImageBlit& blit, bool encode) {
    using namespace detail;
    const auto& bindings = m_recording->bindings;

    // A blit needs an open context and handles of this graph.
    if (!g || !g->open || blit.source.index >= bindings.size()
        || blit.destination.index >= bindings.size()) {
        return unexpected(Error{"graph blit requires valid image handles"});
    }

    const auto& source = bindings[blit.source.index].image;
    const auto& destination = bindings[blit.destination.index].image;

    // Both bindings must hold an image.
    if (!source || !destination) {
        return unexpected(Error{"graph blit requires bound image allocations"});
    }

    // When recording, the images must be in the transfer layouts.
    if (encode
        && (!image_has_layout(*source, {}, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
            || !image_has_layout(*destination, {}, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL))) {
        return unexpected(Error{"graph blit requires transfer image layouts"});
    }

    const bool deferred = !encode
                          && (bindings[blit.source.index].transient_image
                              || bindings[blit.destination.index].transient_image);
    const auto valid = validate_graph_blit(blit.region, *source, *destination, deferred);

    // Only a valid blit is recorded, and only when recording.
    if (valid && encode) {
        record_graph_blit(m_recording->command(), blit.region, *source, *destination);
    }

    return valid;
}

Result<void> GraphExecution::transfer_buffer_to_image(
    const graph::BufferToImageCopy& copy, bool encode
) {
    using namespace detail;

    // A copy needs an open context and handles of this graph.
    if (!g || !g->open || copy.source.index >= m_recording->bindings.size()
        || copy.destination.index >= m_recording->bindings.size()) {
        return unexpected(Error{"graph copy requires an active recording and valid handles"});
    }

    const auto& from = m_recording->bindings[copy.source.index].buffer;
    const auto& to = m_recording->bindings[copy.destination.index].image;

    // The transfer pass must establish the destination layout before this command is recorded.
    if (!from.buffer || !to
        || (encode && !image_has_layout(*to, {}, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL))) {
        return unexpected(Error{"graph copy requires a buffer and transfer-destination image"});
    }

    const VkDeviceSize bytes = buffer_image_bytes(*to);

    // Full-image copies may not overrun the buffer or use an unsupported colour representation.
    if (!bytes || copy.bytes.offset > from.size || copy.bytes.size > from.size - copy.bytes.offset
        || copy.bytes.size < bytes || !(to->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        return unexpected(Error{"graph copy size or image format is unsupported"});
    }

    const VkDeviceSize texel_bytes =
        bytes / static_cast<VkDeviceSize>(to->width) / static_cast<VkDeviceSize>(to->height);

    // Vulkan requires the source byte offset to be aligned to the destination's texel block size.
    if ((from.offset + copy.bytes.offset) % texel_bytes != 0) {
        return unexpected(Error{"graph copy buffer offset is not texel-aligned"});
    }

    // Checking alone records nothing.
    if (encode) {
        record_buffer_image_copy(
            {from.buffer, from.offset + copy.bytes.offset, copy.bytes.size}, *to
        );
    }

    return {};
}
}  // namespace openrac::vk
