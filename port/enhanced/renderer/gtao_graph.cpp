// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Declares GTAO's image and exact buffer-range dependencies; callbacks retain the existing shader dispatches.

#include <utility>

#include "common/log.h"
#include "enhanced/renderer/gtao.h"
#include "renderer/renderer.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/graph/graph_execution.h"
#include "renderer/vulkan/graph/surface_batch.h"

namespace openrac::renderer {

namespace {
namespace graph = renderer::graph;
// All shader stages may consume the exported raw AO and prepass images after this subgraph.
constexpr graph::Stage kShaders =
    graph::Stage::VertexShader | graph::Stage::FragmentShader | graph::Stage::ComputeShader;
constexpr graph::State kRead{
    graph::Stage::ComputeShader, graph::Access::Read, graph::Layout::Buffer
};
constexpr graph::State kWrite{
    graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::Buffer
};

// Typed imports shared by the optional hierarchy, horizon shader, filter and boundary exports.
struct Inputs {
    graph::ImageHandle depth;                      // Borrowed, resolved prepass depth.
    std::optional<graph::ImageHandle> normals;     // Borrowed smooth normals, when available.
    graph::BufferHandle ao;                        // Packed RGBA8 horizon/guide output.
    std::optional<graph::BufferHandle> hierarchy;  // All min/max mip ranges in one allocation.
    std::optional<graph::ImageHandle> output;      // Optional full-resolution filter destination.
    std::uint64_t ao_bytes = 0;                    // Exact written horizon extent.
};

// Renderer names and output intent, resolved to actual allocations before any callbacks.
struct Resources {
    unsigned depth = 0;          // Single-sample source depth.
    unsigned normals = 0;        // Optional source normals.
    unsigned ao = 0;             // Horizon output storage.
    unsigned hierarchy = 0;      // Optional hierarchy storage.
    unsigned destination = 0;    // Filter framebuffer, including the default framebuffer.
    std::uint64_t ao_bytes = 0;  // Written horizon bytes.
    bool filter = false;         // Whether a separate filter pass is needed.
    bool blend = false;          // Whether the filter preserves and multiplies existing colour.
};

// Resolves optional resources while preserving the precise import error.
Result<Inputs> import_inputs(vkgl::GraphExecution& execution, const Resources& names) {
    const auto depth = execution.import_image("GTAO depth", names.depth);

    const auto ao =
        execution.import_buffer("GTAO horizons", names.ao, vkgl::InitialContents::Discard);

    // Missing required imports must fail before any pass callback runs.
    if (!depth || !ao) {
        return unexpected(!depth ? depth.error() : ao.error());
    }

    Inputs imports{*depth, {}, *ao, {}, {}, names.ao_bytes};

    // Standalone AO tests can omit prepass normals; the shader retains its existing fallback.
    if (names.normals) {
        const auto normals = execution.import_image("prepass normals", names.normals);

        // The prepass normals must import.
        if (!normals) {
            return unexpected(normals.error());
        }

        imports.normals = *normals;
    }

    // No-Hi-Z graphs neither import nor synchronise hierarchy storage.
    if (names.hierarchy) {
        const auto hierarchy = execution.import_buffer(
            "GTAO depth hierarchy", names.hierarchy, vkgl::InitialContents::Discard
        );

        // The depth hierarchy must import.
        if (!hierarchy) {
            return unexpected(hierarchy.error());
        }

        imports.hierarchy = *hierarchy;
    }

    // Fused early lighting reads raw AO, so it does not need a separate filter destination.
    if (names.filter) {
        const auto output = execution.import_attachment(
            "GTAO filter target",
            names.destination,
            graph::Aspect::Colour,
            names.blend ? vkgl::InitialContents::Preserve : vkgl::InitialContents::Discard
        );

        // The AO output must import.
        if (!output) {
            return unexpected(output.error());
        }

        imports.output = *output;
    }

    return imports;
}

// Creates image reads for whichever shader stage consumes the prepass data.
void append_reads(graph::Pass& pass, const Inputs& inputs, graph::Stage stage) {
    const graph::State state{stage, graph::Access::Read, graph::Layout::Sampled};

    pass.images.push_back({inputs.depth, {graph::Aspect::Depth}, state});

    // Only declare sampled resources actually present in this evaluation.
    if (inputs.normals) {
        pass.images.push_back({*inputs.normals, {}, state});
    }
}

// Writes every hierarchy cell once and orders each reduction against its preceding mip's exact bytes.
void declare_hierarchy(
    vkgl::GraphExecution& execution, const Inputs& inputs, std::span<const GtaoDepthLevel> levels
) {
    // Every destination range is disjoint from the preceding level's source range.
    for (unsigned level = 0; level < levels.size(); ++level) {
        const auto& destination = levels[level];
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): only Hi-Z graphs call this
        const auto& hierarchy = *inputs.hierarchy;
        auto pass = execution.make_pass("GTAO depth mip ");

        pass.name += std::to_string(level);
        pass.cull_if_unused = true;
        // The reduction indexes adjacent mip ranges relative to the allocation's start.
        pass.compute_indexed_storage = level > 0;
        pass.compute_metadata_only = level > 0;
        pass.buffers.push_back({hierarchy, {destination.offset, destination.bytes}, kWrite});

        // The first reduction reads full-resolution depth; later reductions read stored bounds.
        if (level == 0) {
            append_reads(pass, inputs, graph::Stage::ComputeShader);
        } else {
            const auto& source = levels[level - 1];

            pass.buffers.push_back({hierarchy, {source.offset, source.bytes}, kRead});
        }

        execution.add_pass(std::move(pass));
    }
}

// Declares horizon writes, optional filtering, and the state required by fused early lighting.
void declare_ao(
    vkgl::GraphExecution& execution, const Inputs& inputs, bool blend, std::uint64_t depth_bytes
) {
    auto evaluate = execution.make_pass("GTAO horizons");

    append_reads(evaluate, inputs, graph::Stage::ComputeShader);
    evaluate.buffers.push_back({inputs.ao, {0, inputs.ao_bytes}, kWrite});

    // Only the hierarchy prefix reachable by in-bounds horizon taps can contribute.
    if (inputs.hierarchy) {
        evaluate.buffers.push_back({*inputs.hierarchy, {0, depth_bytes}, kRead});
    }

    execution.add_pass(std::move(evaluate));

    // Standalone filtering reads the horizon buffer without modifying it.
    if (inputs.output) {
        auto filter = execution.make_pass("GTAO filter");

        append_reads(filter, inputs, graph::Stage::FragmentShader);
        filter.buffers.push_back(
            {inputs.ao,
             {0, inputs.ao_bytes},
             {graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Buffer}}
        );
        filter.images.push_back(
            {*inputs.output,
             {},
             {graph::Stage::ColourOutput,
              blend ? graph::Access::ReadWrite : graph::Access::Write,
              graph::Layout::ColourAttachment},
             blend ? graph::Load::Preserve : graph::Load::Discard}
        );
        execution.add_pass(std::move(filter));
    }

    auto boundary = execution.make_pass("GTAO consumers");

    append_reads(boundary, inputs, kShaders);

    // The images carry on from the pass before.
    for (auto& image : boundary.images) {
        image.continuation = true;
    }

    boundary.buffers.push_back(
        {inputs.ao, {0, inputs.ao_bytes}, {kShaders, graph::Access::Read, graph::Layout::Buffer}}
    );
    boundary.kind = graph::PassKind::Export;
    execution.add_pass(std::move(boundary));
}

}  // namespace

bool Gtao::execute_graph(
    const FrameInput& input,
    const RenderTarget& target,
    bool apply_to_colour,
    bool evaluate_only,
    bool hi_z
) {
    vkgl::GraphExecution execution;

    const Resources names{
        m_sampled_depth,
        target.normal_texture,
        m_ao_buffer,
        hi_z ? m_hi_z.buffer() : 0,
        apply_to_colour ? target.framebuffer : m_visibility.id(),
        static_cast<std::uint64_t>(m_ao_width) * static_cast<unsigned>(m_ao_height) * 4,
        !evaluate_only,
        apply_to_colour
    };
    const auto imported = import_inputs(execution, names);

    // A failed import skips GTAO this frame.
    if (!imported) {
        log::error("GTAO graph: {}", imported.error().message);
        return false;
    }

    const Inputs& imports = *imported;
    std::uint64_t depth_bytes = 0;

    // The graph contains no hierarchy producers when full-resolution sampling is selected.
    if (hi_z) {
        const auto& last = m_hi_z.sampled_levels().back();

        depth_bytes = last.offset + last.bytes;
        declare_hierarchy(execution, imports, m_hi_z.levels());
    }

    declare_ao(execution, imports, apply_to_colour, depth_bytes);
    const unsigned mip_count = hi_z ? static_cast<unsigned>(m_hi_z.levels().size()) : 0;

    // The executor invokes this callback synchronously on the render thread, after each entry barrier.
    const auto result = execution.run([&](unsigned pass) {
        // Only hierarchy passes precede the horizon dispatch; the optional filter follows it.
        if (pass < mip_count) {
            m_hi_z.build_level(m_sampled_depth, pass);
        } else if (pass == mip_count) {
            evaluate(input, target, hi_z);
        } else {
            filter(input, target, apply_to_colour);
        }
    });

    // Keep execution errors visible instead of silently drawing an incomplete AO result.
    if (!result) {
        log::error("GTAO graph: {}", result.error().message);
        return false;
    }

    return true;
}
}  // namespace openrac::renderer
#endif
