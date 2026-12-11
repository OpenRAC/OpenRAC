// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Graph submissions for synthetic GPU fixtures that set up their own bindings.
// It implements tests/graph_fixture.h.
#include "tests/graph_fixture.h"

#include <stdexcept>
#include <utility>

#include "renderer/gl/gl.h"

#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/graph/graph_execution_internal.h"
#include "renderer/vulkan/graph/graph_immediate_work.h"
#include "renderer/vulkan/graph/graph_pipeline.h"
#include "renderer/vulkan/graph/surface_batch.h"

namespace openrac::vkgl::detail {
namespace graph = renderer::graph;

// The graph's friend that records a fixture's draw or dispatch as one declared pass.
class GraphFixture {
public:
    // Records the draw `record` makes as a raster pass that reads the bound vertices and indices
    // and writes the bound target.
    static void draw(const std::function<void()>& record);
    // Records the dispatch `record` makes as a compute pass over the bound storage buffers.
    static void dispatch(const std::function<void()>& record);

private:
    // Declares the vertex buffers bound to `program`'s attributes, and the bound index buffer, as
    // vertex-input reads of `pass`.
    static void capture_vertex_reads(
        GraphExecution& execution, graph::Pass& pass, const Program& program
    );
};

namespace {
template <class T>
// Returns the value of `result`, or throws its error's message, which fails the fixture's test.
T checked(Result<T> result) {
    // A failed graph step ends the test with its message.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    return std::move(*result);
}

// Throws the error's message of a failed `result`, which fails the fixture's test.
void checked(Result<void> result) {
    // A failed graph step ends the test with its message.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}
}  // namespace

void GraphFixture::draw(const std::function<void()>& record) {
    const auto* program = g->programs.find(g->state.program);

    // With no linked program the draw would not run, so there is nothing to record.
    if (!program || !program->linked) {
        return;
    }

    prepare_frame();
    const auto target = target_of(g->state.draw_framebuffer);

    // With no attachment or an empty target or viewport the draw writes nothing.
    if ((!target.colour && !target.depth) || target.width <= 0 || target.height <= 0
        || g->state.viewport[2] <= 0 || g->state.viewport[3] <= 0) {
        return;
    }

    GraphExecution execution;
    graph::Pass pass{"fixture raster"};

    pass.execution = graph::Stage::VertexShader | graph::Stage::FragmentShader;
    checked(execution.capture_graphics_reads(pass));
    GraphImmediateWork::capture_attachment(execution, pass, target.colour, graph::Aspect::Colour);
    GraphImmediateWork::capture_attachment(execution, pass, target.depth, graph::Aspect::Depth);

    // The stencil is an attachment of its own only while the stencil test is on.
    if (target.depth && has_stencil(target.depth->format) && g->state.stencil_test) {
        GraphImmediateWork::capture_attachment(
            execution, pass, target.depth, graph::Aspect::Stencil
        );
    }

    capture_vertex_reads(execution, pass, *program);
    execution.add_pass(std::move(pass));
    checked(execution.run([&](unsigned) { record(); }));
}

// Declares the vertex buffers bound to `program`'s attributes, and the bound index buffer, as
// vertex-input reads of `pass`.
void GraphFixture::capture_vertex_reads(
    GraphExecution& execution, graph::Pass& pass, const Program& program
) {
    auto& recording = *execution.m_recording;

    const auto input = [&](std::string_view name, BufferRef region, graph::Stage stage) {
        const auto handle = checked(recording.import_buffer(name, region, true));
        pass.buffers.push_back(
            {handle,
             {region.offset, region.size},
             {stage, graph::Access::Read, graph::Layout::Buffer}}
        );
    };
    const auto& array = vertex_array();

    // Each of the program's attributes reads its bound vertex buffer.
    for (const auto& attribute : program.compiled.attributes) {
        // An attribute past the vertex array's slots reads no buffer.
        if (attribute.location < 0 || attribute.location >= kAttributes) {
            continue;
        }

        const auto& bound = array.attributes[attribute.location];
        auto* buffer = bound.enabled ? g->buffers.find(bound.buffer) : nullptr;

        // A disabled or empty attribute reads no buffer.
        if (!buffer || !buffer->size || bound.format == VK_FORMAT_UNDEFINED) {
            continue;
        }

        input(
            "raster vertices",
            resolve(*buffer, bound.divisor == 0 || buffer->storage),
            graph::Stage::VertexInput
        );
    }

    // An indexed draw reads its index buffer too.
    if (auto* elements = g->buffers.find(array.elements); elements && elements->size) {
        input("raster indices", resolve(*elements), graph::Stage::VertexInput);
    }
}

void GraphFixture::dispatch(const std::function<void()>& record) {
    const auto* program = g->programs.find(g->state.program);

    // With no linked compute program the dispatch would not run, so there is nothing to record.
    if (!program || !program->linked || !program->compute_pipeline) {
        return;
    }

    prepare_frame();
    end_rendering(PassEnd::Compute);
    GraphExecution execution;
    graph::Pass pass{"fixture compute"};

    pass.execution = graph::Stage::ComputeShader;
    checked(execution.capture_compute_reads(pass));

    // Each of the program's storage blocks uses the buffer bound at its binding.
    for (const auto& block : program->compiled.storage) {
        // A binding past the table has no buffer.
        if (block.binding < 0 || block.binding >= static_cast<int>(kUniformBindings)) {
            continue;
        }

        const auto name = g->state.storage_bindings[block.binding];
        const auto* buffer = g->buffers.find(name);

        // An unbound or empty binding has nothing to declare.
        if (!buffer || !buffer->size) {
            continue;
        }

        const auto handle = checked(execution.import_buffer("compute storage", name));

        // Fixture kernels may update only some of the bound storage.
        std::erase_if(pass.buffers, [&](const graph::BufferUse& use) {
            return use.buffer.index == handle.index;
        });
        pass.buffers.push_back(
            {handle,
             {0, buffer->size},
             {graph::Stage::ComputeShader,
              block.read_only ? graph::Access::Read : graph::Access::ReadWrite,
              graph::Layout::Buffer}}
        );
    }

    execution.add_pass(std::move(pass));
    checked(execution.run([&](unsigned) { record(); }));
}

}  // namespace openrac::vkgl::detail
#endif

namespace openrac::test {
// Runs `draw` as a declared graph pass when the Vulkan layer runs outside the graph pipeline, and
// as it is otherwise.
void fixture_draw(const std::function<void()>& draw) {
#if defined(OPENRAC_VULKAN)
    // Only the Vulkan layer outside the graph pipeline needs the fixture's own pass.
    if (gl::is_vulkan() && !vkgl::detail::graph_pipeline_active()) {
        vkgl::detail::GraphFixture::draw(draw);
        return;
    }
#endif
    draw();
}

// Runs `dispatch` as a declared compute pass when the Vulkan layer runs outside the graph pipeline
// and no surface chain is being collected, and as it is otherwise.
void fixture_dispatch(const std::function<void()>& dispatch) {
#if defined(OPENRAC_VULKAN)
    // The fixture's pass is for Vulkan outside both the graph pipeline and a surface chain.
    if (gl::is_vulkan() && !vkgl::detail::graph_pipeline_active()
        && !vkgl::detail::collecting_surface_chain()) {
        vkgl::detail::GraphFixture::dispatch(dispatch);
        return;
    }
#endif
    dispatch();
}
}  // namespace openrac::test
