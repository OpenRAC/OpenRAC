// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Captures image transfers, mip generation and clears as graph work.
#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/backends/vulkan/graph/graph_execution_internal.h"
#include "polaris/backends/vulkan/graph/graph_immediate_work.h"
#include "polaris/backends/vulkan/graph/graph_pipeline.h"
#include "polaris/backends/vulkan/graph/surface_batch.h"

namespace openrac::vk::detail {
namespace graph = renderer::graph;

namespace {
constexpr graph::State kRead{
    graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource
};
constexpr graph::State kWrite{
    graph::Stage::Transfer, graph::Access::Write, graph::Layout::TransferDestination
};
constexpr graph::State kBufferRead{
    graph::Stage::Transfer, graph::Access::Read, graph::Layout::Buffer
};
constexpr graph::State kBufferWrite{
    graph::Stage::Transfer, graph::Access::Write, graph::Layout::Buffer
};

graph::ImageRange range_of(VkImageSubresourceLayers layers) {
    return {
        static_cast<graph::Aspect>(layers.aspectMask),
        layers.mipLevel,
        1,
        layers.baseArrayLayer,
        layers.layerCount
    };
}

bool partial_write(const Image& image, unsigned mip, VkOffset3D offset, VkExtent3D extent) {
    return offset.x || offset.y || offset.z || mip >= static_cast<unsigned>(image.levels)
           || extent.width != static_cast<unsigned>(std::max(image.width >> mip, 1))
           || extent.height != static_cast<unsigned>(std::max(image.height >> mip, 1))
           || extent.depth != 1;
}

void require(Result<void> result) {
    // A failed graph step is turned into an exception for the legacy callers.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

// Waits for the save in `scratch` and copies it back into `region` of `destination`.
void copy_back_saved_aspect(
    NativeCommandEncoder& encoder,
    VkBuffer scratch,
    const Image& destination,
    const VkBufferImageCopy& region
) {
    VkBufferMemoryBarrier saved{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};

    saved.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    saved.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    saved.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    saved.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    saved.buffer = scratch;
    saved.size = VK_WHOLE_SIZE;
    encoder.pipeline_barrier(
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        0,
        nullptr,
        1,
        &saved,
        0,
        nullptr
    );
    count_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    encoder.copy_buffer_to_image(
        scratch, destination.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region
    );
}

// Lavapipe can overwrite the sibling aspect of a packed attachment during copies
// and resolves. Save only the affected destination region on the same command stream.
void preserve_packed_aspect(
    VkCommandBuffer command,
    Image& destination,
    VkBufferImageCopy region,
    const std::function<void()>& record
) {
    const auto other = destination.aspect & ~region.imageSubresource.aspectMask;

    // Only the quirk with a defined sibling aspect of a packed format needs the save; others
    // record as they are.
    if (!g->quirks.copy_damages_aspect || !has_stencil(destination.format) || other == 0
        || (destination.discarded & other) != 0) {
        record();
        return;
    }

    region.imageSubresource.aspectMask = other;
    // A depth texel occupies at most four bytes in a buffer, and stencil occupies one.
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

    info.size = VkDeviceSize{region.imageExtent.width} * region.imageExtent.height
                * region.imageExtent.depth * region.imageSubresource.layerCount * 4;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo memory{};

    memory.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    VkBuffer scratch = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;

    require_success(
        vmaCreateBuffer(g->allocator, &info, &memory, &scratch, &allocation, nullptr),
        "allocate packed attachment transfer scratch"
    );
    defer([scratch, allocation] { vmaDestroyBuffer(g->allocator, scratch, allocation); });

    const auto layout = destination.layout;
    NativeCommandEncoder encoder(command);

    barrier(command, destination, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    encoder.copy_image_to_buffer(
        destination.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, scratch, 1, &region
    );
    barrier(command, destination, layout);
    record();
    barrier(command, destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    copy_back_saved_aspect(encoder, scratch, destination, region);
    barrier(command, destination, layout);
}

// Returns the export pass that hands the buffers `pass` declares to the host.
graph::Pass host_readback_pass(GraphExecution& execution, const graph::Pass& pass) {
    graph::Pass host = execution.make_pass("host readback");

    host.kind = graph::PassKind::Export;
    host.buffers = pass.buffers;

    // Each buffer is read by the host after the transfer.
    for (auto& use : host.buffers) {
        use.state = {graph::Stage::Host, graph::Access::Read, graph::Layout::Buffer};
    }

    return host;
}

}  // namespace

void GraphImmediateWork::validate_in_pass(
    std::span<const ImageAccess> images, std::span<const BufferAccess> buffers, bool host_readback
) {
    // A readback to the host needs its own graph, so it cannot join the current pass.
    if (host_readback) {
        throw std::runtime_error("host readback requires a separate graph scope");
    }

    // Each image access must be declared by the current pass.
    for (const auto& use : images) {
        validate_graph_image_access(*use.image, use.range, use.state, use.partial_write);
    }

    // Each buffer access must be declared by the current pass.
    for (const auto& use : buffers) {
        validate_graph_buffer_access(use.buffer.buffer, use.range, use.state);
    }
}

void GraphImmediateWork::copy_back_states(std::span<const ImageAccess> images) {
    // Copy the final state back to images the graph does not own.
    for (const auto& use : images) {
        // Owned images have already been updated by the graph. Copy the state back for the
        // borrowed external metadata as well.
        if (tracks_subresources(*use.image) || !use.image->owner.expired()) {
            continue;
        }

        use.image->layout = layout_of(use.state.layout);

        // A full write makes the aspects defined again.
        if (use.state.access == graph::Access::Write && !use.partial_write) {
            use.image->discarded &= ~static_cast<VkImageAspectFlags>(use.range.aspects);
        }
    }
}

void GraphImmediateWork::import_accesses(
    GraphExecution& execution,
    graph::Pass& pass,
    std::span<const ImageAccess> images,
    std::span<const BufferAccess> buffers
) {
    auto& recording = *execution.m_recording;

    pass.images.reserve(images.size());
    pass.buffers.reserve(buffers.size());

    // Import each image the transfer uses.
    for (const auto& use : images) {
        auto image = use.image->owner.lock();

        // An image with no owner is borrowed, so a copy of its metadata is imported.
        if (!image) {
            // Acquired/external images borrow allocation ownership from their
            // presentation/interop scope; retain independent metadata, not a stack address.
            image = std::make_shared<Image>(*use.image);
        }

        // A write that waits for the chain leaves the image's state behind.
        image->pass_written |=
            use.state.access != graph::Access::Read && collecting_surface_chain();
        const auto handle = recording.import_image("transfer image", std::move(image), true);

        // An image that cannot be imported is an error.
        if (!handle) {
            throw std::runtime_error(handle.error().message);
        }

        pass.images.push_back(
            {*handle,
             use.range,
             use.state,
             graph::Load::None,
             graph::Store::Preserve,
             use.partial_write}
        );
    }

    // Import each buffer the transfer uses.
    for (const auto& use : buffers) {
        const auto handle = recording.import_buffer("transfer buffer", use.buffer, true);

        // A buffer that cannot be imported is an error.
        if (!handle) {
            throw std::runtime_error(handle.error().message);
        }

        pass.buffers.push_back({*handle, use.range, use.state});
    }
}

// NOLINTNEXTLINE(readability-function-size): the call site must stay a default argument
void GraphImmediateWork::transfer(
    std::string_view name,
    VkCommandBuffer command,
    std::span<const ImageAccess> images,
    std::span<const BufferAccess> buffers,
    const std::function<void()>& record,
    bool host_readback,
    std::source_location site
) {
    // A current-pass operation must match its resource contract. Independent
    // upload/readback streams still compile their own graph below.
    if (graph_pipeline_records(command)) {
        validate_in_pass(images, buffers, host_readback);
        record();
        return;
    }

    GraphExecution execution(site);

    execution.m_recording->target = command;
    auto pass = execution.make_pass(name);

    import_accesses(execution, pass, images, buffers);
    graph::Pass host;

    // A host readback adds an export pass that hands the buffers to the host.
    if (host_readback) {
        host = host_readback_pass(execution, pass);
    }

    execution.add_pass(std::move(pass));

    // The export pass runs after the transfer.
    if (host_readback) {
        execution.add_pass(std::move(host));
    }

    require(execution.run([&](unsigned) { record(); }));
    copy_back_states(images);
}

void GraphImmediateWork::copy_image(
    VkCommandBuffer command, Image& source, Image& destination, std::span<const VkImageCopy> regions
) {
    std::array<ImageAccess, 8> local{};
    std::vector<ImageAccess> multiple;
    std::span<ImageAccess> uses;

    // Up to four regions use the local array; more use the heap.
    if (regions.size() <= local.size() / 2) {
        uses = std::span(local).first(regions.size() * 2);
    } else {
        multiple.resize(regions.size() * 2);
        uses = multiple;
    }

    // Each region reads its source range and writes its destination range.
    for (std::size_t index = 0; index < regions.size(); ++index) {
        const auto& region = regions[index];

        uses[index * 2] = {&source, range_of(region.srcSubresource), kRead};
        uses[index * 2 + 1] =
            {&destination,
             range_of(region.dstSubresource),
             kWrite,
             partial_write(
                 destination, region.dstSubresource.mipLevel, region.dstOffset, region.extent
             )};
    }

    transfer("image copy", command, uses, {}, [&] {
        // A single-sample depth-stencil copy under the quirk saves the sibling aspect around it.
        if (g->quirks.copy_damages_aspect && destination.samples == VK_SAMPLE_COUNT_1_BIT
            && has_stencil(destination.format) && regions.size() == 1) {
            const auto& copy = regions.front();
            VkBufferImageCopy region{};
            region.imageSubresource = copy.dstSubresource;
            region.imageOffset = copy.dstOffset;
            region.imageExtent = copy.extent;
            preserve_packed_aspect(command, destination, region, [&] {
                NativeCommandEncoder{command}.copy_image(
                    source.image,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    destination.image,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    1,
                    &copy
                );
            });
            return;
        }
        NativeCommandEncoder{command}.copy_image(
            source.image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            destination.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            static_cast<unsigned>(regions.size()),
            regions.data()
        );
    });
}

void GraphImmediateWork::blit_image(
    VkCommandBuffer command, Image& source, Image& destination, VkImageBlit region, VkFilter filter
) {
    const auto& a = region.dstOffsets[0];
    const auto& b = region.dstOffsets[1];
    const VkOffset3D origin{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};

    const VkExtent3D extent{
        static_cast<unsigned>(std::max(a.x, b.x) - origin.x),
        static_cast<unsigned>(std::max(a.y, b.y) - origin.y),
        static_cast<unsigned>(std::max(a.z, b.z) - origin.z)
    };
    const ImageAccess uses[]{
        {&source, range_of(region.srcSubresource), kRead},
        {&destination,
         range_of(region.dstSubresource),
         kWrite,
         partial_write(destination, region.dstSubresource.mipLevel, origin, extent)}
    };
    transfer("image blit", command, uses, {}, [&] {
        NativeCommandEncoder{command}.blit_image(
            source.image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            destination.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1,
            &region,
            filter
        );
    });
}

void GraphImmediateWork::resolve_image(
    VkCommandBuffer command, Image& source, Image& destination, VkImageResolve region
) {
    const ImageAccess uses[]{
        {&source, range_of(region.srcSubresource), kRead},
        {&destination,
         range_of(region.dstSubresource),
         kWrite,
         partial_write(
             destination, region.dstSubresource.mipLevel, region.dstOffset, region.extent
         )}
    };
    transfer("colour resolve", command, uses, {}, [&] {
        NativeCommandEncoder{command}.resolve_image(
            source.image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            destination.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1,
            &region
        );
    });
}

void GraphImmediateWork::upload_image(
    VkCommandBuffer command, BufferRef source, Image& destination, VkBufferImageCopy region
) {
    const ImageAccess images[]{
        {&destination,
         range_of(region.imageSubresource),
         kWrite,
         partial_write(
             destination, region.imageSubresource.mipLevel, region.imageOffset, region.imageExtent
         )}
    };
    const BufferAccess buffers[]{{source, {source.offset, source.size}, kBufferRead}};

    transfer("image upload", command, images, buffers, [&] {
        NativeCommandEncoder{command}.copy_buffer_to_image(
            source.buffer, destination.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region
        );
    });
}

void GraphImmediateWork::read_image(
    VkCommandBuffer command, Image& source, BufferRef destination, VkBufferImageCopy region
) {
    const ImageAccess images[]{{&source, range_of(region.imageSubresource), kRead}};

    const BufferAccess buffers[]{
        {destination, {destination.offset, destination.size}, kBufferWrite}
    };
    transfer(
        "image readback",
        command,
        images,
        buffers,
        [&] {
            NativeCommandEncoder{command}.copy_image_to_buffer(
                source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination.buffer, 1, &region
            );
        },
        true
    );
}

namespace {

// The blits that make each mip of `image` from the one above, at half the size, at least 1 texel.
std::vector<VkImageBlit> mip_blits(const Image& image) {
    std::vector<VkImageBlit> blits;
    int width = image.width;
    int height = image.height;

    // Each mip is blitted from the one above at half the size, at least 1 texel.
    for (int mip = 1; mip < image.levels; ++mip) {
        const int next_width = std::max(width / 2, 1);
        const int next_height = std::max(height / 2, 1);
        VkImageBlit blit{};

        blit.srcSubresource = {image.aspect, static_cast<unsigned>(mip - 1), 0, image.layers};
        blit.srcOffsets[1] = {width, height, 1};
        blit.dstSubresource = {image.aspect, static_cast<unsigned>(mip), 0, image.layers};
        blit.dstOffsets[1] = {next_width, next_height, 1};
        blits.push_back(blit);
        width = next_width;
        height = next_height;
    }

    return blits;
}

}  // namespace

void GraphImmediateWork::generate_mipmaps(VkCommandBuffer command, const ImagePtr& image) {
    GraphExecution execution;
    auto& recording = *execution.m_recording;

    recording.target = command;
    const auto handle = recording.import_image("mipmap chain", image, true);

    // An image that cannot be imported is an error.
    if (!handle) {
        throw std::runtime_error(handle.error().message);
    }

    const std::vector<VkImageBlit> blits = mip_blits(*image);

    // Each mip is blitted from the one above.
    for (std::size_t index = 0; index < blits.size(); ++index) {
        const VkImageBlit& blit = blits[index];

        execution.add_pass(
            {"generate mip " + std::to_string(index + 1),
             {{*handle, range_of(blit.srcSubresource), kRead},
              {*handle, range_of(blit.dstSubresource), kWrite}}}
        );
    }

    execution.add_pass(
        {"sample mipmap chain",
         {{*handle,
           whole_image(*image),
           {graph::Stage::VertexShader | graph::Stage::FragmentShader | graph::Stage::ComputeShader,
            graph::Access::Read,
            graph::Layout::Sampled}}},
         {},
         graph::PassKind::Export}
    );
    require(execution.run([&](unsigned index) {
        const auto& blit = blits.at(index);
        NativeCommandEncoder{command}.blit_image(
            image->image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            image->image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1,
            &blit,
            VK_FILTER_LINEAR
        );
        count_copy(
            static_cast<unsigned>(blit.dstOffsets[1].x), static_cast<unsigned>(blit.dstOffsets[1].y)
        );
    }));
}

void GraphImmediateWork::clear_image(
    VkCommandBuffer command,
    Image& image,
    VkImageSubresourceRange range,
    VkClearColorValue colour,
    VkClearDepthStencilValue depth
) {
    // Resolve VK_REMAINING_MIP_LEVELS to a count for the graph range.
    if (range.levelCount == VK_REMAINING_MIP_LEVELS) {
        range.levelCount = static_cast<unsigned>(image.levels) - range.baseMipLevel;
    }

    // Resolve VK_REMAINING_ARRAY_LAYERS to a count for the graph range.
    if (range.layerCount == VK_REMAINING_ARRAY_LAYERS) {
        range.layerCount = image.layers - range.baseArrayLayer;
    }

    const ImageAccess use{
        &image,
        {static_cast<graph::Aspect>(range.aspectMask),
         range.baseMipLevel,
         range.levelCount,
         range.baseArrayLayer,
         range.layerCount},
        kWrite
    };
    transfer("clear image", command, std::span{&use, 1}, {}, [&] {
        // Colour images clear with a colour value, others with a depth-stencil value.
        if (range.aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) {
            NativeCommandEncoder{command}.clear_color_image(
                image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &colour, 1, &range
            );
        } else {
            NativeCommandEncoder{command}.clear_depth_stencil_image(
                image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &depth, 1, &range
            );
        }
    });
}

void GraphImmediateWork::clear_attachments(
    const std::function<void()>& record, VkImageAspectFlags aspects
) {
    GraphExecution execution;
    auto pass = execution.make_pass("clear attachments");
    const auto target = target_of(g->state.draw_framebuffer);

    // Capture the colour attachment when it is cleared.
    if (aspects & VK_IMAGE_ASPECT_COLOR_BIT) {
        capture_attachment(execution, pass, target.colour, graph::Aspect::Colour);
    }

    // Capture the depth attachment when it is cleared.
    if (aspects & VK_IMAGE_ASPECT_DEPTH_BIT) {
        capture_attachment(execution, pass, target.depth, graph::Aspect::Depth);
    }

    // Capture the stencil attachment when it is cleared.
    if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT) {
        capture_attachment(execution, pass, target.depth, graph::Aspect::Stencil);
    }

    execution.add_pass(std::move(pass));
    require(execution.run([&](unsigned) { record(); }));
}

void GraphImmediateWork::resolve_depth(
    VkCommandBuffer command,
    Image& source,
    Image& destination,
    VkRect2D area,
    VkImageAspectFlags aspects
) {
    const auto stages = graph::Stage::DepthTests | graph::Stage::ColourOutput;
    const graph::ImageRange range{static_cast<graph::Aspect>(aspects)};

    const ImageAccess uses[]{
        {&source, range, {stages, graph::Access::Read, graph::Layout::DepthAttachment}},
        {&destination,
         range,
         {stages, graph::Access::Write, graph::Layout::DepthAttachment},
         partial_write(
             destination,
             0,
             {area.offset.x, area.offset.y, 0},
             {area.extent.width, area.extent.height, 1}
         )}
    };
    const auto source_view = attachment_view(source);
    const auto destination_view = attachment_view(destination);

    const auto resolve = [&] {
        NativeCommandEncoder::note_image_work();
        VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depth.imageView = source_view;
        depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        depth.resolveImageView = destination_view;
        depth.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = area;
        rendering.layerCount = 1;

        // Resolve the depth aspect when asked.
        if (aspects & VK_IMAGE_ASPECT_DEPTH_BIT) {
            rendering.pDepthAttachment = &depth;
        }

        // Resolve the stencil aspect when asked.
        if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT) {
            rendering.pStencilAttachment = &depth;
        }

        NativeCommandEncoder{command}.begin_rendering(&rendering);
        NativeCommandEncoder{command}.end_rendering();
    };
    transfer("depth resolve", command, uses, {}, [&] {
        VkBufferImageCopy region{};
        region.imageSubresource = {aspects, 0, 0, 1};
        region.imageOffset = {area.offset.x, area.offset.y, 0};
        region.imageExtent = {area.extent.width, area.extent.height, 1};
        preserve_packed_aspect(command, destination, region, resolve);
    });

    // A full resolve makes the aspects defined again.
    if (!uses[1].partial_write) {
        destination.discarded &= ~aspects;
    }
}
}  // namespace openrac::vk::detail
