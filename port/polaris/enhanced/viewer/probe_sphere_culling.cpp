// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Diagnostic sphere compaction: immutable uploads and ordered device-written vertices/commands.

#include "polaris/enhanced/viewer/probe_sphere_culling.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

#include "enhanced_viewer_shaders.h"
#include "polaris/backends/vulkan/graph/graph_execution.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"

namespace openrac::lighting {
namespace {
// Dedicated slots follow the tiled selector's binding eight.
constexpr unsigned kSourceBinding = 9;
constexpr unsigned kOutputBinding = 10;
constexpr unsigned kCommandBinding = 11;
constexpr unsigned kWorkgroupSize = 128;
constexpr unsigned kCommandWords = 5;  // VkDrawIndexedIndirectCommand.
static_assert(sizeof(ProbeSphere) == 7 * sizeof(unsigned));
}  // namespace

ProbeSphereCulling::~ProbeSphereCulling() {
    release();
}

bool ProbeSphereCulling::prepare(std::span<const ProbeSphere> spheres, std::string& error) {
    // The native indirect path and its three storage bindings are Vulkan-only.
    if (!renderer::enhanced_rendering_available()
        || renderer::gpu::limits().storage_slots <= kCommandBinding || spheres.empty()
        || spheres.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        error = "GPU sphere compaction is unavailable";
        return false;
    }

    // A failed build leaves the CPU path.
    if (!m_shader.build_compute("probe sphere compaction", shaders::probe_spheres_comp, error)) {
        return false;
    }

    m_source.write(renderer::gpu::bytes_of(spheres), renderer::gpu::Usage::Static);
    m_output.reserve(spheres.size_bytes(), renderer::gpu::Usage::Static);
    m_arguments.reserve(kCommandWords * sizeof(unsigned), renderer::gpu::Usage::Static);
    m_count = static_cast<unsigned>(spheres.size());

    return true;
}

void ProbeSphereCulling::dispatch(
    const renderer::Camera& camera, float range, std::optional<unsigned> prefix_count
) {
    const auto source_count = std::min(prefix_count.value_or(m_count), m_count);

    bind_inputs(camera, range, source_count);
    const auto compact = [&] {
        m_shader.set("reset_command", 1);
        renderer::gpu::dispatch(1);
        renderer::gpu::finish_writes();
        m_shader.set("reset_command", 0);

        // An empty source set needs no dispatch.
        if (source_count != 0) {
            renderer::gpu::dispatch((source_count + kWorkgroupSize - 1) / kWorkgroupSize, 1);
        }
    };
    compact_in_graph(compact);
}

void ProbeSphereCulling::bind_inputs(
    const renderer::Camera& camera, float range, unsigned source_count
) {
    renderer::gpu::use_storage(kSourceBinding, m_source);
    renderer::gpu::use_storage(kOutputBinding, m_output);
    renderer::gpu::use_storage(kCommandBinding, m_arguments);
    m_shader.use();
    const auto clip = renderer::multiply(camera.projection, camera.view);

    m_shader.set("world_to_clip", clip);
    m_shader.set("camera_position", camera.position[0], camera.position[1], camera.position[2]);
    m_shader.set("draw_range", range);
    m_shader.set("source_count", static_cast<int>(source_count));
    m_shader.set("index_count", static_cast<int>(kProbeSphereVertices));
}

namespace {
// Returns the pass of the sphere draw's inputs after compaction `pass`: the compacted `output`
// read as vertices and the `arguments` read by the indirect draw.
auto draw_consumers(
    vk::GraphExecution& execution, const auto& pass, const auto& output, const auto& arguments
) {
    namespace graph = renderer::graph;
    auto consumers = execution.make_pass("probe sphere draw inputs");

    graph::shader_read_export(
        consumers,
        pass,
        graph::Stage::VertexShader | graph::Stage::FragmentShader | graph::Stage::ComputeShader
    );

    // The output feeds the vertex input and the arguments feed the indirect draw.
    for (auto& use : consumers.buffers) {
        // The output is read as vertex input.
        if (use.buffer == output) {
            use.state.stages = use.state.stages | graph::Stage::VertexInput;
        }

        // The arguments are read by the indirect draw.
        if (use.buffer == arguments) {
            use.state.stages = use.state.stages | graph::Stage::DrawIndirect;
        }
    }

    return consumers;
}
}  // namespace

void ProbeSphereCulling::compact_in_graph(const std::function<void()>& compact) const {
    namespace graph = renderer::graph;
    vk::GraphExecution execution;

    const auto source =
        execution.read_buffer("probe sphere source", m_source.id(), graph::Stage::ComputeShader);
    const auto output = execution.import_buffer("probe sphere vertices", m_output.id());
    const auto arguments = execution.import_buffer("probe sphere arguments", m_arguments.id());

    // All three buffers must import.
    if (!source || !output || !arguments) {
        throw std::runtime_error("cannot import probe sphere compute buffers");
    }

    const auto vertex_bytes = std::uint64_t{m_count} * sizeof(ProbeSphere);
    constexpr auto kArgumentBytes = kCommandWords * sizeof(unsigned);
    auto pass = execution.make_pass("probe sphere compaction");

    pass.buffers.push_back(*source);
    pass.buffers.push_back(
        {*output,
         {0, vertex_bytes},
         {graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::Buffer}}
    );
    pass.buffers.push_back(
        {*arguments,
         {0, kArgumentBytes},
         {graph::Stage::ComputeShader, graph::Access::ReadWrite, graph::Layout::Buffer}}
    );
    const auto inputs = execution.capture_compute_reads(pass, vk::ComputeInputs::UniformBlocks);

    // The pass cannot run without its inputs.
    if (!inputs) {
        throw std::runtime_error(inputs.error().message);
    }

    auto consumers = draw_consumers(execution, pass, *output, *arguments);

    execution.add_pass(std::move(pass));
    execution.add_pass(std::move(consumers));
    const auto result = execution.run([&](unsigned) { compact(); });

    // A failed graph run is an error.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

void ProbeSphereCulling::release() {
    m_shader.release();

    m_source.release();
    m_output.release();
    m_arguments.release();
    m_count = 0;
}

}  // namespace openrac::lighting
