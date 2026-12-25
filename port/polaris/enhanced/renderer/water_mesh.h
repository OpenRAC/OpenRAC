// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Water strip geometry and its live coarse attributes.

#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <map>
#include <span>
#include <vector>

#include "polaris/features/effects/effects.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/texel_buffer.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::enhanced {
// Builds one resident vertex stream per strip from the baked subdivision.
class WaterMesh {
public:
    // Loads the subdivision templates from the water `bake` whose header matches `fingerprint`.
    // Throws when it does not.
    WaterMesh(const std::filesystem::path& bake, const std::array<char, 32>& fingerprint);
    // Builds a regular subdivision template for the camera-following ocean grid.
    WaterMesh();
    // Frees the GPU resources.
    ~WaterMesh();
    WaterMesh(const WaterMesh&) = delete;
    WaterMesh& operator=(const WaterMesh&) = delete;

    // A range of baked barycentric coordinates in the shared resident vertex stream.
    struct Shape {
        // First weight and weight count.
        unsigned first = 0, count = 0;
        bool operator==(const Shape&) const = default;
    };

    // One dense vertex: its weights inside a coarse triangle.
    struct Vertex {
        // Barycentric weights.
        std::array<float, 2> weights;
        std::uint32_t triangle;  // Coarse triangle it lies in.
        bool operator==(const Vertex&) const = default;
    };

    // Triangle order is preserved, with one draw for the entire strip.
    struct Plan {
        std::vector<Vertex> vertices;        // Dense vertices of the strip.
        unsigned first_triangle = 0;         // First coarse triangle in the sources.
        renderer::gpu::Buffer buffer;        // Vertex buffer.
        renderer::gpu::VertexInputs inputs;  // How the shader reads it.
        bool upload_needed = true;           // True when the vertices changed.
        bool ocean = false;                  // True for the ocean grid.
        bool coarse = false;         // Built from the one-unit templates (water-mesh-coarse).
        std::uint64_t last_use = 0;  // Pass number of the last use, for reuse.

        // The rest heights found for one source vertex.
        struct RestLookup {
            std::array<std::uint32_t, 3> key{};  // Bit-exact XY and surface; Z stays live.
            std::vector<float> heights;          // Original candidate order preserves ties.
            bool valid = false;                  // True once looked up.
        };

        // One coarse triangle of the strip.
        struct Triangle {
            std::size_t first;  // First source vertex.
            // Corner order.
            std::array<unsigned, 3> order;
        };

        std::vector<RestLookup> rest;    // Rest lookup per source vertex.
        std::vector<Triangle> topology;  // Coarse triangles.
        bool topology_valid = false;     // True when `topology` matches the strip.
    };

    // Two texels per coarse vertex plus one animation record; the GPU fills each UV texel's ZW.
    using Source = std::array<std::array<std::uint32_t, 4>, 7>;

    // Starts one effect pass; storage is reused without retaining pointers into the frame snapshot.
    void begin_pass();
    // Resolves rest heights and geometry; animated UVs and colours never invalidate topology.
    renderer::EffectMesh prepare(
        const renderer::EffectStrip&, std::span<const renderer::EffectVertex>
    );
    // Builds the ocean grid around `eye` at water `height`, detailed within `near_radius` and drawn
    // out to `horizon`.
    renderer::EffectMesh prepare_ocean(
        const renderer::Vec3& eye, float height, float near_radius, float horizon
    );
    // Creates the vertex array and a valid dummy source view.
    bool init(std::string& error);
    // Uploads changed geometry and the collected coarse triangles.
    void upload();
    // Binds a valid unsigned source view even for the shader's original-material branch.
    void bind(const renderer::Shader&) const;
    // Draws an earlier strip plan through the shared effect shader.
    void draw(const renderer::Shader&, const renderer::EffectMesh&) const;
    // Releases GPU resources; the immutable bake remains available for reinitialisation.
    void release();
    // Publishes the cache counts as gauges.
    void finish_pass() const;

    // Returns the rest lookups, rest hits, topology builds and topology hits.
    const std::array<unsigned, 4>& cache_counts() const { return m_cache_counts; }

    // Immutable views for CPU/GPU equivalence tests and mesh diagnostics.
    const Plan& plan(std::size_t handle) const { return m_plans.at(handle); }

    // Returns the coarse sources of this pass.
    std::span<const Source> sources() const { return m_sources; }

    // Returns the baked dense weights.
    std::span<const std::array<float, 2>> weights() const { return m_weights; }

private:
    // The nearest authored layer at XY supplies static height instead of the legacy moving endpoints.
    float rest_height(
        const renderer::EffectVertex&, unsigned surface, std::vector<float>* heights = nullptr
    ) const;
    // Reads `count` rest triangles from `mesh_file` and files each under the tiles it covers.
    void read_rest_triangles(std::ifstream& mesh_file, unsigned count);
    // Reads `template_count` templates from `mesh_file`: each shape and its dense weights.
    void read_templates(std::ifstream& mesh_file, unsigned template_count);
    // Claims the next unused plan for a strip of `vertices` on `surface`: a matching plan when
    // `reuse` finds one built alike (`coarse` or not), else a new or the oldest plan. Returns
    // whether the topology matched.
    bool claim_plan(
        std::uint32_t surface,
        std::span<const renderer::EffectVertex> vertices,
        bool reuse,
        bool coarse
    );
    // Snaps each of `rest` to the rest height nearest it, keeping the lookups in `plan` with
    // `reuse`.
    void snap_to_rest(
        Plan& plan, std::vector<renderer::EffectVertex>& rest, std::uint32_t surface, bool reuse
    );
    // Builds the triangles of `plan` from the strip `rest`, each with its template; the
    // one-unit templates when `coarse`.
    void build_topology(
        Plan& plan,
        std::span<const renderer::EffectVertex> rest,
        std::uint32_t surface,
        bool reuse,
        bool coarse
    );
    // Adds a coarse source per triangle of `plan`, corners in its template's order.
    void add_sources(
        const Plan& plan,
        std::span<const renderer::EffectVertex> rest,
        const renderer::EffectUvMotion& motion
    );
    std::vector<renderer::EffectVertex> m_rest_vertices;  // Rest vertices kept for reuse.
    std::array<unsigned, 4> m_cache_counts{};         // Height lookups/hits, topology builds/hits.
    std::map<std::array<int, 4>, Shape> m_templates;  // Immutable shape-to-resident-range lookup.
    std::map<std::array<int, 4>, Shape> m_coarse_templates;  // The same shapes at one unit.
    std::vector<std::array<float, 2>> m_weights;  // Baked dense coordinates; never regenerated.
    Shape m_ocean_shape{};                        // Optional shared ocean triangle template.
    Shape m_ocean_linear{};                       // The one-triangle template of the ocean.
    std::vector<Source> m_sources;                // Owned coarse instances for this pass.
    std::vector<Plan> m_plans;                    // Reused strip-plan storage.
    std::size_t m_used = 0;                       // Plans collected during the current pass.
    std::uint64_t m_use_serial = 0;               // Pass counter for `Plan::last_use`.
    bool m_missing_template = false;              // Emit at most one unsupported-shape warning.
    renderer::gpu::TexelBuffer m_source_records;  // Dynamic coarse data, one record a triangle.
    renderer::Shader m_animation;  // Animates coarse UVs once, before dense vertex interpolation.

    // An authored rest triangle retained independently of the camera's visible strips.
    struct RestTriangle {
        unsigned surface;  // Water surface.
        // Corners in world space.
        std::array<renderer::Vec3, 3> p;
    };

    std::vector<RestTriangle> m_rest;  // Immutable authored layers.
    std::map<std::pair<int, int>, std::vector<unsigned>> m_rest_tiles;  // XY lookup into m_rest.
};
}  // namespace openrac::enhanced
