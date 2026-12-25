// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The water mesh (water_mesh.h): the strip geometry from the bake, the ocean's own mesh, and the
// coarse attributes updated each pass.

#include "polaris/enhanced/renderer/water_mesh.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string_view>

#include "common/log.h"
#include "common/profiler.h"
#include "common/stats.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::enhanced {
namespace {
using Barycentric = std::array<double, 3>;

// The bake's dyadic longest-edge split (tools/water/water_mesh.cpp) of a template's own shape,
// stopped at `limit` units: the same midpoints, so a coarse leaf covers whole fine leaves.
void subdivide_shape(
    const std::array<std::array<double, 2>, 3>& corners,
    const std::array<Barycentric, 3>& weights,
    double limit,
    std::vector<std::array<float, 2>>& out,
    unsigned depth
) {
    std::array<std::array<double, 2>, 3> points{};

    // The triangle's corners from its barycentric weights over the template's corners.
    for (unsigned vertex = 0; vertex < 3; ++vertex) {
        // One axis at a time.
        for (unsigned axis = 0; axis < 2; ++axis) {
            // Sum the weighted corners.
            for (unsigned component = 0; component < 3; ++component) {
                points[vertex][axis] += corners[component][axis] * weights[vertex][component];
            }
        }
    }

    std::array<double, 3> lengths{};

    // Squared length of each edge.
    for (unsigned edge = 0; edge < 3; ++edge) {
        // Sum over both axes.
        for (unsigned axis = 0; axis < 2; ++axis) {
            const double delta = points[edge][axis] - points[(edge + 1) % 3][axis];

            lengths[edge] += delta * delta;
        }
    }

    const auto edge =
        static_cast<unsigned>(std::max_element(lengths.begin(), lengths.end()) - lengths.begin());

    // A short enough triangle, or one past the depth limit, is a leaf: emit its weights.
    if (depth > 64 || lengths[edge] <= limit * limit + 1e-6) {
        // Emit the triangle's three weights.
        for (const auto& weight : weights) {
            out.push_back({float(weight[1]), float(weight[2])});
        }

        return;
    }

    const auto& a = weights[edge];
    const auto& b = weights[(edge + 1) % 3];
    const auto& c = weights[(edge + 2) % 3];
    Barycentric middle{};

    // The middle of the longest edge.
    for (unsigned component = 0; component < 3; ++component) {
        middle[component] = (a[component] + b[component]) * .5;
    }

    subdivide_shape(corners, {a, middle, c}, limit, out, depth + 1);
    subdivide_shape(corners, {middle, b, c}, limit, out, depth + 1);
}

// The ocean grid's cells a side, and segments per side of each far ring.
constexpr int kOceanSegments = 32;

// A corner of an ocean triangle, relative to the grid's origin.
using OceanPoint = std::array<float, 2>;

// Adds ocean triangles to a pass's coarse sources, offset to the grid's origin at the water's
// height.
class OceanSources {
public:
    // Adds to `sources`, offsetting each corner by (x, y), at `height`.
    OceanSources(std::vector<WaterMesh::Source>& sources, float x, float y, float height)
        : m_sources(sources),
          m_x(x),
          m_y(y),
          m_height(height) {}

    // Adds the triangle a, b, c.
    void triangle(const OceanPoint& a, const OceanPoint& b, const OceanPoint& c) {
        WaterMesh::Source source{};
        const std::array points{a, b, c};

        // Each corner of the ocean triangle goes into the source as bits.
        for (unsigned i = 0; i < points.size(); ++i) {
            source[2 * std::size_t{i}] =
                {std::bit_cast<std::uint32_t>(m_x + points[i][0]),
                 std::bit_cast<std::uint32_t>(m_y + points[i][1]),
                 std::bit_cast<std::uint32_t>(m_height),
                 0x80808080u};
        }

        m_sources.push_back(source);
    }

    // Adds the quad a, b, c, d as the triangles a, b, c and b, d, c.
    void quad(OceanPoint a, OceanPoint b, OceanPoint c, OceanPoint d) {
        triangle(a, b, c);
        triangle(b, d, c);
    }

private:
    std::vector<WaterMesh::Source>& m_sources;  // The pass's sources; owned by the mesh.
    float m_x;                                  // Grid origin.
    float m_y;                                  // Grid origin.
    float m_height;                             // Water height.
};

// Adds the near ocean: a square grid of cells `spacing` wide, `near_radius` out from the origin.
void add_near_ocean(OceanSources& sources, float near_radius, float spacing) {
    // The near ocean is a square grid of cells around the camera.
    for (int row = 0; row < kOceanSegments; ++row) {
        // Two triangles per cell.
        for (int column = 0; column < kOceanSegments; ++column) {
            const float a = -near_radius + static_cast<float>(column) * spacing;
            const float b = -near_radius + static_cast<float>(row) * spacing;

            sources.quad({a, b}, {a + spacing, b}, {a, b + spacing}, {a + spacing, b + spacing});
        }
    }
}

// Adds the far ocean: rings that double in size from `near_radius` out to `horizon`.
void add_far_ocean(OceanSources& sources, float near_radius, float horizon) {
    // Both sides of each ring boundary have the same vertices and wave samples.
    for (float inner = near_radius; inner < horizon;) {
        const float outer = std::min(2 * inner, horizon);

        // The far ocean is a ring of quads out to the horizon.
        for (int segment = 0; segment < kOceanSegments; ++segment) {
            const float a = -1.f + 2.f * static_cast<float>(segment) / kOceanSegments;
            const float b = -1.f + 2.f * static_cast<float>(segment + 1) / kOceanSegments;

            sources.quad(
                {inner * a, -inner}, {inner * b, -inner}, {outer * a, -outer}, {outer * b, -outer}
            );
            sources.quad(
                {inner, inner * a}, {inner, inner * b}, {outer, outer * a}, {outer, outer * b}
            );
            sources.quad(
                {-inner * a, inner}, {-inner * b, inner}, {-outer * a, outer}, {-outer * b, outer}
            );
            sources.quad(
                {-inner, -inner * a},
                {-inner, -inner * b},
                {-outer, -outer * a},
                {-outer, -outer * b}
            );
        }

        inner = outer;
    }
}

// The counts in a water mesh file's header.
struct MeshHeader {
    unsigned triangles = 0;  // Authored rest triangles.
    unsigned templates = 0;  // Baked subdivision templates.
};

// Reads the header of the water mesh `mesh_file`; throws unless it is ORWMESH2 from the bake with
// `fingerprint`, with a bounded triangle and template count.
MeshHeader read_mesh_header(std::ifstream& mesh_file, const std::array<char, 32>& fingerprint) {
    std::array<char, 8> mesh_magic{};
    unsigned triangle_count = 0;
    unsigned template_count = 0;

    mesh_file.read(mesh_magic.data(), 8);
    mesh_file.read(reinterpret_cast<char*>(&triangle_count), 4);
    mesh_file.read(reinterpret_cast<char*>(&template_count), 4);
    std::array<char, 32> mesh_fingerprint{};

    mesh_file.read(mesh_fingerprint.data(), 32);

    // The mesh must come from the same bake as the coastline.
    if (mesh_fingerprint != fingerprint) {
        throw std::runtime_error("water mesh and coastline bakes do not match");
    }

    // The header must be ORWMESH2 with a bounded triangle and template count.
    if (!mesh_file || std::string_view(mesh_magic.data(), 8) != "ORWMESH2" || triangle_count == 0
        || triangle_count > 100000 || template_count == 0 || template_count > 4096) {
        throw std::runtime_error("missing or invalid water rest mesh; rebake water");
    }

    return {triangle_count, template_count};
}

// Throws unless every corner of a rest triangle is finite and in range.
void check_rest_corners(const std::array<renderer::Vec3, 3>& corners) {
    // Every corner must be finite and in range.
    for (const auto& point : corners) {
        // Each coordinate.
        for (const float x : point) {
            // A corner out of range is a bad bake.
            if (!std::isfinite(x) || std::abs(x) > 100000) {
                throw std::runtime_error("invalid water rest vertex");
            }
        }
    }
}

// The rest lookup key of `vertex` on `surface`: its XY bits and the surface.
std::array<std::uint32_t, 3> rest_key(const renderer::EffectVertex& vertex, std::uint32_t surface) {
    return std::array{
        std::bit_cast<std::uint32_t>(vertex.x), std::bit_cast<std::uint32_t>(vertex.y), surface
    };
}

// Returns the height of `heights` nearest `z`; `z` itself when there is none.
float nearest_height(const std::vector<float>& heights, float z) {
    float best = std::numeric_limits<float>::max();
    float result = z;

    // Take the stored height nearest the vertex.
    for (const auto height : heights) {
        // Keep the nearest.
        if (std::abs(height - z) < best) {
            best = std::abs(height - z);
            result = height;
        }
    }

    return result;
}

// The six orders of a triangle's corners, tried in turn against the templates.
constexpr unsigned kOrders[6][3] =
    {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};

// The template a strip triangle takes, and the corner order that matched it.
struct TemplateMatch {
    WaterMesh::Shape shape;  // The template's dense weights.
    const unsigned* order;   // Corner order, one of kOrders.
    bool matched;            // False when `shape` is the fallback.
};

// Returns the template of `templates` that matches the triangle `corners` in some corner order;
// `fallback` in the first order when none does.
TemplateMatch match_template(
    const std::map<std::array<int, 4>, WaterMesh::Shape>& templates,
    std::span<const renderer::EffectVertex> corners,
    WaterMesh::Shape fallback
) {
    // Try each corner order until one matches a template.
    for (const auto& candidate : kOrders) {
        const auto& a = corners[candidate[0]];
        const auto& b = corners[candidate[1]];
        const auto& c = corners[candidate[2]];

        const auto quantize = [](float x) {
            return int(std::floor(x * 256 + .5f));
        };
        const std::array<int, 4> key{
            quantize(b.x - a.x), quantize(b.y - a.y), quantize(c.x - a.x), quantize(c.y - a.y)
        };
        auto found = templates.find(key);

        // A matching template sets the shape and the corner order.
        if (found != templates.end()) {
            return {found->second, candidate, true};
        }
    }

    return {fallback, kOrders[0], false};
}
}  // namespace

WaterMesh::WaterMesh() {
    constexpr int kSteps = 32;  // Subdivide the original 50-unit ocean grid.

    const auto point = [](int x, int y) {
        return std::array{float(x) / kSteps, float(y) / kSteps};
    };

    // Fill the unit triangle with a grid of small triangles, row by row.
    for (int y = 0; y < kSteps; ++y) {
        // One upright triangle per cell along the row, and an inverted one where it fits.
        for (int x = 0; x + y < kSteps; ++x) {
            m_weights.insert(m_weights.end(), {point(x, y), point(x + 1, y), point(x, y + 1)});

            // The last diagonal row has no second triangle.
            if (x + y + 1 < kSteps) {
                m_weights.insert(
                    m_weights.end(), {point(x + 1, y), point(x + 1, y + 1), point(x, y + 1)}
                );
            }
        }
    }

    m_ocean_shape = {0, static_cast<unsigned>(m_weights.size())};
    m_ocean_linear = {static_cast<unsigned>(m_weights.size()), 3};
    m_weights.insert(m_weights.end(), {{0, 0}, {1, 0}, {0, 1}});
}

renderer::EffectMesh WaterMesh::prepare_ocean(
    const renderer::Vec3& eye, float height, float near_radius, float horizon
) {
    // A pass that needs more plans than it has adds one.
    if (m_used == m_plans.size()) {
        m_plans.emplace_back();
    }

    auto& plan = m_plans[m_used];
    const auto first = static_cast<unsigned>(m_sources.size());
    const float spacing = 2.f * near_radius / kOceanSegments;
    const float x = std::floor(eye[0] / spacing) * spacing;
    const float y = std::floor(eye[1] / spacing) * spacing;
    OceanSources sources(m_sources, x, y, height);

    add_near_ocean(sources, near_radius, spacing);
    add_far_ocean(sources, near_radius, horizon);
    const auto count = static_cast<unsigned>(m_sources.size()) - first;
    const auto weights = std::span(m_weights).subspan(m_ocean_linear.first, m_ocean_linear.count);
    const auto vertex_count = std::size_t{count} * weights.size();

    // The vertex list is built again when the plan was not the ocean's or its size changed.
    if (!plan.ocean || plan.vertices.size() != vertex_count) {
        plan.vertices.clear();
        plan.vertices.reserve(vertex_count);

        // One copy of the template per triangle.
        for (unsigned index = 0; index < count; ++index) {
            // Each vertex keeps its triangle's index.
            for (const auto& weight : weights) {
                plan.vertices.push_back({weight, index});
            }
        }

        plan.upload_needed = true;
    }

    plan.ocean = true;
    plan.topology_valid = false;
    plan.first_triangle = first;
    plan.last_use = ++m_use_serial;

    return {m_used++, vertex_count, 1};
}

WaterMesh::WaterMesh(const std::filesystem::path& path, const std::array<char, 32>& fingerprint) {
    // Keep all authored layers: the simulation shares a field, not a rest elevation.
    std::ifstream mesh_file(path.parent_path() / "water.mesh", std::ios::binary);
    const auto header = read_mesh_header(mesh_file, fingerprint);

    read_rest_triangles(mesh_file, header.triangles);
    read_templates(mesh_file, header.templates);

    // The file must end where the data does.
    if (!mesh_file || mesh_file.peek() != std::char_traits<char>::eof()) {
        throw std::runtime_error("invalid water rest mesh size");
    }

    // Each shape again from its quantised edges, split to one unit instead of half a unit, after
    // the baked ones in the same stream (water-mesh-coarse, below effects detail High).
    const auto baked = m_weights.size();

    // Each template's own split is added after the baked weights.
    for (const auto& [key, shape] : m_templates) {
        const std::array<std::array<double, 2>, 3> corners{
            {{0, 0}, {key[0] / 256., key[1] / 256.}, {key[2] / 256., key[3] / 256.}}
        };
        const auto first = static_cast<unsigned>(m_weights.size());

        subdivide_shape(corners, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}, 1., m_weights, 0);
        const auto count = static_cast<unsigned>(m_weights.size()) - first;

        m_coarse_templates.emplace(key, Shape{first, count});
    }

    log::info(
        "water mesh: {} baked vertices, {} at one unit (water-mesh-coarse)",
        baked,
        m_weights.size() - baked
    );
}

void WaterMesh::read_rest_triangles(std::ifstream& mesh_file, unsigned count) {
    m_rest.resize(count);
    std::size_t tile_references = 0;

    // Read each rest triangle and file it under the tiles it covers.
    for (unsigned i = 0; i < count; ++i) {
        auto& t = m_rest[i];

        mesh_file.read(reinterpret_cast<char*>(&t.surface), 4);
        mesh_file.read(reinterpret_cast<char*>(t.p.data()), 36);

        // Surfaces are numbered 1 to 7.
        if (t.surface < 1 || t.surface > 7) {
            throw std::runtime_error("invalid water mesh surface");
        }

        check_rest_corners(t.p);

        const int x0 = int(std::floor(std::min({t.p[0][0], t.p[1][0], t.p[2][0]})));
        const int x1 = int(std::floor(std::max({t.p[0][0], t.p[1][0], t.p[2][0]})));
        const int y0 = int(std::floor(std::min({t.p[0][1], t.p[1][1], t.p[2][1]})));
        const int y1 = int(std::floor(std::max({t.p[0][1], t.p[1][1], t.p[2][1]})));
        const auto references = std::size_t(x1 - x0 + 1) * std::size_t(y1 - y0 + 1);

        tile_references += references;

        // The tile references are capped, per triangle and in total.
        if (references > 100000 || tile_references > std::size_t{4} * 1024 * 1024) {
            throw std::runtime_error("water rest triangle exceeds spatial budget");
        }

        // File the triangle under every tile its bounds cover.
        for (int y = y0; y <= y1; ++y) {
            // One tile at a time.
            for (int x = x0; x <= x1; ++x) {
                m_rest_tiles[{x, y}].push_back(i);
            }
        }
    }
}

void WaterMesh::read_templates(std::ifstream& mesh_file, unsigned template_count) {
    m_weights = {{{0, 0}}, {{1, 0}}, {{0, 1}}};
    std::size_t dense_vertices = 0;

    // Read each template's shape and its dense weights.
    for (unsigned i = 0; i < template_count; ++i) {
        std::array<int, 4> shape{};
        unsigned count = 0;

        mesh_file.read(reinterpret_cast<char*>(shape.data()), 16);
        mesh_file.read(reinterpret_cast<char*>(&count), 4);
        dense_vertices += count;

        // A template is whole triangles, within the vertex budget.
        if (count == 0 || count % 3 != 0 || dense_vertices > std::size_t{4} * 1024 * 1024) {
            throw std::runtime_error("invalid baked water mesh vertex count");
        }

        const auto first = static_cast<unsigned>(m_weights.size());

        // Each shape is baked once.
        if (!m_templates.emplace(shape, Shape{first, count}).second) {
            throw std::runtime_error("duplicate water mesh shape");
        }

        m_weights.resize(first + count);
        mesh_file.read(
            reinterpret_cast<char*>(m_weights.data() + first),
            static_cast<std::streamsize>(count) * 8
        );

        // Every weight must be a point inside the triangle.
        for (const auto& w : std::span(m_weights).subspan(first, count)) {
            // A weight outside the triangle is a bad bake.
            if (!std::isfinite(w[0]) || !std::isfinite(w[1]) || w[0] < 0 || w[1] < 0
                || w[0] + w[1] > 1.000001f) {
                throw std::runtime_error("invalid baked water mesh mapping");
            }
        }
    }
}

float WaterMesh::rest_height(
    const renderer::EffectVertex& p, unsigned surface, std::vector<float>* heights
) const {
    auto found = m_rest_tiles.find({int(std::floor(p.x)), int(std::floor(p.y))});
    float best = std::numeric_limits<float>::max();
    float result = p.z;

    // A point over no tile keeps its own height.
    if (found == m_rest_tiles.end()) {
        return result;
    }

    // Find the rest triangle under the point whose height is nearest it.
    for (const unsigned index : found->second) {
        const auto& t = m_rest[index];

        // Only triangles of the same surface count.
        if (t.surface != surface) {
            continue;
        }

        const auto& a = t.p[0];
        const auto& b = t.p[1];
        const auto& c = t.p[2];
        const float det = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);

        // A degenerate triangle has no interior.
        if (std::abs(det) < 1e-8f) {
            continue;
        }

        const float u = ((b[1] - c[1]) * (p.x - c[0]) + (c[0] - b[0]) * (p.y - c[1])) / det;
        const float v = ((c[1] - a[1]) * (p.x - c[0]) + (a[0] - c[0]) * (p.y - c[1])) / det;

        // The point must be inside the triangle, within a small tolerance.
        if (std::min({u, v, 1 - u - v}) < -.001f) {
            continue;
        }

        const float z = u * a[2] + v * b[2] + (1 - u - v) * c[2];

        // Record every height found when asked for.
        if (heights) {
            heights->push_back(z);
        }

        // Keep the height nearest the point.
        if (std::abs(z - p.z) < best) {
            best = std::abs(z - p.z);
            result = z;
        }
    }

    return result;
}

// Starts a pass without freeing the vectors reused by subsequent frames.
void WaterMesh::begin_pass() {
    m_sources.clear();
    m_used = 0;
    m_cache_counts = {};
}

void WaterMesh::finish_pass() const {
    stats::gauge("water rest lookups", m_cache_counts[0]);
    stats::gauge("water rest cache hits", m_cache_counts[1]);
    stats::gauge("water topology builds", m_cache_counts[2]);
    stats::gauge("water topology cache hits", m_cache_counts[3]);
}

// Dense geometry depends on ordered XY positions. Rest height still follows the live layer.
renderer::EffectMesh WaterMesh::prepare(
    const renderer::EffectStrip& strip, std::span<const renderer::EffectVertex> vertices
) {
    const profiling::Zone trace("Water coarse instances");
    const bool reuse = renderer::render_opt::enabled(renderer::render_opt::Opt::WaterMeshReuse);
    const bool coarse = renderer::render_opt::enabled(renderer::render_opt::Opt::WaterMeshCoarse);
    const bool topology_hit = claim_plan(strip.surface, vertices, reuse, coarse);
    auto& plan = m_plans[m_used];

    plan.first_triangle = static_cast<unsigned>(m_sources.size());
    plan.last_use = ++m_use_serial;
    std::vector<renderer::EffectVertex> reference_rest;
    auto& rest = reuse ? m_rest_vertices : reference_rest;

    rest.assign(vertices.begin(), vertices.end());
    snap_to_rest(plan, rest, strip.surface, reuse);

    // A plan whose topology changed builds its triangles again.
    if (!topology_hit) {
        build_topology(plan, rest, strip.surface, reuse, coarse);
    } else {
        ++m_cache_counts[3];
    }

    add_sources(plan, rest, strip.uv_motion);
    const renderer::EffectMesh result{
        m_used++, plan.vertices.size(), plan.vertices.empty() ? 0u : 1u
    };
    stats::gauge("water coarse triangles", double(m_sources.size()));

    return result;
}

bool WaterMesh::claim_plan(
    std::uint32_t surface, std::span<const renderer::EffectVertex> vertices, bool reuse, bool coarse
) {
    const auto unused = m_plans.begin() + static_cast<std::ptrdiff_t>(m_used);

    const auto match =
        reuse
            ? std::find_if(
                  unused,
                  m_plans.end(),
                  [&](const Plan& plan) {
                      return plan.topology_valid
                             && std::equal(
                                 plan.rest.begin(),
                                 plan.rest.end(),
                                 vertices.begin(),
                                 vertices.end(),
                                 [&](const Plan::RestLookup& lookup,
                                     const renderer::EffectVertex& vertex) {
                                     return lookup.valid && lookup.key == rest_key(vertex, surface);
                                 }
                             );
                  }
              )
            : m_plans.end();
    const bool topology_hit = match != m_plans.end() && match->coarse == coarse;
    constexpr std::size_t kRetainedPlans = 256;

    // A matching plan is moved into the next unclaimed slot; else a new plan is added.
    if (topology_hit) {
        // Only unclaimed slots can move. Draw handles issued earlier in the pass remain valid.
        if (unused != match) {
            std::iter_swap(unused, match);
        }
    } else if (m_used == m_plans.size() || (reuse && m_plans.size() < kRetainedPlans)) {
        m_plans.emplace_back();

        // A new plan goes into the next unclaimed slot.
        if (m_used + 1 != m_plans.size()) {
            std::swap(m_plans[m_used], m_plans.back());
        }
    } else if (reuse) {
        const auto oldest =
            std::min_element(unused, m_plans.end(), [](const Plan& a, const Plan& b) {
                return a.last_use < b.last_use;
            });
        std::iter_swap(unused, oldest);
    }

    return topology_hit;
}

void WaterMesh::snap_to_rest(
    Plan& plan, std::vector<renderer::EffectVertex>& rest, std::uint32_t surface, bool reuse
) {
    // With reuse, each rest vertex keeps its looked-up heights.
    if (reuse) {
        plan.rest.resize(rest.size());
    }

    // Snap each vertex to the rest height nearest it.
    for (std::size_t i = 0; i < rest.size(); ++i) {
        auto& p = rest[i];

        // With reuse, a finite position's heights are looked up once and kept.
        if (reuse && std::isfinite(p.x) && std::isfinite(p.y)) {
            auto& lookup = plan.rest[i];
            const auto position = rest_key(p, surface);

            // The heights are looked up again when the position moved.
            if (!lookup.valid || lookup.key != position) {
                lookup.key = position;
                lookup.heights.clear();
                p.z = rest_height(p, surface, &lookup.heights);
                lookup.valid = true;
                ++m_cache_counts[0];
            } else {
                p.z = nearest_height(lookup.heights, p.z);
                ++m_cache_counts[1];
            }
        } else {
            // A non-finite position clears its lookup.
            if (reuse) {
                plan.rest[i].valid = false;
            }

            p.z = rest_height(p, surface);
            ++m_cache_counts[0];
        }
    }
}

void WaterMesh::build_topology(
    Plan& plan,
    std::span<const renderer::EffectVertex> rest,
    std::uint32_t surface,
    bool reuse,
    bool coarse
) {
    const profiling::Zone rebuild("Rebuild water strip mesh");

    ++m_cache_counts[2];
    plan.topology.clear();
    plan.vertices.clear();
    plan.ocean = false;
    plan.coarse = coarse;
    const auto& templates = coarse ? m_coarse_templates : m_templates;

    plan.upload_needed = true;

    // Each triangle of the strip gets its template.
    for (std::size_t k = 0; k + 2 < rest.size(); ++k) {
        const auto& p = rest[k];
        const auto& q = rest[k + 1];
        const auto& r = rest[k + 2];

        // Strip restart connectors have no visible triangle.
        if (std::abs((q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x)) < 1e-8f) {
            continue;
        }

        const auto match = match_template(
            templates, rest.subspan(k, 3), m_ocean_shape.count ? m_ocean_shape : Shape{0, 3}
        );

        // Warn once when a shape has no template and no ocean shape stands in.
        if (!match.matched && !m_missing_template && !m_ocean_shape.count) {
            log::warn(
                "Water bake missing mesh shape for surface {}; using coarse triangle", surface
            );
            m_missing_template = true;
        }

        const auto triangle = static_cast<unsigned>(plan.topology.size());

        // The strip must stay within the vertex budget.
        if (plan.vertices.size() + match.shape.count > std::size_t{4} * 1024 * 1024) {
            throw std::runtime_error("water strip exceeds the vertex budget");
        }

        // The template's weights, tagged with the triangle.
        for (const auto& weights :
             std::span(m_weights).subspan(match.shape.first, match.shape.count)) {
            plan.vertices.push_back({weights, triangle});
        }

        plan.topology.push_back({k, {match.order[0], match.order[1], match.order[2]}});
    }

    plan.topology_valid = reuse;
}

void WaterMesh::add_sources(
    const Plan& plan,
    std::span<const renderer::EffectVertex> rest,
    const renderer::EffectUvMotion& motion
) {
    // Send each triangle's corners in the order its template expects.
    for (const auto& triangle : plan.topology) {
        const auto k = triangle.first;
        const auto& order = triangle.order;
        Source source{};

        // The three corners, as bits.
        for (unsigned i = 0; i < 3; ++i) {
            const auto& a = rest[k + order[i]];

            source[std::size_t{i} * 2] =
                {std::bit_cast<std::uint32_t>(a.x),
                 std::bit_cast<std::uint32_t>(a.y),
                 std::bit_cast<std::uint32_t>(a.z),
                 a.rgba};
            source[i * 2 + 1] =
                {std::bit_cast<std::uint32_t>(a.s), std::bit_cast<std::uint32_t>(a.t), 0, 0};
        }

        source[6] =
            {std::bit_cast<std::uint32_t>(motion.offset[0]),
             std::bit_cast<std::uint32_t>(motion.offset[1]),
             std::bit_cast<std::uint32_t>(motion.amplitude),
             (motion.phase & 511u) | (motion.enabled ? 0x80000000u : 0u)};
        m_sources.push_back(source);
    }
}
}  // namespace openrac::enhanced
