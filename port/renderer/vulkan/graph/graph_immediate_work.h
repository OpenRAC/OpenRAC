// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Declares native transfers and attachment clears before recording.
#pragma once

#include "renderer/vulkan/vkgl_internal.h"

namespace openrac::vkgl {
class GraphExecution;
}

namespace openrac::vkgl::detail {
// The backend's one-off transfers and clears, each run as its own small graph so its barriers
// come from the declared accesses. Each step throws on failure.
class GraphImmediateWork {
public:
    // Declares materials selected after an ordered raster callback has begun.
    static void prepare_material_reads(std::span<const Sampled> textures);
    // Copies `region` from `source` to `destination` on `command`. `export_read` adds a pass that
    // hands the copied bytes to their later readers.
    static void copy_buffer(
        VkCommandBuffer command,
        BufferRef source,
        BufferRef destination,
        VkBufferCopy region,
        bool export_read = false
    );
    // Copies each of `regions` from `source` to `destination` on `command`.
    static void copy_image(
        VkCommandBuffer command,
        Image& source,
        Image& destination,
        std::span<const VkImageCopy> regions
    );
    // Blits `region` from `source` to `destination` with `filter` on `command`.
    static void blit_image(
        VkCommandBuffer command,
        Image& source,
        Image& destination,
        VkImageBlit region,
        VkFilter filter
    );
    // Resolves the multisampled `source` into `destination` over `region` on `command`.
    static void resolve_image(
        VkCommandBuffer command, Image& source, Image& destination, VkImageResolve region
    );
    // Copies `region` from the `source` buffer into `destination` on `command`.
    static void upload_image(
        VkCommandBuffer command, BufferRef source, Image& destination, VkBufferImageCopy region
    );
    // Copies `region` of `source` into the `destination` buffer for the host to read.
    static void read_image(
        VkCommandBuffer command, Image& source, BufferRef destination, VkBufferImageCopy region
    );
    // Fills each mip of `image` by blitting the one above it on `command`.
    static void generate_mipmaps(VkCommandBuffer command, const ImagePtr& image);
    // Clears `range` of `image` to `colour`, or to `depth` for a depth-stencil image, on `command`.
    static void clear_image(
        VkCommandBuffer command,
        Image& image,
        VkImageSubresourceRange range,
        VkClearColorValue colour,
        VkClearDepthStencilValue depth = {}
    );
    // Runs `record`, which clears `aspects` of the bound draw framebuffer, in a pass that declares
    // those attachments.
    static void clear_attachments(const std::function<void()>& record, VkImageAspectFlags aspects);
    // Resolves `aspects` of the depth-stencil `source` into `destination` over `area` on `command`.
    static void resolve_depth(
        VkCommandBuffer command,
        Image& source,
        Image& destination,
        VkRect2D area,
        VkImageAspectFlags aspects
    );

private:
    friend class GraphFixture;
    // Captures the target's existing contents and attachment role for draws and clears.
    static void capture_attachment(
        GraphExecution& execution,
        renderer::graph::Pass& pass,
        Image* image,
        renderer::graph::Aspect aspect
    );

    // One image a transfer touches.
    struct ImageAccess {
        Image* image;                       // Not owned; lives through the transfer.
        renderer::graph::ImageRange range;  // The subresources touched.
        renderer::graph::State state;       // How they are touched.
        bool partial_write = false;         // True when the write covers only part of them.
    };

    // One buffer a transfer touches.
    struct BufferAccess {
        BufferRef buffer;                    // The buffer and its bound range.
        renderer::graph::BufferRange range;  // The bytes touched.
        renderer::graph::State state;        // How they are touched.
    };

    // Runs `record` as one graph pass named `name` that declares `images` and `buffers`, then
    // copies the final states back to images the graph does not own. Inside a graph pass on
    // `command` the accesses are checked against that pass instead. `host_readback` adds an export
    // to the host.
    static void transfer(
        std::string_view name,
        VkCommandBuffer command,
        std::span<const ImageAccess> images,
        std::span<const BufferAccess> buffers,
        const std::function<void()>& record,
        bool host_readback = false,
        std::source_location site = std::source_location::current()
    );
    // Checks each access against the graph pass open on the stream; host readbacks cannot join it.
    static void validate_in_pass(
        std::span<const ImageAccess> images,
        std::span<const BufferAccess> buffers,
        bool host_readback
    );
    // Copies the final state of each image the graph does not own back to its metadata.
    static void copy_back_states(std::span<const ImageAccess> images);
    // Imports the images and buffers of a transfer into `execution` and declares them on `pass`.
    static void import_accesses(
        GraphExecution& execution,
        renderer::graph::Pass& pass,
        std::span<const ImageAccess> images,
        std::span<const BufferAccess> buffers
    );
};

}  // namespace openrac::vkgl::detail
