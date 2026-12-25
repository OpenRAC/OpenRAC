// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// GPU ownership and draws for the water strip meshes.

#include <cstddef>
#include <stdexcept>

#include "common/profiler.h"
#include "enhanced_viewer_shaders.h"
#include "polaris/enhanced/renderer/shader_recipe_sources.h"
#include "polaris/enhanced/renderer/water_graph.h"
#include "polaris/enhanced/renderer/water_mesh.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::enhanced {
namespace {
// Unit 13 is between the coast and wave maps and outside the probe atlas bindings.
constexpr unsigned kSourceUnit = 13;
}  // namespace

WaterMesh::~WaterMesh() {
    release();
}

bool WaterMesh::init(std::string& error) {
    const auto source = recipe_sources::water_uv();

    // The UV animation must build.
    if (!m_animation.build_compute("water authored UV animation", source, error)) {
        return false;
    }

    const Source empty{};

    m_source_records.write(
        std::as_bytes(std::span(&empty, 1)),
        renderer::gpu::Format::Rgba32Whole,
        renderer::gpu::Usage::Stream
    );

    return true;
}

void WaterMesh::upload() {
    const profiling::Zone trace("Upload water mesh");

    static constexpr std::array kFields{
        renderer::gpu::VertexField{3, renderer::gpu::VertexFormat::Whole3, 0},
    };
    // Separate fetches could mix weights and triangle indices on Radeon Vulkan.
    static_assert(offsetof(Vertex, triangle) == 2 * sizeof(std::uint32_t));
    static_assert(sizeof(Vertex) == 3 * sizeof(std::uint32_t));

    // Upload each plan of this pass that was rebuilt.
    for (auto& plan : std::span(m_plans).first(m_used)) {
        // Plans that did not change keep their buffer.
        if (!plan.upload_needed || plan.vertices.empty()) {
            continue;
        }

        const profiling::Zone upload_geometry("Upload rebuilt water strip");

        plan.buffer.write(renderer::gpu::bytes_of(plan.vertices), renderer::gpu::Usage::Static);
        plan.upload_needed = false;

        const renderer::gpu::VertexStream stream{
            .buffer = plan.buffer.id(), .layout = {kFields, sizeof(Vertex)}
        };

        plan.inputs.make({&stream, 1});
    }

    // Keep the valid dummy allocation when this pass contains no water.
    if (m_sources.empty()) {
        return;
    }

    m_source_records.write(
        renderer::gpu::bytes_of(m_sources),
        renderer::gpu::Format::Rgba32Whole,
        renderer::gpu::Usage::Stream
    );
    m_animation.use();
    m_animation.set("triangle_count", static_cast<int>(m_sources.size()));
    renderer::gpu::use_storage(0, m_source_records);
    const std::array uses{WaterBufferUse{
        m_source_records.buffer(),
        m_sources.size() * sizeof(Source),
        renderer::graph::Access::ReadWrite
    }};
    // Authored UV animation updates selected components while preserving positions, colours and source records.
    const auto result = water_compute_pass("water authored UVs", uses, [&] {
        renderer::gpu::dispatch(static_cast<unsigned>((m_sources.size() + 63) / 64), 1);
    });

    // A failed graph run is an error.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

void WaterMesh::bind(const renderer::Shader& shader) const {
    shader.set("water_coarse", kSourceUnit);
    renderer::gpu::use_texels(kSourceUnit, m_source_records);
}

void WaterMesh::draw(const renderer::Shader& shader, const renderer::EffectMesh& mesh) const {
    const profiling::Zone trace("Draw baked water mesh");
    const auto& plan = m_plans.at(mesh.handle);

    // An empty plan draws nothing.
    if (plan.vertices.empty()) {
        return;
    }

    renderer::gpu::use_inputs(plan.inputs.id());
    shader.set("water_mesh", 1);
    shader.set("water_first_triangle", plan.first_triangle);
    renderer::gpu::draw_vertices(
        renderer::gpu::Topology::Triangles, 0, static_cast<unsigned>(plan.vertices.size())
    );
    shader.set("water_mesh", 0);
}

void WaterMesh::release() {
    m_animation.release();
    m_source_records.release();

    // Release every plan's buffer.
    for (auto& plan : m_plans) {
        plan.inputs.release();
        plan.buffer.release();
        plan.upload_needed = true;
    }

    begin_pass();
}
}  // namespace openrac::enhanced
