// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Canonical allocation bindings and entry contents for Vulkan graph recordings.
#include <algorithm>
#include <bit>

#include "common/profiler.h"
#include "common/stats.h"
#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/backends/vulkan/graph/graph_execution.h"
#include "polaris/backends/vulkan/graph/graph_execution_internal.h"
#include "polaris/backends/vulkan/graph/surface_batch.h"

namespace openrac::vk {
namespace graph = renderer::graph;

Result<graph::ImageHandle> GraphExecution::create_transient_colour(
    std::string_view name, std::array<int, 2> extent
) {
    using namespace detail;

    // A transient image needs an open context, a graph not yet run and not being collected, and a
    // valid size.
    if (!g || !g->open || m_recording->executed || detail::collecting_surface_chain()
        || !image_extent_valid(extent[0], extent[1])) {
        return unexpected(Error{"invalid transient colour image or recording scope"});
    }

    // Owned transfer commands validate against this metadata before a backing image exists.
    auto image = std::make_shared<Image>();

    image->serial = ++g->image_serial;
    image->format = format_of(renderer::gpu::Format::Rgba8).vk;
    image->usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    image->width = extent[0];
    image->height = extent[1];
    const auto handle = m_recording->import_image(name, std::move(image), false);

    // Only an imported image is marked transient.
    if (handle) {
        m_recording->transient_images.push_back(handle->index);
        m_recording->bindings[handle->index].transient_image = true;
    }

    return handle;
}

namespace {

// A backing image and the last pass that uses it so far.
struct TransientSlot {
    detail::ImagePtr image;
    unsigned last;
};

// The backing images of a recording's transient images, and which each image uses.
struct TransientPlacement {
    std::vector<TransientSlot> slots;
    std::vector<std::pair<unsigned, std::size_t>> placements;  // Binding index, slot index.
};

// An error unless each use of a transient image is the full target or source of a transfer in a
// work pass.
Result<void> check_transient_uses(
    const graph::Graph& graph, std::span<const detail::GraphBinding> bindings
) {
    // Check every use of a transient image before any memory is given out.
    for (const auto& pass : graph.passes()) {
        // Each image use of the pass.
        for (const auto& use : pass.images) {
            const bool transfer = use.state.layout == graph::Layout::TransferSource
                                  || use.state.layout == graph::Layout::TransferDestination;

            // A transient image may only be the full target or source of a transfer in a work pass.
            if (bindings[use.image.index].transient_image
                && (pass.kind != graph::PassKind::Work || !transfer || use.partial_write)) {
                return unexpected(
                    Error{pass.name + ": transient images require complete owned transfers"}
                );
            }
        }
    }

    return {};
}

// Places each of `transient_images`, sorted by first use, in the first slot whose last use is
// before its first, making a new backing image where none is free.
Result<TransientPlacement> place_transient_images(
    const graph::Plan& plan,
    std::span<const unsigned> transient_images,
    std::span<const detail::GraphBinding> bindings
) {
    using namespace detail;
    TransientPlacement placed;

    placed.slots.reserve(transient_images.size());
    placed.placements.reserve(transient_images.size());

    // Place each transient image in the first slot whose last use is before its first.
    for (const auto index : transient_images) {
        const auto& lifetime = plan.resources[index];

        // An image the plan never uses needs no memory.
        if (!lifetime.first || !lifetime.last) {
            continue;
        }

        const auto& request = *bindings[index].image;

        auto slot = std::ranges::find_if(placed.slots, [&](const TransientSlot& candidate) {
            return candidate.last < *lifetime.first && candidate.image->width == request.width
                   && candidate.image->height == request.height;
        });

        // A free slot of the same size takes the image.
        if (slot != placed.slots.end()) {
            slot->last = *lifetime.last;
            placed.placements
                .emplace_back(index, static_cast<std::size_t>(slot - placed.slots.begin()));
            continue;
        }

        auto image = make_image(
            format_of(renderer::gpu::Format::Rgba8),
            request.width,
            request.height,
            1,
            VK_SAMPLE_COUNT_1_BIT
        );

        // An image that cannot be made stops the run.
        if (!image) {
            return unexpected(Error{"could not allocate transient graph image"});
        }

        placed.placements.emplace_back(index, placed.slots.size());
        placed.slots.push_back({std::move(image), *lifetime.last});
    }

    return placed;
}

// Counts the memory of the transient images, with stats on.
void gauge_transient_images(const TransientPlacement& placed) {
    VkDeviceSize bytes = 0;

    // Add each slot's allocation size.
    for (const auto& slot : placed.slots) {
        VmaAllocationInfo info{};

        vmaGetAllocationInfo(detail::g->allocator, slot.image->allocation, &info);
        bytes += info.size;
    }

    stats::gauge("graph transient image bytes", double(bytes));
    stats::gauge("graph transient logical images", double(placed.placements.size()));
    stats::gauge("graph transient backing images", double(placed.slots.size()));
}

}  // namespace

Result<void> GraphExecution::Recording::allocate_transient_images(const graph::Plan& plan) {
    const profiling::Zone timing("Allocate transient graph images");

    // A transient image used other than as a whole transfer stops the run.
    if (auto uses = check_transient_uses(graph, bindings); !uses) {
        return uses;
    }

    // First-fit over inclusive lifetimes. Images in the same pass must remain independent.
    std::ranges::sort(transient_images, {}, [&](unsigned index) {
        return plan.resources[index].first;
    });
    const auto placed = place_transient_images(plan, transient_images, bindings);

    // An image that cannot be made stops the run.
    if (!placed) {
        return unexpected(placed.error());
    }

    // Publish bindings only after all allocations succeeded.
    for (const auto& [index, slot] : placed->placements) {
        bindings[index].image = placed->slots[slot].image;
    }

    // With stats on, count the memory of the transient images.
    if (stats::enabled()) {
        gauge_transient_images(*placed);
    }

    return {};
}

Result<graph::ImageHandle> GraphExecution::import_image(
    std::string_view name, unsigned texture, InitialContents contents
) {
    using namespace detail;

    // End pending attachment work before observing its completed layout and discard state.
    if (!g || !g->open) {
        return unexpected(Error{"graph image import requires Vulkan"});
    }

    const auto* found = g->textures.find(texture);

    // Pending attachment work on the image ends before its state is read.
    if (found && found->image) {
        end_rendering_for(found->image.get());
        found->image->pass_written = true;
    }

    // Only a texture with an image can be imported.
    if (!found || !found->image) {
        return unexpected(Error{"graph image import requires a texture allocation"});
    }

    return m_recording->import_image(name, found->image, contents == InitialContents::Preserve);
}

namespace {

// Adds to `description` a range for each run of mips of `plane` and `layer` whose contents differ
// from the image's default state.
void add_mip_runs(
    graph::ImageDesc& description,
    const detail::Image& image,
    graph::Aspect plane,
    unsigned layer,
    bool defined
) {
    // Group mips with the same contents into one range; `mip` moves in the inner loop.
    for (unsigned mip = 0; mip < description.mips;) {
        auto entry = detail::image_contents(image, plane, mip, layer);

        entry.defined &= defined;
        const unsigned first = mip++;

        // Extend the run while the next mip has the same contents.
        while (mip < description.mips) {
            auto next = detail::image_contents(image, plane, mip, layer);

            next.defined &= defined;

            // A different mip ends the run.
            if (next != entry) {
                break;
            }

            ++mip;
        }

        // A run that differs from the image's default state is recorded.
        if (entry != graph::ImageContents{description.initial, description.defined}) {
            description.initial_ranges.push_back({{plane, first, mip - first, layer}, entry});
        }
    }
}

// Describes the entry contents of an image that tracks its subresources' states.
void describe_tracked(graph::ImageDesc& description, const detail::Image& image, bool defined) {
    description.initial = image.uniform_contents.state;
    description.defined = defined && image.uniform_contents.defined;

    // With one state for the whole image there are no ranges.
    if (image.subresource_contents.empty()) {
        return;
    }

    // With mixed states, each run of matching mips becomes an initial range, for each aspect the
    // image has.
    for (auto plane : {graph::Aspect::Colour, graph::Aspect::Depth, graph::Aspect::Stencil}) {
        // Aspects the image lacks are skipped.
        if (!(image.aspect & static_cast<unsigned>(plane))) {
            continue;
        }

        // Each layer of the image.
        for (unsigned layer = 0; layer < description.layers; ++layer) {
            add_mip_runs(description, image, plane, layer, defined);
        }
    }
}

// Describes the entry contents of an image with one layout; `written` names aspects the open pass
// drew into. An error when the graph cannot import the layout.
Result<void> describe_untracked(
    graph::ImageDesc& description,
    const detail::Image& image,
    bool defined,
    VkImageAspectFlags written
) {
    const auto state = detail::imported_state(image.layout);

    // A layout the graph cannot import is an error.
    if (!state) {
        return unexpected(state.error());
    }

    const VkImageAspectFlags sampled = (image.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0
                                           ? VK_IMAGE_ASPECT_DEPTH_BIT
                                           : VK_IMAGE_ASPECT_COLOR_BIT;

    description.initial = *state;
    const bool has_layout = image.layout != VK_IMAGE_LAYOUT_UNDEFINED;

    const auto has_contents = [&](VkImageAspectFlags plane) {
        return defined && ((written & plane) || (has_layout && !(image.discarded & plane)));
    };
    description.defined = has_contents(sampled);

    // A stencil aspect whose contents differ from depth gets its own initial range.
    if (image.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
        const bool stencil = has_contents(VK_IMAGE_ASPECT_STENCIL_BIT);

        // The stencil differs from the depth's defined state.
        if (stencil != description.defined) {
            description.initial_ranges.push_back({{graph::Aspect::Stencil}, {*state, stencil}});
        }
    }

    return {};
}

}  // namespace

Result<graph::ImageHandle> GraphExecution::Recording::import_image(
    std::string_view name, detail::ImagePtr image, bool defined, VkImageAspectFlags written
) {
    using namespace detail;
    const graph::Aspect aspect = static_cast<graph::Aspect>(image->aspect);

    auto& description = image_description;

    description.key = image->serial
                          ? graph::ResourceKey{image->serial, 0}
                          : graph::ResourceKey{std::bit_cast<std::uint64_t>(image->image), 2};
    description.mips = static_cast<unsigned>(image->levels);
    description.layers = image->layers;
    description.aspects = aspect;
    description.initial_ranges.clear();

    // Tracked images import their per-subresource states.
    if (tracks_subresources(*image)) {
        describe_tracked(description, *image, defined);
    } else if (auto described = describe_untracked(description, *image, defined, written);
               !described) {
        // A layout the graph cannot import is an error.
        return unexpected(described.error());
    }

    const auto handle = graph.import_image(name, description);

    // Aliased imports must agree on allocation metadata and entry contents.
    if (!handle) {
        return unexpected(handle.error());
    }

    bindings.resize(std::max(bindings.size(), std::size_t(handle->index) + 1));
    bindings[handle->index] = {std::move(image), {}, !defined};

    return *handle;
}

namespace {

// The image of `framebuffer`'s colour or `depth` attachment; null when it has none.
detail::ImagePtr attachment_owner(unsigned framebuffer, bool depth) {
    using namespace detail;

    // The default framebuffer is owned directly by the context.
    if (framebuffer == 0) {
        return depth ? g->default_depth : g->default_colour;
    }

    const auto* target = g->framebuffers.find(framebuffer);

    // An unknown framebuffer has no attachment.
    if (target == nullptr) {
        return nullptr;
    }

    const unsigned texture = depth ? target->depth_texture : target->colour_texture;
    const unsigned renderbuffer = depth ? target->depth_renderbuffer : target->colour_renderbuffer;

    // Texture attachments and renderbuffer attachments have different lifetime owners.
    if (const auto* found = g->textures.find(texture)) {
        return found->image;
    }

    // A renderbuffer attachment, when there is one.
    if (const auto* render = g->renderbuffers.find(renderbuffer)) {
        return render->image;
    }

    return nullptr;
}

// The aspects of attachment `owner` the open pass has written, which the graph draws on into; 0,
// after ending the open pass's work on it, when that pass has not used it.
VkImageAspectFlags open_pass_writes(const detail::Image& owner, bool depth) {
    using namespace detail;
    // An attachment the open pass has drawn into already: the graph draws on in that pass (its
    // layout is the attachment's), rather than storing and loading the whole frame for the next.
    const bool open = g->rendering && g->pass.deferred
                      && &owner == (depth ? g->rendering_target.depth : g->rendering_target.colour);
    const auto& pass = g->pass;

    const bool depth_active =
        !pass.drop_depth && (pass.used_depth || pass.clear_depth || pass.clear_stencil);
    const bool colour_active = !pass.drop_colour && (pass.used_colour || pass.clear_colour);

    // An attachment the open pass has not used ends its work there.
    if (!open || !(depth ? depth_active : colour_active)) {
        end_rendering_for(&owner);
        return 0;
    }

    // A colour attachment the open pass used keeps its colour.
    if (!depth) {
        return VK_IMAGE_ASPECT_COLOR_BIT;
    }

    return pass.written_depth | (pass.clear_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u)
           | (pass.clear_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
}

}  // namespace

Result<graph::ImageHandle> GraphExecution::import_attachment(
    std::string_view name, unsigned framebuffer, graph::Aspect aspect, InitialContents contents
) {
    using namespace detail;

    // Attachment lookup is only meaningful in the context that owns these names.
    if (!g || !g->open) {
        return unexpected(Error{"graph attachment import requires Vulkan"});
    }

    // Framebuffer lookup supports one colour or depth attachment, not arbitrary aspect
    // combinations.
    if (aspect != graph::Aspect::Colour && aspect != graph::Aspect::Depth) {
        return unexpected(Error{"graph framebuffer import requires colour or depth aspect"});
    }

    // Preserved default colour may still be a deferred window copy; materialize it only when
    // contents are needed.
    if (framebuffer == 0 && aspect == graph::Aspect::Colour
        && contents == InitialContents::Preserve) {
        make_present_copy();
    }

    const bool depth = aspect == graph::Aspect::Depth;
    ImagePtr owner = attachment_owner(framebuffer, depth);

    // The framebuffer path attaches one level and one layer.
    if (!owner || owner->levels != 1 || owner->layers != 1) {
        return unexpected(Error{"invalid graph framebuffer attachment"});
    }

    const VkImageAspectFlags written = open_pass_writes(*owner, depth);

    owner->pass_written = true;

    return m_recording
        ->import_image(name, std::move(owner), contents == InitialContents::Preserve, written);
}

Result<graph::BufferHandle> GraphExecution::import_buffer(
    std::string_view name, unsigned buffer, InitialContents contents, BufferVisibility visibility
) {
    using namespace detail;
    // Storage imports must keep one GPU allocation through all graph callbacks.
    auto* found = g && g->open ? g->buffers.find(buffer) : nullptr;

    // A streaming ring region could move during a callback, so imports require stable storage.
    if (!found || !found->storage || !found->size) {
        return unexpected(Error{"graph buffer import requires nonempty storage"});
    }

    prepare_frame();
    const BufferRef region = resolve(*found);

    // Writable imports cannot move through the frame ring while callbacks use their logical ranges.
    if (region.offset != 0 || region.buffer != found->own) {
        return unexpected(Error{"graph storage import has no stable allocation"});
    }

    auto handle = m_recording->import_buffer(name, region, contents == InitialContents::Preserve);

    // Buffers that track shader reads get a visibility entry.
    if (handle && visibility == BufferVisibility::TrackShaderReads) {
        g->buffer_visibility.try_emplace(region.buffer);
    }

    return handle;
}

namespace {

// The backend's own buffers are used for host upload, transfer, shader storage/uniforms, and
// vertex/index/indirect input. Raw native allocations have no such provenance here.
constexpr auto kKnownStages = graph::Stage::Host | graph::Stage::Transfer
                              | graph::Stage::VertexInput | graph::Stage::DrawIndirect
                              | graph::Stage::VertexShader | graph::Stage::FragmentShader
                              | graph::Stage::ComputeShader;

// The allocation a buffer region lies in, and whether it is a read-only upload.
struct BufferAllocation {
    VkDeviceSize size;
    bool read_only;
};

// Returns the allocation `region` lies in: a ring chunk or the bulk texture staging buffer, both
// read-only uploads, else the region itself.
BufferAllocation buffer_allocation(const detail::BufferRef& region) {
    BufferAllocation allocation{region.size, false};

    // Read-only upload regions share ring allocations; canonicalise the allocation, not each view.
    for (const auto& slot : detail::g->frames) {
        // The frame's bulk texture staging buffer is a read-only upload.
        if (slot.bulk_texture_staging.buffer == region.buffer) {
            allocation = {slot.bulk_texture_staging.size, true};
        }

        // Ring chunks are read-only uploads.
        for (const auto& chunk : slot.chunks) {
            // The region is in this ring chunk.
            if (chunk.buffer == region.buffer) {
                allocation = {chunk.size, true};
            }
        }
    }

    return allocation;
}

// The description of the buffer `graph` imported with `key`; null when none. An earlier import
// owns the allocation's entry state, including when shader and writable views of the same buffer
// appear in different passes.
const graph::BufferDesc* imported_buffer(const graph::Graph& graph, graph::ResourceKey key) {
    const auto resources = graph.resources();

    const auto previous = std::ranges::find_if(resources, [&](const auto& resource) {
        const auto* buffer = std::get_if<graph::BufferDesc>(&resource.description);
        return buffer && buffer->key == key;
    });

    return previous != resources.end() ? &std::get<graph::BufferDesc>(previous->description)
                                       : nullptr;
}

}  // namespace

Result<graph::BufferHandle> GraphExecution::Recording::import_buffer(
    std::string_view name, detail::BufferRef region, bool defined, bool shader_read
) {
    using namespace detail;
    const BufferAllocation allocation = buffer_allocation(region);
    const VkDeviceSize allocation_size = allocation.size;
    bool read_only = allocation.read_only;

    const auto owned = g->owned_buffer_writable.find(region.buffer);
    const bool known = owned != g->owned_buffer_writable.end();

    read_only |= known && !owned->second;

    // The region must lie inside its allocation.
    if (region.offset > allocation_size || region.size > allocation_size - region.offset) {
        return unexpected(Error{"graph buffer region exceeds its allocation"});
    }

    // Buffer keys use a separate generation namespace from image serials.
    const graph::ResourceKey key{std::bit_cast<std::uint64_t>(region.buffer), 1};

    graph::State initial{
        known ? kKnownStages : graph::Stage::All,
        read_only ? graph::Access::Read : graph::Access::ReadWrite,
        graph::Layout::Buffer
    };

    // Writable buffers take their entry state from an earlier import or what is known of them.
    if (!read_only) {
        const auto* previous = imported_buffer(graph, key);

        // An earlier import of the same allocation sets the state.
        if (previous != nullptr) {
            initial = previous->initial;
        } else if (known && shader_read && defined && buffer_writes_visible()) {
            initial.access = graph::Access::Read;
            trusted_reads = true;
        }
    }

    const auto handle = graph.import_buffer(name, {key, allocation_size, initial, defined});

    // Canonical allocation identity prevents aliases from receiving conflicting histories.
    if (!handle) {
        return unexpected(handle.error());
    }

    bindings.resize(std::max(bindings.size(), std::size_t(handle->index) + 1));
    bindings[handle->index].buffer = {region.buffer, 0, allocation_size};

    return *handle;
}

}  // namespace openrac::vk
