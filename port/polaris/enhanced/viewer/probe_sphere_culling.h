// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Resident diagnostic spheres and GPU-generated visible instances and draw arguments.

#pragma once

#include <functional>
#include <optional>
#include <span>

#include "polaris/core/renderer.h"
#include "polaris/core/shader.h"
#include "polaris/gpu/buffer.h"

namespace openrac::lighting {

// Matches the existing sphere tessellation, twelve longitude by eight latitude cells.
inline constexpr unsigned kProbeSphereVertices = 12 * 8 * 6;

// Packed seven-word record shared by vertex attributes and compute storage.
struct ProbeSphere {
    std::array<float, 4> position_radius;  // World-space centre and radius.
    std::array<float, 3> colour;           // Placement status RGB.
};

// Owns resident buffers on the render thread; context must outlive the owner.
class ProbeSphereCulling {
public:
    // Releases buffers and shader while the owning context is still current.
    ~ProbeSphereCulling();
    ProbeSphereCulling() = default;
    ProbeSphereCulling(const ProbeSphereCulling&) = delete;
    ProbeSphereCulling& operator=(const ProbeSphereCulling&) = delete;
    // Uploads source records once; false with an error when compute is unavailable or allocation fails.
    [[nodiscard]] bool prepare(std::span<const ProbeSphere> spheres, std::string& error);
    // Compacts by range and frustum without CPU readback.
    void dispatch(
        const renderer::Camera& camera,
        float range,
        std::optional<unsigned> prefix_count = std::nullopt
    );

    // Returns the compaction program.
    renderer::Shader& shader() { return m_shader; }

    // Returns the compacted instance buffer, valid until release.
    unsigned output() const { return m_output.id(); }

    // Returns the storage buffer beginning with the generated indexed draw command.
    unsigned arguments() const { return m_arguments.id(); }

    // Releases resources; may be called repeatedly before the context closes.
    void release();

private:
    // Binds the buffers and sets the uniforms of a compaction of `source_count` records.
    void bind_inputs(const renderer::Camera& camera, float range, unsigned source_count);
    // Runs `compact` in a graph pass that writes the instances and draw arguments.
    void compact_in_graph(const std::function<void()>& compact) const;
    renderer::Shader m_shader;          // Compute reset and compaction program.
    renderer::gpu::Buffer m_source;     // Every sphere.
    renderer::gpu::Buffer m_output;     // Those in range, one after another.
    renderer::gpu::Buffer m_arguments;  // The indirect draw of them.
    unsigned m_count = 0;               // Resident source count, unchanged between frames.
};

}  // namespace openrac::lighting
