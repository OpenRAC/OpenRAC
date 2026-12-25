// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// ProbeLighting's diagnostic instance preparation: GPU compaction and CPU reference.

#include <algorithm>
#include <cstddef>
#include <stdexcept>

#include "common/log.h"
#include "polaris/backends/vulkan/graph/graph_execution.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/enhanced/viewer/probe_lighting.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::lighting {
std::span<const ProbeLighting::Sphere> ProbeLighting::sphere_sources() const {
    return std::span(m_spheres).first(
        show_invalid_slots || all_volume_bounds ? m_spheres.size() : m_valid_spheres
    );
}

bool ProbeLighting::prepare_gpu_spheres(const renderer::FrameInput& input, float range) {
    const auto sources = sphere_sources();

    // The reference remains usable for comparisons and failed compute preparation.
    if (!gpu_spheres || all_volume_bounds || sources.empty()) {
        return false;
    }

    // The GPU culling is tried once; a failure keeps the CPU path.
    if (!m_sphere_gpu_attempted) {
        m_sphere_gpu_attempted = true;
        std::string error;

        // A failed preparation falls back to CPU filtering for the session.
        if (!m_sphere_culling.prepare(m_spheres, error)) {
            log::warn("probe spheres use CPU filtering: {}", error);
            m_sphere_culling.release();
        }
    }

    // Without the culling shader the CPU path draws the spheres.
    if (!m_sphere_culling.shader().id()) {
        return false;
    }

    m_sphere_culling.dispatch(input.camera, range, static_cast<unsigned>(sources.size()));

    return true;
}

namespace {
// Adds the colour and depth of `framebuffer` to the sphere draw `pass`: colour drawn over, depth
// tested. Throws when they cannot be imported.
void add_target(vk::GraphExecution& execution, auto& pass, unsigned framebuffer) {
    namespace graph = renderer::graph;

    const auto colour =
        execution.import_attachment("probe sphere colour", framebuffer, graph::Aspect::Colour);
    const auto depth =
        execution.import_attachment("probe sphere depth", framebuffer, graph::Aspect::Depth);

    // The attachments must import.
    if (!colour || !depth) {
        throw std::runtime_error("cannot import probe sphere draw attachments");
    }

    pass.images.push_back(
        {*colour,
         {graph::Aspect::Colour},
         {graph::Stage::ColourOutput, graph::Access::ReadWrite, graph::Layout::ColourAttachment},
         graph::Load::Preserve}
    );
    pass.images.push_back(
        {*depth,
         {graph::Aspect::Depth},
         {graph::Stage::DepthTests, graph::Access::Read, graph::Layout::DepthAttachment},
         graph::Load::Preserve}
    );
}
}  // namespace

bool ProbeLighting::draw_gpu_spheres(renderer::RenderState& state) const {
    namespace graph = renderer::graph;
    vk::GraphExecution execution;
    auto pass = execution.make_pass("probe sphere draw");
    const auto inputs = execution.capture_graphics_reads(pass);

    // The draw cannot run without its inputs.
    if (!inputs) {
        throw std::runtime_error(inputs.error().message);
    }

    const std::array buffers{
        execution.read_buffer(
            "probe sphere vertices", m_sphere_culling.output(), graph::Stage::VertexInput
        ),
        execution
            .read_buffer("probe sphere indices", m_sphere_indices.id(), graph::Stage::VertexInput),
        execution.read_buffer(
            "probe sphere arguments", m_sphere_culling.arguments(), graph::Stage::DrawIndirect
        ),
    };

    // Every buffer must import.
    for (const auto& buffer : buffers) {
        // A failed import ends the draw.
        if (!buffer) {
            throw std::runtime_error(buffer.error().message);
        }

        pass.buffers.push_back(*buffer);
    }

    add_target(execution, pass, state.target.framebuffer);
    execution.add_pass(std::move(pass));
    bool drawn = false;

    const auto result = execution.run([&](unsigned) {
        drawn = vk::draw_indexed_indirect(m_sphere_culling.arguments(), kProbeSphereVertices);
    });

    // A failed graph run is an error.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    return drawn;
}

void ProbeLighting::prepare_cpu_spheres(const renderer::FrameInput& input, float range) {
    m_visible_spheres.clear();

    // Keep every probe sphere in range of the camera.
    for (const auto& sphere : sphere_sources()) {
        float squared = 0;

        // Squared distance from the camera.
        for (unsigned axis = 0; axis < 3; ++axis) {
            const float delta = sphere.position_radius[axis] - input.camera.position[axis];

            squared += delta * delta;
        }

        // Only spheres within range are drawn.
        if (squared <= range * range) {
            m_visible_spheres.push_back(sphere);
        }
    }

    m_sphere_buffer.write(renderer::gpu::bytes_of(m_visible_spheres), renderer::gpu::Usage::Stream);
}

void ProbeLighting::use_spheres(unsigned buffer) {
    static constexpr std::array kFields{
        renderer::gpu::VertexField{0, renderer::gpu::VertexFormat::Float4, 0},
        renderer::gpu::VertexField{
            1, renderer::gpu::VertexFormat::Float3, offsetof(Sphere, colour)
        },
    };
    const renderer::gpu::VertexStream stream{
        .buffer = buffer, .layout = {kFields, sizeof(Sphere)}, .per_instance = true
    };

    m_sphere_inputs.make({&stream, 1}, m_sphere_indices.id());
    renderer::gpu::use_inputs(m_sphere_inputs.id());
}

}  // namespace openrac::lighting
