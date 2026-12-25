// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Implements graph_presentation.h with external swapchain images and no new allocation, submit or
// wait.
#include "polaris/backends/vulkan/graph/graph_presentation.h"

#include <bit>
#include <exception>
#include <optional>

#include "common/breadcrumbs.h"
#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/backends/vulkan/graph/graph_pipeline.h"

namespace openrac::vk::detail {
namespace {
namespace graph = renderer::graph;

// One presentation: its images, how it copies, and the command buffer it records into.
struct Presentation {
    VkCommandBuffer command;
    const ImagePtr& source;
    Image& destination;
    bool screen;
    const std::function<void()>& copy;
    const PresentationEncode& encode;
    const graph::BlitRegion* blit;
};

// Imports an HDR encode's staging image into `builder`.
Result<graph::ImageHandle> import_staging(graph::Graph& builder, const Image& staging) {
    const auto staging_state = imported_state(staging.layout);

    // A staging layout the graph cannot import is an error.
    if (!staging_state) {
        return unexpected(staging_state.error());
    }

    return builder.import_image(
        "HDR staging", {{staging.serial, 0}, 1, 1, graph::Aspect::Colour, *staging_state, false}
    );
}

// Adds the HDR encode pass from `from` into `to` or the staging image; returns what the copy
// reads after it.
Result<graph::ImageHandle> add_encode_pass(
    graph::Graph& builder,
    graph::ImageHandle from,
    graph::ImageHandle to,
    const PresentationEncode& encode
) {
    auto encoded = to;

    // An encode that writes to a staging image imports that image too.
    if (encode.staging) {
        const auto staging = import_staging(builder, *encode.staging);

        // A staging image that cannot be imported is an error.
        if (!staging) {
            return unexpected(staging.error());
        }

        encoded = *staging;
    }

    builder.add_pass(
        {"HDR encode",
         {{from, {}, {graph::Stage::ComputeShader, graph::Access::Read, graph::Layout::Sampled}},
          {encoded,
           {},
           {graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::General}}}}
    );

    return encode.staging ? encoded : from;
}

// Adds the pass that copies `copy_source` into `to`, as a blit in `commands` when scaled.
Result<void> add_copy_pass(
    graph::Graph& builder,
    const Presentation& presentation,
    graph::ImageHandle copy_source,
    graph::ImageHandle to,
    graph::CommandBuffer& commands
) {
    graph::Pass copy{
        presentation.screen ? "swapchain copy" : "offscreen presentation copy",
        {{copy_source,
          {},
          {graph::Stage::Transfer, graph::Access::Read, graph::Layout::TransferSource}},
         {to,
          {},
          {graph::Stage::Transfer, graph::Access::Write, graph::Layout::TransferDestination}}}
    };

    // A scaled copy is a blit.
    if (presentation.blit) {
        commands.blit(copy_source, to, *presentation.blit);
        const auto valid = commands.validate(copy);

        // A blit the pass does not allow is an error.
        if (!valid) {
            return unexpected(valid.error());
        }
    }

    builder.add_pass(std::move(copy));

    return {};
}

// Imports the presentation's source into `builder`.
Result<graph::ImageHandle> import_presentation_source(graph::Graph& builder, const Image& source) {
    const auto state = imported_state(source.layout);

    // Unsupported entry layouts cannot supply a complete frame to presentation.
    if (!state) {
        return unexpected(state.error());
    }

    return builder.import_image(
        "presentation source",
        {{source.serial, 0},
         1,
         1,
         graph::Aspect::Colour,
         *state,
         source.layout != VK_IMAGE_LAYOUT_UNDEFINED
             && !(source.discarded & VK_IMAGE_ASPECT_COLOR_BIT)}
    );
}

// The acquired swapchain contents are discarded; only the presentation copy defines the next screen
// image.
Result<graph::Plan> presentation_plan(
    const Presentation& presentation, graph::CommandBuffer& commands
) {
    graph::Graph builder;
    const auto from = import_presentation_source(builder, *presentation.source);

    // Swapchain handles have an independent generation namespace from renderer-owned image serials.
    const auto to = builder.import_image(
        "presentation destination",
        {{std::bit_cast<std::uint64_t>(presentation.destination.image), 2},
         1,
         1,
         graph::Aspect::Colour,
         {},
         false}
    );

    // Reject incompatible image identities before recording acquired-image barriers.
    if (!from || !to) {
        return unexpected(!from ? from.error() : to.error());
    }

    auto copy_source = *from;
    const PresentationEncode& encode = presentation.encode;

    // With an HDR encode, the source goes through it before the copy.
    if (encode.record) {
        const auto encoded = add_encode_pass(builder, *from, *to, encode);

        // An encode whose staging cannot be imported is an error.
        if (!encoded) {
            return unexpected(encoded.error());
        }

        copy_source = *encoded;
    }

    // A copy pass runs when there is no encode, or after an encode into staging.
    if (!encode.record || encode.staging) {
        // A copy the pass does not allow is an error.
        if (auto copied = add_copy_pass(builder, presentation, copy_source, *to, commands);
            !copied) {
            return unexpected(copied.error());
        }
    }

    builder.add_pass(
        {"presentation consumer",
         {{*to,
           {},
           {presentation.screen ? graph::Stage::All : graph::Stage::Transfer,
            graph::Access::Read,
            presentation.screen ? graph::Layout::Present : graph::Layout::TransferSource}}},
         {},
         graph::PassKind::Export}
    );

    return builder.compile(graph::DeclarationRetention::Retain);
}

// Whether the presentation's images and ways of copying can be recorded: it cannot borrow missing
// images or change the allocation while a callback records.
bool presentation_bindings_valid(const Presentation& p) {
    const PresentationEncode& encode = p.encode;

    return p.source && p.destination.image && p.command
           && !((!encode.record || encode.staging) && !p.copy && !p.blit)
           && !(p.blit && (encode.record || p.copy)) && p.source->image != p.destination.image
           && (!encode.staging
               || (encode.record && encode.staging->image
                   && encode.staging->image != p.source->image
                   && encode.staging->image != p.destination.image));
}

// The image bound to `resource` of the presentation's `plan`.
Image& bound_image(const Presentation& p, const graph::Plan& plan, unsigned resource) {
    const auto& description = std::get<graph::ImageDesc>(plan.resources[resource].description);

    // Generation 2 marks the swapchain image imported above.
    if (description.key.generation == 2) {
        return p.destination;
    }

    return description.key.identity == p.source->serial ? *p.source : *p.encode.staging;
}

// Applies each compiled transition of `pass` on the already chosen main or presentation command
// buffer.
void record_presentation_barriers(
    const Presentation& p, const graph::Plan& plan, const graph::PlannedPass& pass
) {
    // The first screen transition joins the semaphore wait on its submission.
    const VkPipelineStageFlags wait_stage =
        p.encode.record ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT;

    // Each transition of the pass.
    for (const auto& transition : pass.barriers) {
        auto& image = bound_image(p, plan, transition.resource);
        const bool swapchain = p.screen && &image == &p.destination;

        // Barriers on other images need no profiler zone.
        if (!swapchain) {
            record_graph_image_barrier(p.command, transition, image);
            continue;
        }

        const VkPipelineStageFlags acquire =
            transition.before.layout == graph::Layout::Undefined ? wait_stage : 0;
        const TracyPresentZone timing(
            p.command, acquire ? "Swapchain acquire transition" : "Swapchain present transition"
        );

        record_graph_image_barrier(p.command, transition, image, acquire);
    }
}

// Records the copy of a work pass: the HDR encode for the first pass when there is one, else the
// blit, else the copy callback.
void record_presentation_copy(
    const Presentation& p, unsigned index, const graph::CommandBuffer& commands
) {
    // The first pass records the HDR encode when there is one.
    if (p.encode.record && index == 0) {
        const TracyPresentZone timing(p.command, "HDR encode");

        p.encode.record();
        return;
    }

    // Copies to the swapchain get their own profiler zone.
    std::optional<TracyPresentZone> timing;

    // Only a copy to the screen is timed.
    if (p.screen) {
        timing.emplace(p.command, "Swapchain copy");
    }

    // A blit was compiled into the commands; otherwise the callback copies.
    if (!commands.commands().empty()) {
        const auto& transfer = std::get<graph::ImageBlit>(commands.commands().front());

        record_graph_blit(p.command, transfer.region, *p.source, p.destination);
    } else {
        p.copy();
    }
}

// Records work pass `index` of the presentation's `plan` inside its pipeline scope.
void record_presentation_work(
    const Presentation& p,
    const graph::Plan& plan,
    unsigned index,
    const graph::CommandBuffer& commands
) {
    const auto& pass = plan.passes[index];
    const GraphPipelineScope pipeline_pass{plan.declarations[index], {}, pass, p.command};

    crash::breadcrumb(pass.name);

    // GPU breadcrumbs mark the start of each pass.
    if (g->gpu_breadcrumbs) {
        record_gpu_breadcrumb(p.command, pass.name, false);
    }

    record_presentation_copy(p, index, commands);

    // Record each image access of the pass as done.
    for (const auto& use : plan.declarations[index].images) {
        record_graph_image_access(bound_image(p, plan, use.image.index), use, true);
    }

    // GPU breadcrumbs mark the end of each pass.
    if (g->gpu_breadcrumbs) {
        record_gpu_breadcrumb(p.command, pass.name, true);
    }
}

// Records every pass of the presentation's `plan`; native recording errors remain inside the
// presentation graph boundary.
Result<void> record_presentation_passes(
    const Presentation& p, const graph::Plan& plan, const graph::CommandBuffer& commands
) {
    // Native recording errors remain inside the presentation graph boundary.
    try {
        // The acquired image is fully copied before its external consumer can see it.
        for (unsigned index = 0; index < plan.passes.size(); ++index) {
            const auto& pass = plan.passes[index];

            const auto event =
                capture_graph_pass(plan, index, index == 0, CaptureDomain::Presentation);

            record_presentation_barriers(p, plan, pass);

            // Export phases change visibility only and must not repeat the native screen copy.
            if (pass.kind == graph::PassKind::Work) {
                record_presentation_work(p, plan, index, commands);
            }

            complete_graph_pass(plan, index, event);
        }

        return {};
    } catch (const std::exception& failure) {
        abort_frame_capture(failure.what());
        return unexpected(Error{failure.what()});
    } catch (...) {
        abort_frame_capture("presentation callback threw an unknown exception");
        return unexpected(Error{"presentation callback threw an unknown exception"});
    }
}

Result<void> record_presentation_impl(const Presentation& p) {
    // Presentation cannot borrow missing images or change the allocation while a callback records.
    if (!presentation_bindings_valid(p)) {
        return unexpected(Error{"invalid presentation graph bindings"});
    }

    // A blit must be valid for these images.
    if (p.blit) {
        const auto valid = validate_graph_blit(*p.blit, *p.source, p.destination);

        // An invalid blit stops the presentation.
        if (!valid) {
            return valid;
        }
    }

    graph::CommandBuffer commands;
    const auto plan = presentation_plan(p, commands);

    // Compilation must succeed before the presentation callback or either image changes state.
    if (!plan) {
        return unexpected(plan.error());
    }

    // Owners and swapchain fences outlive this synchronous callback, even if its recording fails.
    p.source->touched = g->recording;
    p.destination.touched = g->recording;

    // The staging image is in use for this recording too.
    if (p.encode.staging) {
        p.encode.staging->touched = g->recording;
    }

    return record_presentation_passes(p, *plan, commands);
}
}  // namespace

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
Result<void> record_presentation(
    VkCommandBuffer command,
    const ImagePtr& source,
    Image& destination,
    bool screen,
    const std::function<void()>& copy,
    const PresentationEncode& encode
) {
    return record_presentation_impl({command, source, destination, screen, copy, encode, nullptr});
}

Result<void> record_presentation_blit(
    VkCommandBuffer command,
    const ImagePtr& source,
    Image& destination,
    bool screen,
    const renderer::graph::BlitRegion& blit
) {
    const std::function<void()> no_copy;
    const PresentationEncode no_encode;

    return record_presentation_impl(
        {command, source, destination, screen, no_copy, no_encode, &blit}
    );
}
}  // namespace openrac::vk::detail
