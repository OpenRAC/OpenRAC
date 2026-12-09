// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Implements raster_pass.h for OpenGL/ES and the Vulkan colour executor.
#include "renderer/frame/raster_pass.h"

#include <cstdint>
#include <stdexcept>
#include <utility>

#include "renderer/frame/colour_graph_backend.h"
#include "renderer/frame/surface_chain.h"
#include "renderer/gl/gl.h"
#include "renderer/graph/recording_scope.h"
#include "renderer/renderer.h"

namespace openrac::renderer {
namespace {

// Disjoint namespaces for GL names; default-framebuffer attachments also have nonzero keys.
constexpr std::uint64_t kColour = std::uint64_t{1} << 32;
constexpr std::uint64_t kDepth = std::uint64_t{1} << 33;
constexpr std::uint64_t kBuffer = std::uint64_t{1} << 34;

// One attachment of the raster pass: its key, aspects, state and how it is loaded.
struct Attachment {
    std::uint64_t key = 0;                     // kColour or kDepth plus the GL name.
    graph::Aspect aspect{};                    // The aspects the pass touches.
    graph::State state{};                      // How the pass uses it.
    graph::Load load = graph::Load::Preserve;  // Whether its contents are kept.
};

// Imports the preserved window or offscreen attachment with its allocated aspects.
void append_attachment(graph::Graph& graph, graph::Pass& pass, const Attachment& attachment_use) {
    const auto [key, aspect, state, load] = attachment_use;
    const bool preserve = load != graph::Load::Discard;

    const auto attachment = graph.import_image(
        "raster attachment",
        {.key = {key},
         .aspects = aspect,
         .initial = preserve ? state : graph::State{},
         .defined = preserve}
    );

    // A target the graph cannot import stops the pass with its message.
    if (!attachment) {
        throw std::runtime_error(attachment.error().message);
    }

    // Writing depth can cover only part of the existing attachment.
    const bool partial = aspect == graph::Aspect::Depth && state.access == graph::Access::Write;

    pass.images.push_back({*attachment, {aspect}, state, load, graph::Store::Preserve, partial});
}

// Imports the textures and geometry before issuing any part of the GL raster pass.
void append_inputs(graph::Graph& graph, graph::Pass& pass, RasterInputs inputs) {
    constexpr graph::State kSampled{
        graph::Stage::VertexShader | graph::Stage::FragmentShader,
        graph::Access::Read,
        graph::Layout::Sampled
    };

    // Each sampled texture is imported once, read by the vertex and fragment shaders.
    for (const RasterTexture& texture : inputs.textures) {
        // A zero name is an unbound slot with nothing to import.
        if (!texture.name) {
            continue;
        }

        const auto handle = graph.import_image(
            "raster texture",
            {.key = {texture.name},
             .mips = texture.mip_levels,
             .initial = kSampled,
             .defined = true}
        );

        // A texture the graph cannot import stops the pass with its message.
        if (!handle) {
            throw std::runtime_error(handle.error().message);
        }

        pass.images.push_back({*handle, {graph::Aspect::Colour, 0, texture.mip_levels}, kSampled});
    }

    constexpr graph::State kVertex{
        graph::Stage::VertexInput, graph::Access::Read, graph::Layout::Buffer
    };

    // Each vertex or index buffer is imported for reading as vertex input.
    for (const RasterBuffer& buffer : inputs.geometry) {
        const auto handle = graph.import_buffer(
            "raster geometry", {{kBuffer + buffer.name}, buffer.size, kVertex, true}
        );

        // A buffer the graph cannot import stops the pass with its message.
        if (!handle) {
            throw std::runtime_error(handle.error().message);
        }

        pass.buffers.push_back({*handle, {0, buffer.size}, kVertex});
    }
}

// Records an ordered GL pass on allocations supplied by the caller.
void record_gl(
    std::string_view name,
    const RenderTarget& target,
    RasterInputs inputs,
    const std::function<void()>& record
) {
    graph::Graph graph;
    auto pass = graph.make_pass(name);
    const bool overwrite = inputs.attachments == ColourAttachments::ColourOverwrite;

    append_attachment(
        graph,
        pass,
        {kColour + target.framebuffer,
         graph::Aspect::Colour,
         {graph::Stage::ColourOutput,
          overwrite ? graph::Access::Write : graph::Access::ReadWrite,
          graph::Layout::ColourAttachment},
         overwrite ? graph::Load::Discard : graph::Load::Preserve}
    );

    // Depth joins the pass unless the pass is colour only or overwrites the whole target.
    if (inputs.attachments != ColourAttachments::Colour && !overwrite) {
        auto access = graph::Access::ReadWrite;

        // Depth is read and written unless the attachments say read only or write only.
        if (inputs.attachments == ColourAttachments::ColourDepthRead) {
            access = graph::Access::Read;
        } else if (inputs.attachments == ColourAttachments::ColourDepthWrite) {
            access = graph::Access::Write;
        }

        const auto aspect = inputs.attachments == ColourAttachments::ColourDepthStencil
                                ? graph::Aspect::Depth | graph::Aspect::Stencil
                                : graph::Aspect::Depth;
        append_attachment(
            graph,
            pass,
            {kDepth + target.framebuffer,
             aspect,
             {graph::Stage::DepthTests, access, graph::Layout::DepthAttachment},
             access == graph::Access::Write ? graph::Load::None : graph::Load::Preserve}
        );
    }

    append_inputs(graph, pass, inputs);
    graph.add_pass(std::move(pass));
    const auto plan = graph.compile();

    // A plan that does not compile stops the pass with its message.
    if (!plan) {
        throw std::runtime_error(plan.error().message);
    }

    const graph::RecordingScope scope{plan->passes.front()};

    record();
}

// Resolves Vulkan's native views and buffers through the colour executor.
void record_vulkan(
    std::string_view name,
    const RenderTarget& target,
    RasterInputs inputs,
    const std::function<void()>& record
) {
    // End deferred work before borrowing the callback's prepared state.
    const auto setup = [&] {
        const auto drawn = colour_pass(
            name,
            target,
            record,
            inputs.attachments,
            {.geometry = inputs.geometry,
             .raster_textures = inputs.textures,
             .bound_shader_reads = inputs.bound_shader_reads}
        );

        // A colour pass that fails stops the raster pass with its message.
        if (!drawn) {
            throw std::runtime_error(drawn.error().message);
        }
    };
    const auto result = run_surface_setup(std::cref(setup));

    // A setup that fails stops the raster pass with its message.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}
}  // namespace

void raster_pass(
    std::string_view name,
    const RenderTarget& target,
    RasterInputs inputs,
    const std::function<void()>& record
) {
    // Vulkan records through the colour executor; GL compiles its own graph.
    if (gl::is_vulkan()) {
        record_vulkan(name, target, inputs, record);
        return;
    }

    record_gl(name, target, inputs, record);
}

Result<void> raster_reads(std::string_view name, RasterInputs inputs) {
#if defined(OPENRAC_VULKAN)
    // Only Vulkan orders the reads; under GL there is nothing to do.
    if (gl::is_vulkan()) {
        return backend::prepare_raster_reads(name, inputs);
    }
#else
    (void)name;
    (void)inputs;
#endif

    return {};
}

}  // namespace openrac::renderer
