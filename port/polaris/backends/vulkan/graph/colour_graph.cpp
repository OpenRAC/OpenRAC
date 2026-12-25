// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Implements polaris/core/frame/colour_graph_backend.h: preserved world attachments and shared graphics
// read dependencies.
#include "polaris/core/frame/colour_graph.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <utility>

#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/backends/vulkan/graph/graph_execution.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/frame/colour_graph_backend.h"
#include "polaris/core/frame/raster_pass.h"
#include "polaris/core/frame/surface_chain.h"
#include "polaris/core/renderer.h"
#include "polaris/core/settings/enhanced_rendering.h"

namespace openrac::renderer::backend {
namespace {
struct ColourLabel {
    std::string_view name;
    std::array<char, 96> storage;
    std::string overflow{};

    std::string_view with_suffix(std::string_view suffix) {
        // A name and suffix too long for the inline buffer go into the heap string.
        if (suffix.size() > storage.size() || name.size() > storage.size() - suffix.size()) {
            overflow.assign(name);
            return overflow.append(suffix);
        }

        const auto end =
            std::ranges::copy(suffix, std::ranges::copy(name, storage.begin()).out).out;

        return {storage.data(), static_cast<std::size_t>(end - storage.begin())};
    }
};

constexpr auto kShaders = graph::Stage::VertexShader | graph::Stage::FragmentShader;

// Whether a pass may sample texture `name` without declaring the read (image_settled).
bool texture_settled(unsigned name) {
    const auto* texture = vk::detail::g->textures.find(name);

    return texture && texture->image && vk::detail::image_settled(*texture->image);
}

// On Adreno, separating enhanced graphics-input preparation from preceding world
// draws improves GPU time despite a few additional raster boundaries.
bool separate_input_preparation() {
#if defined(__ANDROID__)
    constexpr std::uint32_t kQualcomm = 0x5143;

    return vk::vendor_id() == kQualcomm && renderer::enhanced_rendering_enabled();
#else
    return false;
#endif
}

// Declares the shader and vertex buffers a colour pass reads.
Result<void> colour_buffer_inputs(
    vk::GraphExecution& execution, graph::Pass& pass, const ColourInputs& inputs
) {
    // Buffer imports retain the native descriptor's actual allocation range.
    for (const unsigned buffer : inputs.buffers) {
        const auto read = execution.read_buffer("shader input", buffer, kShaders);

        // Missing storage must reject preparation rather than omit a dependency.
        if (!read) {
            return unexpected(read.error());
        }

        pass.buffers.push_back(*read);
    }

    // Geometry is resolved before the draw so the plan sees its native allocation range.
    for (const auto& buffer : inputs.geometry) {
        const auto read = execution.read_buffer(
            "vertex input", buffer.name, graph::Stage::VertexInput, buffer.instanced
        );

        // Missing geometry cannot produce a valid raster command.
        if (!read) {
            return unexpected(read.error());
        }

        pass.buffers.push_back(*read);
    }

    return {};
}

// Joins stable graphics reads to their producers before any deferred colour commands execute.
Result<void> colour_inputs(
    vk::GraphExecution& execution, graph::Pass& pass, const ColourInputs& inputs
) {
    // A buffer that cannot be read stops the pass.
    if (const auto buffers = colour_buffer_inputs(execution, pass, inputs); !buffers) {
        return buffers;
    }

    const auto append_texture = [&](unsigned texture, std::string_view label) -> Result<void> {
        const auto image = execution.read_image(label, texture, kShaders);

        // A texture that cannot be read stops the pass.
        if (!image) {
            return unexpected(image.error());
        }

        pass.images.push_back(*image);
        return {};
    };

    // Refraction reads must follow their complete colour/depth snapshot producers.
    for (const unsigned texture : inputs.textures) {
        // Each sampled input texture is read by the shaders.
        if (const auto read = append_texture(texture, "sampled input"); !read) {
            return read;
        }
    }

    // Each named raster texture is read under its own label.
    for (const auto& texture : inputs.raster_textures) {
        // Slots with no texture and textures that are always ready are skipped.
        if (texture.name && !texture_settled(texture.name)) {
            // A texture that cannot be read stops the pass.
            if (const auto read = append_texture(texture.name, texture.label); !read) {
                return read;
            }
        }
    }

    return {};
}

// The colour use of a colour pass; `overwrite` when it writes every texel.
graph::ImageUse colour_use(graph::ImageHandle colour, bool overwrite) {
    return {
        colour,
        {},
        {graph::Stage::ColourOutput,
         overwrite ? graph::Access::Write : graph::Access::ReadWrite,
         graph::Layout::ColourAttachment},
        overwrite ? graph::Load::Discard : graph::Load::Preserve
    };
}

// The depth use of a colour pass with `attachments`.
graph::ImageUse colour_depth_use(graph::ImageHandle depth, ColourAttachments attachments) {
    auto access = graph::Access::ReadWrite;

    // The attachment mode picks read, write, or both for depth.
    if (attachments == ColourAttachments::ColourDepthRead) {
        access = graph::Access::Read;
    } else if (attachments == ColourAttachments::ColourDepthWrite) {
        access = graph::Access::Write;
    }

    // An unconditional depth write can change only part of the attachment.
    return {
        depth,
        {attachments == ColourAttachments::ColourDepthStencil
             ? graph::Aspect::Depth | graph::Aspect::Stencil
             : graph::Aspect::Depth},
        {graph::Stage::DepthTests, access, graph::Layout::DepthAttachment},
        access == graph::Access::Write ? graph::Load::None : graph::Load::Preserve,
        graph::Store::Preserve,
        access == graph::Access::Write
    };
}

// Runs a colour pass's graph with the way of recording its inputs ask for.
Result<void> run_colour(
    vk::GraphExecution& execution, const std::function<void()>& record, const ColourInputs& inputs
) {
    // Synchronous recording can borrow the callback through run().
    if (!backend::collecting_surface_chain()) {
        const auto draw = [&record](unsigned) {
            record();
        };

        // Geometry or raster inputs change each frame, so the graph is not cached.
        if (!inputs.geometry.empty() || !inputs.raster_textures.empty()) {
            // Raster inputs follow the visible geometry and materials.
            return execution.run_uncached(draw);
        }

        return execution.run(draw);
    }

    // Full bucket recorders preserve state inherited between ordered draws, including their
    // outgoing state.
    if (inputs.recording == ColourRecording::Ordered) {
        return execution.run_ordered(record);
    }

    // Low-level draws retain the bindings prepared specifically for this callback.
    return execution.run_prepared(record);
}

}  // namespace

// Validates preserved attachment contents before invoking the unchanged world draw callback.
Result<void> record_colour(
    std::string_view name,
    const RenderTarget& target,
    const std::function<void()>& record,
    ColourAttachments attachments,
    ColourInputs inputs
) {
    namespace graph = renderer::graph;
    vk::GraphExecution execution;
    ColourLabel label{name, {}};
    const bool overwrite = attachments == ColourAttachments::ColourOverwrite;

    const auto colour = execution.import_attachment(
        label.with_suffix(" colour"),
        target.framebuffer,
        graph::Aspect::Colour,
        overwrite ? vk::InitialContents::Discard : vk::InitialContents::Preserve
    );

    // Partial geometry and blending require the incoming colour image.
    if (!colour) {
        return unexpected(colour.error());
    }

    auto pass = execution.make_pass(name);
    const bool has_depth = attachments != ColourAttachments::Colour && !overwrite;

    pass.images.reserve(1 + has_depth + inputs.textures.size() + inputs.raster_textures.size());
    pass.buffers.reserve(inputs.buffers.size() + inputs.geometry.size());
    pass.images.push_back(colour_use(*colour, overwrite));

    // Depth-free sky must not require initialized depth or advertise a depth writer.
    if (has_depth) {
        const auto depth = execution.import_attachment(
            label.with_suffix(" depth"), target.framebuffer, graph::Aspect::Depth
        );

        // World colour retains the depth established by its prepass.
        if (!depth) {
            return unexpected(depth.error());
        }

        pass.images.push_back(colour_depth_use(*depth, attachments));
    }

    const auto declared = colour_inputs(execution, pass, inputs);

    // A rejected input prevents the enclosing plan from issuing any deferred commands.
    if (!declared) {
        return unexpected(declared.error());
    }

    // Prepared diagnostic shaders can borrow their already bound probe data.
    if (inputs.bound_shader_reads) {
        const auto captured = execution.capture_graphics_reads(pass);

        // Reads that cannot be captured stop the pass.
        if (!captured) {
            return unexpected(captured.error());
        }
    }

    execution.add_pass(std::move(pass));

    return run_colour(execution, record, inputs);
}

Result<void> prepare_colour_reads(std::string_view name) {
    vk::GraphExecution execution;
    auto reads = execution.make_pass(name);

    reads.separate = separate_input_preparation();
    const auto captured = execution.capture_graphics_reads(reads);

    // A malformed shared descriptor cannot be used by later colour draws.
    if (!captured) {
        return unexpected(captured.error());
    }

    execution.add_pass(std::move(reads));

    // The work here is visibility preparation; geometry follows with the same bound inputs.
    return execution.run_prepared([](unsigned) {}, graph::PlanCache::Imports::Rebind);
}

Result<void> prepare_raster_reads(std::string_view name, RasterInputs inputs) {
    vk::GraphExecution execution;
    auto pass = execution.make_pass(name);

    pass.separate = separate_input_preparation();

    pass.kind = graph::PassKind::Export;
    pass.images.reserve(inputs.textures.size());
    pass.buffers.reserve(inputs.geometry.size());

    // Visibility preparation has selected the exact vertex allocations used by the draw.
    for (const auto& geometry : inputs.geometry) {
        const auto read = execution.read_buffer(
            "vertex input", geometry.name, graph::Stage::VertexInput, geometry.instanced
        );

        // A geometry buffer that cannot be read stops the pass.
        if (!read) {
            return unexpected(read.error());
        }

        pass.buffers.push_back(*read);
    }

    // Each sampled input texture is read by the shaders.
    for (const auto& texture : inputs.textures) {
        // Slots with no texture and textures that are always ready are skipped.
        if (!texture.name || texture_settled(texture.name)) {
            continue;
        }

        const auto read = execution.read_image("sampled input", texture.name, kShaders);

        // A texture that cannot be read stops the pass.
        if (!read) {
            return unexpected(read.error());
        }

        pass.images.push_back(*read);
    }

    execution.add_pass(std::move(pass));

    // The selected geometry and textures can change with visibility.
    return execution.run_uncached();
}

namespace {

// Declares the prepass's normal attachment on `pass`; its image, or the import's error.
Result<graph::ImageHandle> prepass_normals(
    vk::GraphExecution& execution, unsigned framebuffer, graph::Pass& pass
) {
    const auto normal = execution.import_attachment(
        "prepass normals", framebuffer, graph::Aspect::Colour, vk::InitialContents::Discard
    );

    // A normal attachment that cannot be imported stops the prepass.
    if (!normal) {
        return unexpected(normal.error());
    }

    pass.images.push_back(
        {*normal,
         {},
         {graph::Stage::ColourOutput, graph::Access::Write, graph::Layout::ColourAttachment},
         graph::Load::Clear}
    );

    return *normal;
}

// Adds the export pass that hands the prepass's normals to the passes that sample them.
void add_prepass_consumers(vk::GraphExecution& execution, graph::ImageHandle normals) {
    auto consumers = execution.make_pass("prepass consumers");

    consumers.images.push_back(
        {normals,
         {},
         {graph::Stage::ComputeShader | graph::Stage::FragmentShader,
          graph::Access::Read,
          graph::Layout::Sampled}}
    );
    consumers.images.back().continuation = true;
    consumers.kind = graph::PassKind::Export;
    execution.add_pass(std::move(consumers));
}

}  // namespace

Result<void> record_surface_prepass(
    unsigned framebuffer, bool normals, bool multisample, const std::function<void()>& record
) {
    namespace graph = renderer::graph;
    const auto* target_depth = vk::detail::target_of(framebuffer).depth;

    // The default depth image can exist while detached from the active framebuffer.
    if (!target_depth) {
        return unexpected(Error{"depth prepass requires an attached depth image"});
    }

    vk::GraphExecution execution;

    const auto depth = execution.import_attachment(
        "prepass depth", framebuffer, graph::Aspect::Depth, vk::InitialContents::Discard
    );

    // A depth attachment that cannot be imported stops the prepass.
    if (!depth) {
        return unexpected(depth.error());
    }

    auto pass = execution.make_pass(normals ? "depth/normal prepass" : "depth prepass");

    pass.images.push_back(
        {*depth,
         {static_cast<graph::Aspect>(target_depth->aspect)},
         {graph::Stage::DepthTests, graph::Access::Write, graph::Layout::DepthAttachment},
         graph::Load::Clear}
    );

    std::optional<graph::ImageHandle> normals_image;

    // Normal output has a separate colour attachment on the prepass framebuffer.
    if (normals) {
        const auto normal = prepass_normals(execution, framebuffer, pass);

        // A normal attachment that cannot be imported stops the prepass.
        if (!normal) {
            return unexpected(normal.error());
        }

        normals_image = *normal;
    }

    execution.add_pass(std::move(pass));

    // Lighting samples single-sample normals. Multisample attachments are resolved first.
    if (normals_image && !multisample) {
        add_prepass_consumers(execution, *normals_image);
    }

    return execution.run_prepared(record);
}
}  // namespace openrac::renderer::backend
