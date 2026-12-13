// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Plans the structure grids of a level (structure_hints.h) from its collision mesh.

#include "enhanced/tools/baker/planning/structure_hints.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <queue>
#include <set>
#include <sstream>
#include <stdexcept>

#include "enhanced/lighting/bake_scene.h"
#include "enhanced/lighting/interior_inference_internal.h"
#include "enhanced/lighting/spatial_volume_fit.h"
#include "enhanced/tools/baker/pipeline/bake_json.h"
#include "enhanced/tools/baker/pipeline/stage_file.h"
#include "enhanced/tools/baker/sources/activation.h"
#include "enhanced/tools/baker/sources/interior_inputs.h"

namespace openrac::lighting {
namespace {
using interiors::Triangle;
using interiors::detail::add;
using interiors::detail::cross;
using interiors::detail::dot;
using interiors::detail::length;
using interiors::detail::mul;
using interiors::detail::Scene;
using interiors::detail::sub;
constexpr float kContactEpsilon = .002f;
constexpr float kClearance = .22f;
constexpr std::size_t kMaxLattice = 1000000;
// One direction of each undirected edge in a 26-neighbour lattice.
constexpr std::array<std::array<int, 3>, 13> kAirNeighbourOffsets{{
    {1, 0, 0},
    {-1, 1, 0},
    {0, 1, 0},
    {1, 1, 0},
    {-1, -1, 1},
    {0, -1, 1},
    {1, -1, 1},
    {-1, 0, 1},
    {0, 0, 1},
    {1, 0, 1},
    {-1, 1, 1},
    {0, 1, 1},
    {1, 1, 1},
}};

struct Bounds {
    Float3 lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY};

    void add_point(Float3 point) {
        // Grow the box per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            lo[axis] = std::min(lo[axis], point[axis]);
            hi[axis] = std::max(hi[axis], point[axis]);
        }
    }

    [[nodiscard]] bool contains(Float3 point, float margin) const {
        // The point must be inside the box, grown by the margin, on every axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            // Outside on this axis.
            if (point[axis] < lo[axis] - margin || point[axis] > hi[axis] + margin) {
                return false;
            }
        }

        return true;
    }
};

std::vector<std::uint8_t> traversal_exclusions(
    std::span<const Triangle> triangles, bool skip_ship_pass_through
) {
    std::vector<std::uint8_t> ignored;

    // Ship pass-through triangles are left out of traversal when asked.
    if (skip_ship_pass_through) {
        ignored.reserve(triangles.size());

        // One flag per triangle.
        for (const auto& triangle : triangles) {
            ignored.push_back(triangle.ship_pass_through);
        }
    }

    return ignored;
}

// Returns the union-find root of `i` in `parent`.
unsigned union_root(std::vector<unsigned>& parent, unsigned i) {
    // Union-find root, halving the path as it climbs.
    while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }

    return i;
}

// The uses of one welded edge: its first triangle, how many triangles use it and its winding.
struct MeshEdge {
    unsigned triangle;
    unsigned count = 0;
    int winding = 0;
};

// Each welded edge, by its two vertex ids with the smaller first.
using MeshEdges = std::map<std::pair<unsigned, unsigned>, MeshEdge>;

// Welds the corners of `triangles` by position and returns each edge's uses; joins the triangles
// that share an edge in the union-find `parent`.
MeshEdges weld_edges(const std::vector<Triangle>& triangles, std::vector<unsigned>& parent) {
    std::map<Float3, unsigned> unique_vertices;
    MeshEdges edges;

    // Match the debugger's exact edge welding and first-triangle component order.
    for (unsigned i = 0; i < triangles.size(); ++i) {
        std::array<unsigned, 3> ids{};

        // Weld each corner to a shared vertex id by its position.
        for (unsigned corner = 0; corner < 3; ++corner) {
            ids[corner] =
                unique_vertices
                    .try_emplace(
                        triangles[i].vertices[corner], static_cast<unsigned>(unique_vertices.size())
                    )
                    .first->second;
        }

        // Count each edge's uses and winding, and join the triangles that share it.
        for (unsigned e = 0; e < 3; ++e) {
            const auto edge = std::minmax(ids[e], ids[(e + 1) % 3]);
            auto& entry = edges.try_emplace(edge, MeshEdge{i}).first->second;

            ++entry.count;
            entry.winding += ids[e] < ids[(e + 1) % 3] ? 1 : -1;
            const auto a = union_root(parent, i);
            const auto b = union_root(parent, entry.triangle);

            // Join the two pieces under the smaller root.
            if (a != b) {
                parent[std::max(a, b)] = std::min(a, b);
            }
        }
    }

    return edges;
}

struct Mesh {
    std::vector<Triangle> triangles;
    Scene scene;
    std::vector<unsigned> pieces;
    std::vector<std::vector<unsigned>> members;
    std::vector<bool> closed;

    explicit Mesh(std::vector<Triangle> input, bool skip_ship_pass_through)
        : triangles(std::move(input)),
          scene(triangles, traversal_exclusions(triangles, skip_ship_pass_through)),
          pieces(triangles.size()) {
        std::vector<unsigned> parent(triangles.size());

        std::iota(parent.begin(), parent.end(), 0);
        const auto edges = weld_edges(triangles, parent);

        group_pieces(parent);
        open_pieces(edges);
        measure_closed_pieces();
    }

    // Groups the triangles into pieces by their root in the union-find `parent`; a piece is
    // closed until one of its triangles does not support.
    void group_pieces(std::vector<unsigned>& parent) {
        std::map<unsigned, unsigned> by_root;

        // Group the triangles into pieces by their root.
        for (unsigned i = 0; i < triangles.size(); ++i) {
            const auto [piece, inserted] =
                by_root.try_emplace(union_root(parent, i), static_cast<unsigned>(members.size()));

            // A new root starts a piece, closed until shown open.
            if (inserted) {
                members.emplace_back();
                closed.push_back(true);
            }

            pieces[i] = piece->second;
            members[piece->second].push_back(i);

            // A piece with a non-supporting triangle is not closed.
            if (!supports(i)) {
                closed[piece->second] = false;
            }
        }
    }

    // Opens each piece with an edge in `edges` that is not shared by exactly two triangles in
    // opposite directions.
    void open_pieces(const MeshEdges& edges) {
        // An edge not shared by exactly two triangles in opposite directions opens its piece.
        for (const auto& [key, edge] : edges) {
            // Open edge, wrong winding or degenerate edge.
            if (edge.count != 2 || edge.winding != 0 || key.first == key.second) {
                closed[pieces[edge.triangle]] = false;
            }
        }
    }

    // Keeps closed only the closed pieces whose signed volume says they face inward.
    void measure_closed_pieces() {
        // Measure each closed piece's signed volume.
        for (unsigned piece = 0; piece < members.size(); ++piece) {
            // Open pieces have no volume.
            if (!closed[piece]) {
                continue;
            }

            const auto origin = triangles[members[piece].front()].vertices[0];
            double signed_volume = 0;

            // Sum the signed volume of the triangles from an origin.
            for (const auto triangle : members[piece]) {
                const auto [a, b, c] = triangles[triangle].vertices;
                signed_volume += double(dot(sub(a, origin), cross(sub(b, origin), sub(c, origin))));
            }

            // An inward-facing closed shell describes enclosed air. Treat consistent outward
            // collision shells as solids and leave uncertain/open pieces to clearance and rays.
            closed[piece] = signed_volume > 1e-4;
        }
    }

    [[nodiscard]] bool supports(unsigned triangle) const {
        return triangles[triangle].support && !scene.ignores_face(triangle);
    }

    float query(Float3 position, float radius, RTCPointQueryFunction callback, void* data) const {
        RTCPointQuery point{position[0], position[1], position[2], 0, radius};
        RTCPointQueryContext context;

        rtcInitPointQueryContext(&context);
        rtcPointQuery(scene.scene.get(), &point, &context, callback, data);

        return point.radius;
    }
};

std::array<Float3, 3> triangle_edges(const Triangle& t) {
    return {
        sub(t.vertices[1], t.vertices[0]),
        sub(t.vertices[2], t.vertices[1]),
        sub(t.vertices[0], t.vertices[2])
    };
}

bool triangles_touch(const Triangle& a, const Triangle& b) {
    const auto ea = triangle_edges(a);
    const auto eb = triangle_edges(b);
    const auto na = cross(ea[0], ea[1]);
    const auto nb = cross(eb[0], eb[1]);

    const auto separates = [&](Float3 axis) {
        const auto norm = length(axis);

        // A degenerate axis separates nothing.
        if (norm < 1e-8f) {
            return false;
        }

        axis = mul(axis, 1 / norm);
        float amin = INFINITY;
        float amax = -INFINITY;
        float bmin = INFINITY;
        float bmax = -INFINITY;

        // Project both triangles onto the axis.
        for (unsigned i = 0; i < 3; ++i) {
            const auto x = dot(sub(a.vertices[i], a.vertices[0]), axis);
            const auto y = dot(sub(b.vertices[i], a.vertices[0]), axis);

            amin = std::min(amin, x);
            amax = std::max(amax, x);
            bmin = std::min(bmin, y);
            bmax = std::max(bmax, y);
        }

        return amax + kContactEpsilon < bmin || bmax + kContactEpsilon < amin;
    };

    // Either triangle's normal plane separates them.
    if (length(na) < 1e-8f || length(nb) < 1e-8f || separates(na) || separates(nb)) {
        return false;
    }

    // Test each in-plane edge axis.
    for (unsigned i = 0; i < 3; ++i) {
        // In-plane axes handle coplanar triangles, including shared edge or vertex contact.
        if (separates(cross(na, ea[i])) || separates(cross(nb, eb[i]))) {
            return false;
        }

        // Then the cross products of the edges.
        for (const auto edge : eb) {
            // An edge pair's axis separates them.
            if (separates(cross(ea[i], edge))) {
                return false;
            }
        }
    }

    return true;
}

struct Contacts {
    const Mesh& mesh;
    const std::set<unsigned>& picked;
    std::map<unsigned, std::pair<unsigned, unsigned>> added;
    unsigned source_triangle = 0;
};

bool collect_contact(RTCPointQueryFunctionArguments* args) {
    auto& query = *static_cast<Contacts*>(args->userPtr);
    const unsigned id = args->primID;
    const unsigned piece = query.mesh.pieces[id];

    // A support triangle of a new piece that touches the source triangle is a contact.
    if (!query.picked.contains(piece) && !query.added.contains(piece)
        && query.mesh.triangles[id].support
        && triangles_touch(query.mesh.triangles[query.source_triangle], query.mesh.triangles[id])) {
        query.added.emplace(piece, std::pair{query.source_triangle, id});
    }

    return false;
}

auto direct_contacts(const Mesh& mesh, const std::set<unsigned>& picked) {
    Contacts contacts{mesh, picked, {}};

    // Look for pieces touching each picked piece.
    for (const auto piece : picked) {
        // Each triangle of the piece.
        for (const auto id : mesh.members[piece]) {
            const auto& t = mesh.triangles[id];

            // Only support triangles can touch.
            if (!t.support) {
                continue;
            }

            const auto centre = mul(add(add(t.vertices[0], t.vertices[1]), t.vertices[2]), 1.f / 3);
            float radius = 0;

            // The triangle's bounding radius around its centre.
            for (const auto p : t.vertices) {
                radius = std::max(radius, length(sub(p, centre)));
            }

            contacts.source_triangle = id;
            mesh.query(centre, radius + kContactEpsilon, collect_contact, &contacts);
        }
    }

    return contacts.added;
}

Float3 closest_point(Float3 p, const Triangle& triangle) {
    const auto a = triangle.vertices[0];
    const auto b = triangle.vertices[1];
    const auto c = triangle.vertices[2];
    const auto ab = sub(b, a);
    const auto ac = sub(c, a);
    const auto ap = sub(p, a);
    const float d00 = dot(ab, ab);
    const float d01 = dot(ab, ac);
    const float d11 = dot(ac, ac);
    const float d20 = dot(ap, ab);
    const float d21 = dot(ap, ac);
    const float denom = d00 * d11 - d01 * d01;

    // A point over the triangle's interior projects inside it.
    if (denom > 1e-10f) {
        const float u = (d11 * d20 - d01 * d21) / denom;
        const float v = (d00 * d21 - d01 * d20) / denom;

        // The projection is inside the triangle.
        if (u >= 0 && v >= 0 && u + v <= 1) {
            return add(a, add(mul(ab, u), mul(ac, v)));
        }
    }

    Float3 nearest = a;
    float best = dot(ap, ap);

    // Otherwise the nearest point is on an edge.
    for (unsigned i = 0; i < 3; ++i) {
        const auto from = triangle.vertices[i];
        const auto edge = sub(triangle.vertices[(i + 1) % 3], from);
        const float squared = dot(edge, edge);

        // A degenerate edge is skipped.
        if (squared == 0) {
            continue;
        }

        const auto point =
            add(from, mul(edge, std::clamp(dot(sub(p, from), edge) / squared, 0.f, 1.f)));
        const auto delta = sub(p, point);
        const float d = dot(delta, delta);

        // Keep the nearest edge point.
        if (d < best) {
            best = d;
            nearest = point;
        }
    }

    return nearest;
}

struct Nearest {
    const Mesh& mesh;
    const std::set<unsigned>* members;
    Float3 position;
    unsigned triangle = RTC_INVALID_GEOMETRY_ID;
};

bool nearest_candidate(RTCPointQueryFunctionArguments* args) {
    auto& query = *static_cast<Nearest*>(args->userPtr);
    const auto& t = query.mesh.triangles[args->primID];

    // Only support triangles of the wanted pieces count.
    if (!query.mesh.supports(args->primID)
        || (query.members && !query.members->contains(query.mesh.pieces[args->primID]))) {
        return false;
    }

    const auto distance = length(sub(query.position, closest_point(query.position, t)));

    // Only triangles inside the query's radius count.
    if (distance >= args->query->radius) {
        return false;
    }

    args->query->radius = distance;
    query.triangle = args->primID;

    return true;
}

bool near_surface(
    const Mesh& mesh, Float3 p, float radius, const std::set<unsigned>* pieces = nullptr
) {
    Nearest query{mesh, pieces, p};

    mesh.query(p, radius, nearest_candidate, &query);
    return query.triangle != RTC_INVALID_GEOMETRY_ID;
}

// Repeated two-sided crossings distinguish a solid closed component from a room contained by
// separate sheets. A majority of directions avoids grazing an edge or vertex.
bool inside_closed_piece(const Mesh& mesh, Float3 p) {
    constexpr std::array<Float3, 3> kRays{
        {{1, .219f, .417f}, {.337f, 1, .213f}, {.271f, .391f, 1}}
    };
    unsigned votes = 0;

    // A point is inside a closed piece when two of three rays cross it an odd number of times.
    for (const auto ray : kRays) {
        std::set<unsigned> odd;
        float near = .001f;

        // Walk the ray through its crossings, at most 512.
        for (unsigned crossing = 0; crossing < 512; ++crossing) {
            const auto hit = mesh.scene.hit(p, ray, 6000, near);

            // The ray left the scene.
            if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
                break;
            }

            const auto piece = mesh.pieces[hit.hit.primID];

            // Each crossing of a closed piece flips its parity.
            if (mesh.closed[piece] && !odd.erase(piece)) {
                odd.insert(piece);
            }

            near = hit.ray.tfar + kContactEpsilon;
        }

        // Two votes decide.
        if (!odd.empty() && ++votes == 2) {
            return true;
        }
    }

    return false;
}

struct Enclosure {
    unsigned blocked = 0, backfaces = 0;
};

Enclosure enclosure(const Mesh& mesh, const std::set<unsigned>& member, Float3 p, float distance) {
    Enclosure result;

    // Cast a ray at each of the 26 neighbours of the point, by layer, then row, then column.
    for (int neighbour = 0; neighbour < 27; ++neighbour) {
        const int z = neighbour / 9 - 1;
        const int y = neighbour / 3 % 3 - 1;
        const int x = neighbour % 3 - 1;
        const Float3 ray{float(x), float(y), float(z)};
        const float norm = length(ray);

        // The point itself is not a direction.
        if (norm == 0) {
            continue;
        }

        const auto hit = mesh.scene.hit(p, mul(ray, 1 / norm), distance);

        // Count the rays that hit the structure, and those that hit its back faces.
        if (hit.hit.geomID != RTC_INVALID_GEOMETRY_ID
            && member.contains(mesh.pieces[hit.hit.primID])) {
            ++result.blocked;

            // A back face hit means the ray started inside.
            if (dot(ray, {hit.hit.Ng_x, hit.hit.Ng_y, hit.hit.Ng_z}) > 0) {
                ++result.backfaces;
            }
        }
    }

    return result;
}

float number(const json::Value& value, float lower, float upper) {
    const auto n = value.number(std::numeric_limits<double>::quiet_NaN());

    // A value out of range is a bad hint file.
    if (!(n >= lower && n <= upper)) {
        throw std::runtime_error("invalid numeric structure hint field");
    }

    return static_cast<float>(n);
}

Float3 point(const json::Value& value) {
    // A point has three coordinates.
    if (value.items().size() != 3) {
        throw std::runtime_error("structure point requires XYZ");
    }

    return {
        number(value[0], -1e6f, 1e6f), number(value[1], -1e6f, 1e6f), number(value[2], -1e6f, 1e6f)
    };
}

void write_point(std::ostream& out, Float3 p) {
    out << '[' << p[0] << ',' << p[1] << ',' << p[2] << ']';
}

// Match the debugger's FNV-1a fingerprint of ordered little-endian float vertex bytes.
std::uint32_t triangle_fingerprint(const std::array<Float3, 3>& vertices) {
    std::uint32_t hash = 2166136261u;

    // FNV-1a over the vertices' bits, with -0 folded into 0.
    for (const auto& vertex : vertices) {
        // Each coordinate.
        for (const float coordinate : vertex) {
            const auto bits = std::bit_cast<std::uint32_t>(coordinate == 0 ? 0.f : coordinate);

            // Hash the four bytes.
            for (unsigned shift = 0; shift < 32; shift += 8) {
                hash = (hash ^ ((bits >> shift) & 255u)) * 16777619u;
            }
        }
    }

    return hash;
}

struct Domain {
    std::shared_ptr<const Mesh> mesh;
    std::set<unsigned> members;
    std::vector<Float3> seeds;
    bool interior;
    float band;
    float reach;

    [[nodiscard]] bool observes(Float3 receiver, Float3 facing) const {
        return std::ranges::any_of(seeds, [&](Float3 seed) {
            const auto delta = sub(seed, receiver);
            const auto distance = length(delta);
            return dot(delta, facing) > .06f * distance && mesh->scene.clear(seed, receiver);
        });
    }

    [[nodiscard]] bool has_visible_receiver(Float3 p) const {
        struct Query {
            const Domain& domain;
            Float3 position;
            bool found = false;
        } query{*this, p};

        mesh->query(
            p,
            band,
            [](RTCPointQueryFunctionArguments* args) {
                auto& query = *static_cast<Query*>(args->userPtr);
                const auto& domain = query.domain;
                const auto triangle = args->primID;
                const auto& t = domain.mesh->triangles[triangle];

                // Only support triangles of the domain, and one hit is enough.
                if (query.found || !domain.mesh->supports(triangle)
                    || !domain.members.contains(domain.mesh->pieces[triangle])) {
                    return false;
                }
                const auto surface = closest_point(query.position, t);
                const auto delta = sub(query.position, surface);

                // Only triangles inside the band count.
                if (length(delta) >= args->query->radius) {
                    return false;
                }
                const auto [a, b, c] = t.vertices;
                const auto normal = cross(sub(b, a), sub(c, a));
                const float area = length(normal);

                // The point must lie off a non-degenerate triangle's plane.
                if (area < .01f || std::abs(dot(delta, normal)) < .01f * area) {
                    return false;
                }
                const auto facing = mul(normal, (dot(delta, normal) > 0 ? 1.f : -1.f) / area);
                // Inset edge hits slightly before moving into air on the tested side.
                const auto centre = mul(add(add(a, b), c), 1.f / 3);
                const auto receiver =
                    add(add(surface, mul(sub(centre, surface), .002f)), mul(facing, .08f));

                // The receiver must see the point and, outside, face outward.
                if (!domain.mesh->scene.clear(query.position, receiver)
                    || (!domain.interior && !domain.observes(receiver, facing))) {
                    return false;
                }
                query.found = true;
                args->query->radius = 0;
                return true;
            },
            &query
        );

        return query.found;
    }

    [[nodiscard]] bool contains(Float3 p) const {
        // A domain point is near the structure but not too near, and not inside a closed piece.
        if (!near_surface(*mesh, p, band, &members) || near_surface(*mesh, p, kClearance)
            || inside_closed_piece(*mesh, p)) {
            return false;
        }

        const auto local = enclosure(*mesh, members, p, reach);

        // Inside needs at least half of the 26 rays blocked.
        if (interior && local.blocked < 13) {
            return false;
        }

        // Outside needs no more than 20 of the 26 rays blocked.
        if (!interior && local.blocked > 20) {
            return false;
        }

        return (interior
                || std::ranges::any_of(
                    seeds, [&](Float3 seed) { return mesh->scene.clear(seed, p); }
                ))
               && has_visible_receiver(p);
    }
};

struct DomainLattice {
    Float3 origin{};
    std::array<unsigned, 3> size{};
    float step;

    [[nodiscard]] unsigned index(unsigned x, unsigned y, unsigned z) const {
        return x + size[0] * (y + size[1] * z);
    }

    // Returns the number of lattice points.
    [[nodiscard]] std::size_t count() const { return std::size_t(size[0]) * size[1] * size[2]; }

    [[nodiscard]] Float3 position(unsigned index) const {
        const unsigned layer = index / (size[0] * size[1]);

        return add(
            origin,
            {float(index % size[0]) * step,
             float((index / size[0]) % size[1]) * step,
             float(layer) * step}
        );
    }
};

float collision_clearance(const Mesh& mesh, Float3 p, float radius) {
    Nearest query{mesh, nullptr, p};

    return mesh.query(p, radius, nearest_candidate, &query);
}

// The air sampled around one side of a structure: its lattice, the watershed field built over it
// and the narrow links from traversable air into boundary cells.
struct AirField {
    const Domain& domain;                 // The side sampled.
    DomainLattice lattice;                // The sample points.
    std::vector<float> clearance;         // Clearance of each lattice point; 0 where it is not air.
    bake_detail::SpatialWatershed field;  // The air cells, spans and links.
    std::vector<unsigned> cells;          // Field cell of each lattice point; ~0u where not air.
    std::vector<bake_detail::SpatialLink> boundary_links;  // Traversable cell to boundary cell.
};

// The cells reached from a side's seeds, the walk still to do, and how many seeds attached.
struct SeedFlood {
    std::vector<bool> visited;     // True for each field cell reached.
    std::queue<unsigned> pending;  // Cells still to walk from.
    unsigned attached = 0;         // Seeds that found a cell.
};

// Attaches each seed of `air`'s side to the nearest traversable cell it can see, within 1.75
// lattice steps; cells narrower than `clearance_required` are not traversable.
SeedFlood attach_seeds(const AirField& air, float clearance_required) {
    const auto& field = air.field;
    const auto step = air.lattice.step;
    SeedFlood flood{std::vector<bool>(field.cells.size()), {}, 0};

    // Attach each seed to the nearest traversable cell it can see.
    for (const auto seed : air.domain.seeds) {
        auto nearest = ~0u;
        auto distance = step * 1.75f;

        // Search every cell within 1.75 steps.
        for (unsigned i = 0; i < field.cells.size(); ++i) {
            // Too narrow to stand in.
            if (field.cells[i].lateral_clearance < clearance_required) {
                continue;
            }

            const auto p = field.cells[i].position;
            const auto candidate = length(sub(seed, p));

            // Keep the nearest visible one.
            if (candidate < distance && air.domain.mesh->scene.clear(seed, p)) {
                nearest = i;
                distance = candidate;
            }
        }

        // A seed with no cell attaches nothing.
        if (nearest == ~0u) {
            continue;
        }

        ++flood.attached;

        // Flood from the attached cell.
        if (!flood.visited[nearest]) {
            flood.visited[nearest] = true;
            flood.pending.push(nearest);
        }
    }

    return flood;
}

// Marks in `flood` every cell of `field` reached from the attached seeds' cells.
void flood_air(const bake_detail::SpatialWatershed& field, SeedFlood& flood) {
    // Breadth-first walk of the air reached from the seeds; it ends when the queue is empty.
    while (!flood.pending.empty()) {
        const auto cell = flood.pending.front();

        flood.pending.pop();

        // Each neighbour.
        for (const auto adjacent : field.neighbours(cell)) {
            // Queue it once.
            if (!flood.visited[adjacent]) {
                flood.visited[adjacent] = true;
                flood.pending.push(adjacent);
            }
        }
    }
}

// Keeps the boundary cell at the end of the widest boundary link from `visited` air, marking it
// visited and linking it into the field.
void add_boundary_cells(AirField& air, std::vector<bool>& visited) {
    // Fit out to the nearest visible boundary cells after computing connectivity.
    // A boundary cell belongs to one reached neighbor and cannot join separate rooms.
    std::vector<const bake_detail::SpatialLink*> boundary(air.field.cells.size());

    // Keep the widest link from reached air into each boundary cell.
    for (const auto& link : air.boundary_links) {
        auto& best = boundary[link.b];

        // A wider link from reached air wins.
        if (visited[link.a] && (!best || best->aperture < link.aperture)) {
            best = &link;
        }
    }

    // Add the boundary cells and their links.
    for (const auto* link : boundary) {
        // A boundary cell with a link is kept.
        if (link) {
            visited[link->b] = true;
            air.field.links.push_back(
                {std::min(link->a, link->b), std::max(link->a, link->b), link->aperture}
            );
        }
    }
}

// Packs the `visited` cells of `air`'s field down and points its spans, lattice and links at
// their new indices; the other cells and their links are dropped.
void pack_kept_cells(const std::vector<bool>& visited, AirField& air) {
    auto& field = air.field;
    std::vector<unsigned> remap(field.cells.size(), ~0u);

    // The spans are rebuilt from the kept cells.
    for (auto& span : field.spans) {
        span.cells.clear();
    }

    unsigned count = 0;

    // Pack the kept cells down, remembering each one's new index.
    for (unsigned i = 0; i < field.cells.size(); ++i) {
        // Only reached cells are kept.
        if (visited[i]) {
            remap[i] = count;
            field.cells[count] = field.cells[i];
            field.spans[field.cells[count].span].cells.push_back(count);
            ++count;
        }
    }

    field.cells.resize(count);

    // Point the lattice at the packed cells.
    for (auto& cell : air.cells) {
        // Empty lattice slots stay empty.
        if (cell != ~0u) {
            cell = remap[cell];
        }
    }

    std::erase_if(field.links, [&](const auto& edge) {
        return !visited[edge.a] || !visited[edge.b];
    });

    // Point the links at the packed cells.
    for (auto& edge : field.links) {
        edge.a = remap[edge.a];
        edge.b = remap[edge.b];
    }
}

// Keeps only the air of `air`'s field reached from its side's seeds, and the boundary cells next
// to it; cells narrower than `clearance_required` are not traversable. Returns the number of
// seeds that found a cell.
unsigned retain_seeded_air(AirField& air, float clearance_required) {
    air.field.index_links();
    auto flood = attach_seeds(air, clearance_required);

    flood_air(air.field, flood);
    add_boundary_cells(air, flood.visited);
    pack_kept_cells(flood.visited, air);

    return flood.attached;
}

// What every hint group of a level shares while it is planned.
struct PlanContext {
    std::shared_ptr<const Mesh> mesh;            // The level's collision.
    const bake_detail::Scene& visibility_scene;  // The support triangles, for visibility.
    const BakeSettings& bake_settings;           // The level's bake settings.
    const ProbeGrid& base;                       // Grid the structure grids copy.
    std::size_t available_grids;                 // Grid budget, counting the grids placed.
    unsigned maximum_probes;                     // Probe budget of one grid.
    const BakeExecution& execution;              // Worker threads.
    StructurePlan& result;                       // The plan being built.
    std::ostream& report;                        // The placement report being written.
    std::ostream& log;                           // Progress lines.
};

// One side's fit inputs: the level's plan, the structure's bounds and the hint group.
struct FitContext {
    const PlanContext& plan;  // The level's plan.
    const Bounds& bounds;     // Box around the structure.
    unsigned group;           // Hint group.
};

// Sizes a lattice of `step` around the structure's `bounds` grown by the side's band, aligned to
// its first seed. Throws when the lattice is past its budget.
DomainLattice size_lattice(const Domain& domain, const Bounds& bounds, float step) {
    DomainLattice lattice{.step = step};
    std::size_t count = 1;

    // Size the lattice around the seeds' bounds, aligned to the first seed.
    for (unsigned axis = 0; axis < 3; ++axis) {
        const float anchor = domain.seeds.front()[axis];
        const float low = std::floor((bounds.lo[axis] - domain.band - anchor) / step);
        const float high = std::ceil((bounds.hi[axis] + domain.band - anchor) / step);
        const auto width = double(high) - low + 1;

        // Each axis is capped.
        if (width > double(kMaxLattice)) {
            throw std::runtime_error("structure hint lattice exceeds its budget");
        }

        lattice.origin[axis] = anchor + low * step;
        lattice.size[axis] = std::max(2u, static_cast<unsigned>(width));

        // The whole lattice is capped too.
        if (lattice.size[axis] > kMaxLattice / count) {
            throw std::runtime_error("structure hint lattice exceeds its budget");
        }

        count *= lattice.size[axis];
    }

    return lattice;
}

// Measures the collision clearance, up to `maximum_clearance`, of each lattice point of `air`
// inside its domain; points outside or too close to collision keep 0.
void sample_clearance(AirField& air, float maximum_clearance, const BakeExecution& execution) {
    parallel_bake_indices(air.clearance.size(), execution, [&](std::size_t i) {
        const auto p = air.lattice.position(static_cast<unsigned>(i));

        // Keep lattice points inside the domain with enough clearance.
        if (air.domain.contains(p)) {
            const auto distance = collision_clearance(*air.domain.mesh, p, maximum_clearance);

            // Points too close to collision are not air.
            if (distance >= kClearance) {
                air.clearance[i] = distance;
            }
        }
    });
}

// Adds the air of the lattice column at `x`, `y` to `air`'s field as vertical spans, each run
// joined while its points see each other.
void build_column(AirField& air, unsigned x, unsigned y) {
    const auto& lattice = air.lattice;
    auto& field = air.field;
    bool continuing = false;

    // Climb the column.
    for (unsigned z = 0; z < lattice.size[2]; ++z) {
        const auto index = lattice.index(x, y, z);

        // Solid points end the span.
        if (air.clearance[index] == 0) {
            continuing = false;
            continue;
        }

        const auto p = lattice.position(index);

        // A point continues the span below it when the two see each other.
        if (continuing) {
            const auto below = lattice.index(x, y, z - 1);

            continuing = air.domain.mesh->scene.clear(lattice.position(below), p);
        }

        // A new span starts here.
        if (!continuing) {
            field.spans.emplace_back();
            field.spans.back().floor = p;
            field.spans.back().bottom = p[2] - lattice.step * .5f;
        }

        auto& span = field.spans.back();

        span.top = p[2] + lattice.step * .5f;
        air.cells[index] = static_cast<unsigned>(field.cells.size());
        span.cells.push_back(air.cells[index]);
        field.cells.push_back(
            {p, air.clearance[index], static_cast<unsigned>(field.spans.size() - 1)}
        );
        continuing = true;
    }
}

// Builds the vertical spans of `air`'s field, column by column.
void build_spans(AirField& air) {
    // Build vertical spans: each column's air runs, joined while clear.
    for (unsigned y = 0; y < air.lattice.size[1]; ++y) {
        // Each column.
        for (unsigned x = 0; x < air.lattice.size[0]; ++x) {
            build_column(air, x, y);
        }
    }
}

// Links field cell `from` with the cell at lattice point `neighbour` when one of them is
// traversable (`clearance_required` wide) and they see each other: a wide aperture joins the
// field, a narrower one into a boundary cell becomes a boundary link.
void link_pair(AirField& air, float clearance_required, unsigned from, unsigned neighbour) {
    const auto to = air.cells[neighbour];

    // A solid neighbour has no link.
    if (to == ~0u) {
        return;
    }

    const auto& a = air.field.cells[from];
    const auto& b = air.field.cells[to];
    const bool from_traversable = a.lateral_clearance >= clearance_required;
    const bool to_traversable = b.lateral_clearance >= clearance_required;

    // One side must be traversable and the two must see each other.
    if ((!from_traversable && !to_traversable)
        || !air.domain.mesh->scene.clear(a.position, b.position)) {
        return;
    }

    const auto midpoint = mul(add(a.position, b.position), .5f);

    const auto aperture = collision_clearance(
        *air.domain.mesh, midpoint, std::min(a.lateral_clearance, b.lateral_clearance)
    );

    // Wide enough apertures join the field; narrower ones into the boundary are
    // kept apart.
    if (aperture >= clearance_required) {
        air.field.links.push_back({std::min(from, to), std::max(from, to), aperture});
    } else if (from_traversable != to_traversable && aperture >= kClearance) {
        // Direct these edges from the traversable cell to the boundary cell.
        const auto core = from_traversable ? from : to;
        const auto boundary = from_traversable ? to : from;

        air.boundary_links.push_back({core, boundary, aperture});
    }
}

// Links the air cell at lattice point `x`, `y`, `z` with its neighbours inside the lattice.
void link_neighbours(AirField& air, float clearance_required, unsigned x, unsigned y, unsigned z) {
    const auto& lattice = air.lattice;
    const auto from = air.cells[lattice.index(x, y, z)];

    // Solid points have no links.
    if (from == ~0u) {
        return;
    }

    // Each of the neighbour offsets.
    for (const auto [dx, dy, dz] : kAirNeighbourOffsets) {
        const int nx = static_cast<int>(x) + dx;
        const int ny = static_cast<int>(y) + dy;
        const unsigned nz = z + dz;

        // Only neighbours inside the lattice.
        if (nx >= 0 && ny >= 0 && unsigned(nx) < lattice.size[0] && unsigned(ny) < lattice.size[1]
            && nz < lattice.size[2]) {
            link_pair(air, clearance_required, from, lattice.index(nx, ny, nz));
        }
    }
}

// Links each air cell of `air` with its neighbours.
void link_cells(AirField& air, float clearance_required) {
    // Link each air cell with its neighbours.
    for (unsigned z = 0; z < air.lattice.size[2]; ++z) {
        // Each row.
        for (unsigned y = 0; y < air.lattice.size[1]; ++y) {
            // Each cell of the row.
            for (unsigned x = 0; x < air.lattice.size[0]; ++x) {
                link_neighbours(air, clearance_required, x, y, z);
            }
        }
    }
}

// Returns the volume fit settings for a lattice of `step`, probes `fit_spacing` apart, at most
// `maximum_probes` a grid and `remaining` grids.
bake_detail::SpatialVolumeFitSettings volume_fit_settings(
    float step, float fit_spacing, unsigned maximum_probes, std::size_t remaining
) {
    bake_detail::SpatialVolumeFitSettings settings;

    settings.kind = bake_detail::SpatialVolumeKind::Gi;
    settings.spacing.fill(fit_spacing);
    settings.padding = step * .25f;
    settings.maximum_dimension =
        std::min(16u, static_cast<unsigned>(std::floor(std::cbrt(maximum_probes) + 1e-5)));
    settings.maximum_parts = 0;
    settings.maximum_volumes = static_cast<unsigned>(remaining);

    return settings;
}

// One side's boxes being placed: what they are checked against and what they have placed.
struct SideFit {
    const FitContext& context;             // The plan, bounds and hint group.
    std::shared_ptr<const Domain> domain;  // The side, kept alive by each grid's relocation check.
    const AirField& air;                   // The side's sampled air.
    float fit_spacing;                     // Probe spacing of the boxes.
    Float3 spacing;                        // Probe spacing per axis of the fit.
    std::vector<bool> owned;               // True for each field cell of the box being placed.
    std::vector<Float3> probes;            // Every valid probe placed so far.
    bool comma = false;                    // True once a box is written.
};

// The probes of one box that have owned air near them.
struct BoxMask {
    std::vector<std::uint8_t> mask;  // Nonzero for each valid probe.
    unsigned valid = 0;              // Valid probes.
    std::array<unsigned, 3> first;   // Lowest valid probe per axis.
    std::array<unsigned, 3> last{};  // Highest valid probe per axis.
};

// Returns the grid of fitted `box`: the base grid in the box's frame, its lattice anchored at
// the box's representative voxel.
ProbeGrid box_grid(const SideFit& side, const bake_detail::SpatialFittedVolume& box) {
    const auto fit_spacing = side.fit_spacing;
    auto grid = side.context.plan.base;

    grid.frame = box.frame;
    grid.spacing = side.spacing;
    grid.dimensions = box.dimensions;
    grid.max_distance = fit_spacing * 2.6f;
    // Anchor the rotated lattice at an actual voxel in the fitted region.
    // The interpolation border allows a shift of up to half a probe step.
    auto phase = grid.frame.to_local(sub(box.representative, box.origin));

    // Snap the grid's phase to the fit spacing around the representative.
    for (auto& axis : phase) {
        axis -= std::round(axis / fit_spacing) * fit_spacing;
    }

    grid.origin = add(box.origin, grid.frame.to_world(phase));
    grid.validate();

    return grid;
}

// True when one of the eight lattice corners around `pos` is air the box owns and sees `pos`.
bool probe_supported(const SideFit& side, Float3 pos) {
    const auto& lattice = side.air.lattice;
    std::array<int, 3> lower{};

    // The lattice cell below the probe.
    for (unsigned axis = 0; axis < 3; ++axis) {
        lower[axis] =
            static_cast<int>(std::floor((pos[axis] - lattice.origin[axis]) / lattice.step));
    }

    bool supported = false;

    // The probe is supported when any of its eight lattice corners is owned air.
    for (unsigned corner = 0; corner < 8 && !supported; ++corner) {
        auto sample = lower;

        // The corner's offset per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            sample[axis] += (corner >> axis) & 1u;
        }

        // Corners outside the lattice do not count.
        if (sample[0] < 0 || sample[1] < 0 || sample[2] < 0
            || unsigned(sample[0]) >= lattice.size[0] || unsigned(sample[1]) >= lattice.size[1]
            || unsigned(sample[2]) >= lattice.size[2]) {
            continue;
        }

        const auto cell = side.air.cells[lattice.index(sample[0], sample[1], sample[2])];

        supported = cell != ~0u && side.owned[cell]
                    && side.domain->mesh->scene.clear(pos, side.air.field.cells[cell].position);
    }

    return supported;
}

// Marks the probe at `cell` of `grid` in `box` when it has owned air near it and is inside the
// side's domain; a marked probe grows the box and joins the side's probes.
void mark_probe(SideFit& side, const ProbeGrid& grid, std::array<unsigned, 3> cell, BoxMask& box) {
    const auto [x, y, z] = cell;
    const auto fit_spacing = side.fit_spacing;

    const auto pos =
        add(grid.origin, grid.frame.to_world({x * fit_spacing, y * fit_spacing, z * fit_spacing}));

    // A supported probe inside the domain is valid and grows the box.
    if (probe_supported(side, pos) && side.domain->contains(pos)) {
        box.mask[x + grid.dimensions[0] * (y + grid.dimensions[1] * z)] = 1;

        // Grow the box per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            box.first[axis] = std::min(box.first[axis], cell[axis]);
            box.last[axis] = std::max(box.last[axis], cell[axis]);
        }

        side.probes.push_back(pos);
        ++box.valid;
    }
}

// Returns which probes of `grid` have owned air near them.
BoxMask mark_box_probes(SideFit& side, const ProbeGrid& grid) {
    BoxMask box{std::vector<std::uint8_t>(grid.probe_count()), 0, grid.dimensions, {}};

    // Mark the grid's probes that have air near them.
    for (unsigned z = 0; z < grid.dimensions[2]; ++z) {
        // Each row.
        for (unsigned y = 0; y < grid.dimensions[1]; ++y) {
            // Each probe of the row.
            for (unsigned x = 0; x < grid.dimensions[0]; ++x) {
                mark_probe(side, grid, {x, y, z}, box);
            }
        }
    }

    return box;
}

// Crops `grid` and `box`'s mask to its valid probes plus one step on each side; the probes are
// `fit_spacing` apart.
void crop_box(ProbeGrid& grid, BoxMask& box, float fit_spacing) {
    // Preserve a whole interpolation step around the reachable probes.
    // Empty planes farther out only inflate the box's overlap and atlas demand.
    const auto original = grid.dimensions;
    auto& first = box.first;
    auto& last = box.last;

    // One step out on each side, within the grid.
    for (unsigned axis = 0; axis < 3; ++axis) {
        first[axis] -= first[axis] > 0;
        last[axis] = std::min(last[axis] + 1, original[axis] - 1);
        grid.dimensions[axis] = last[axis] - first[axis] + 1;
    }

    // A cropped grid moves its origin.
    if (original != grid.dimensions) {
        grid.origin =
            add(grid.origin,
                grid.frame.to_world(
                    {first[0] * fit_spacing, first[1] * fit_spacing, first[2] * fit_spacing}
                ));
        std::vector<std::uint8_t> cropped;

        cropped.reserve(grid.probe_count());

        // Copy the cropped probes' validity.
        for (unsigned z = first[2]; z <= last[2]; ++z) {
            // Each row of the crop.
            for (unsigned y = first[1]; y <= last[1]; ++y) {
                const auto offset = first[0] + original[0] * (y + original[1] * z);

                cropped.insert(
                    cropped.end(),
                    box.mask.begin() + offset,
                    box.mask.begin() + offset + grid.dimensions[0]
                );
            }
        }

        box.mask = std::move(cropped);
        grid.validate();
    }
}

// Writes fitted `box`, placed as `grid` with `valid` probes, to `json`, after a comma when
// `comma` is true.
void write_box(
    std::ostream& json,
    const bake_detail::SpatialFittedVolume& box,
    const ProbeGrid& grid,
    unsigned valid,
    bool comma
) {
    json << (comma ? "," : "") << "{\"basin\":" << box.basin << ",\"cells\":" << box.cells.size()
         << ",\"slots\":" << grid.probe_count() << ",\"probes\":" << valid << ",\"corners\":[";

    // Write the box's eight corners.
    for (unsigned corner = 0; corner < 8; ++corner) {
        Float3 local{};

        // The corner's offset per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            // The far side on this axis.
            if ((corner >> axis) & 1u) {
                local[axis] = float(grid.dimensions[axis] - 1) * grid.spacing[axis];
            }
        }

        // Separate the corners.
        if (corner) {
            json << ',';
        }

        write_point(json, add(grid.origin, grid.frame.to_world(local)));
    }

    json << "]}";
}

// Places one grid over fitted `box`, writes it to the report, and adds it to the plan when it has
// valid probes.
void place_box(SideFit& side, const bake_detail::SpatialFittedVolume& box) {
    const auto& context = side.context;

    // The box's cells.
    for (const auto cell : box.cells) {
        side.owned[cell] = true;
    }

    auto grid = box_grid(side, box);
    auto marked = mark_box_probes(side, grid);

    // Release the box's cells.
    for (const auto cell : box.cells) {
        side.owned[cell] = false;
    }

    // An interior box is cropped to its valid probes plus one step.
    if (side.domain->interior && marked.valid) {
        crop_box(grid, marked, side.fit_spacing);
    }

    write_box(context.plan.report, box, grid, marked.valid, side.comma);
    side.comma = true;

    // Only grids with valid probes join the plan.
    if (marked.valid) {
        context.plan.result.grids.push_back(
            {grid,
             std::move(marked.mask),
             [domain = side.domain](Float3 nominal, Float3 actual) {
                 return nominal == actual
                        || (domain->mesh->scene.clear(nominal, actual) && domain->contains(actual));
             },
             {},
             context.group,
             side.domain->interior}
        );
    }
}

// Writes the positions of the side's valid `probes` to `json`.
void write_probes(std::ostream& json, std::string_view side, std::span<const Float3> probes) {
    json << "]},\"" << side << "_probes\":[";

    // Write the probe positions.
    for (unsigned i = 0; i < probes.size(); ++i) {
        // Separate the positions.
        if (i) {
            json << ',';
        }

        write_point(json, probes[i]);
    }

    json << ']';
}

// Returns the position of every cell of `field` for an interior `domain`; nothing outside.
std::vector<Float3> reachable_cells(
    const Domain& domain, const bake_detail::SpatialWatershed& field
) {
    std::vector<Float3> reachable;

    // Inside, every reached cell is a probe position.
    if (domain.interior) {
        reachable.reserve(field.cells.size());

        // One per cell.
        for (const auto& cell : field.cells) {
            reachable.push_back(cell.position);
        }
    }

    return reachable;
}

// Samples the air of `domain` on a lattice of `step` around the structure: the clearance of each
// point, the vertical spans and the links between cells at least `clearance_required` wide.
AirField sample_air(
    const Domain& domain,
    const FitContext& context,
    float step,
    float clearance_required,
    const bake_detail::SpatialWatershedSettings& watershed
) {
    const auto lattice = size_lattice(domain, context.bounds, step);

    AirField air{
        domain,
        lattice,
        std::vector<float>(lattice.count()),
        {},
        std::vector<unsigned>(lattice.count(), ~0u),
        {}
    };

    sample_clearance(air, watershed.maximum_clearance, context.plan.execution);
    // These spans describe sampled air along each column. No floor or player
    // headroom is inferred, so the same graph also works around flying geometry.
    build_spans(air);
    // Connect diagonal air cells on curved or oblique surfaces as well as
    // face neighbours. Collision and midpoint clearance guard each edge.
    link_cells(air, clearance_required);

    return air;
}

// Fits volumes over `field` with `settings`, within the `remaining` grids of the plan. Throws
// when the fit is past the budget.
bake_detail::SpatialVolumePlan fit_volumes(
    const bake_detail::SpatialWatershed& field,
    const bake_detail::SpatialVolumeFitSettings& settings,
    std::size_t remaining,
    const BakeExecution& execution
) {
    // The structure takes what is left of the region budget.
    if (!remaining && !field.cells.empty()) {
        throw std::runtime_error("structure hints exceed the dense region budget");
    }

    auto fit = bake_detail::fit_spatial_volumes(field, settings, execution);

    // The fit must cover the field within the budget.
    if (fit.uncovered || fit.over_budget || fit.volumes.size() > remaining) {
        throw std::runtime_error("structure watershed fit exceeds the dense region budget");
    }

    return fit;
}

// Fits grids over the air of one side of a structure, sampled `step` apart, with probes
// `fit_spacing` apart; adds them to the plan and their report to the plan's report. Returns
// the reached air cells of an interior side. Throws when the grids are past their budget.
std::vector<Float3> fit_domain(
    const std::shared_ptr<const Domain>& domain,
    const FitContext& context,
    float step,
    float fit_spacing
) {
    const auto& plan = context.plan;
    auto& json = plan.report;
    const auto side = domain->interior ? "interior" : "exterior";

    json << ",\"" << side << "_fit\":{";

    // A side without seeds has nothing to fit.
    if (domain->seeds.empty()) {
        json << "\"cells\":0,\"components\":0,\"basins\":0,\"visibility_splits\":0,\"boxes\":[]},\""
             << side << "_probes\":[]";
        return {};
    }

    const float clearance_required =
        domain->interior ? std::max(kClearance, plan.bake_settings.traversal.player_radius)
                         : kClearance;
    bake_detail::SpatialWatershedSettings watershed;

    watershed.horizontal_step = watershed.vertical_step = step;
    auto air = sample_air(*domain, context, step, clearance_required, watershed);
    const auto attached = domain->interior ? retain_seeded_air(air, clearance_required) : 0;
    auto& field = air.field;

    bake_detail::segment_spatial_watershed(field, watershed);
    bake_detail::refine_spatial_visibility(
        plan.visibility_scene, field, plan.bake_settings, watershed
    );
    const auto remaining = plan.available_grids - plan.result.grids.size();
    const auto settings = volume_fit_settings(step, fit_spacing, plan.maximum_probes, remaining);
    const auto fit = fit_volumes(field, settings, remaining, plan.execution);

    json << "\"voxel_spacing\":" << step << ",\"probe_spacing\":" << fit_spacing
         << ",\"cells\":" << field.cells.size() << ",\"attached_seeds\":" << attached
         << ",\"components\":" << field.components << ",\"basins\":" << field.basins.size()
         << ",\"visibility_splits\":" << field.visibility_splits.size() << ",\"boxes\":[";
    SideFit fitting{
        context,
        domain,
        air,
        fit_spacing,
        settings.spacing,
        std::vector<bool>(field.cells.size()),
        {},
        false
    };

    // Mark the cells each fitted box owns.
    for (const auto& box : fit.volumes) {
        place_box(fitting, box);
    }

    write_probes(json, side, fitting.probes);

    return reachable_cells(*domain, field);
}

void sample_receivers(
    const Domain& domain,
    std::span<const unsigned> triangles,
    std::span<const Float3> reachable,
    unsigned group,
    std::vector<StructurePlan::Receiver>& receivers
) {
    // A side without seeds has no receivers.
    if (domain.seeds.empty()) {
        return;
    }

    // Sample receivers on both sides of each triangle.
    for (const auto id : triangles) {
        const auto& t = domain.mesh->triangles[id];

        const auto [a, b, c] = t.vertices;
        auto normal = cross(sub(b, a), sub(c, a));
        const float area = length(normal);

        // Only support triangles with area.
        if (area < .01f || !domain.mesh->supports(id)) {
            continue;
        }

        normal = mul(normal, 1 / area);
        const auto centre = mul(add(add(a, b), c), 1.f / 3);

        // One receiver each side.
        for (const float side : {-1.f, 1.f}) {
            const auto facing = mul(normal, side);
            const auto p = add(centre, mul(facing, .08f));

            const bool observed = domain.interior
                                      ? std::ranges::any_of(
                                            reachable,
                                            [&](Float3 cell) {
                                                const auto delta = sub(cell, p);
                                                const auto distance = length(delta);
                                                return distance <= domain.band
                                                       && dot(delta, facing) > .06f * distance
                                                       && domain.mesh->scene.clear(cell, p);
                                            }
                                        )
                                      : domain.observes(p, facing);

            // Only receivers that see the domain are kept.
            if (observed) {
                receivers.push_back({p, facing, group, domain.interior});
            }
        }
    }
}

// Throws unless hint document `doc` is version 1, holds at most 128 hints and names the level of
// `manifest`.
void check_hint_target(const json::Value& doc, const json::Value& manifest) {
    // The hints must be version 1, at most 128, and for this level.
    if (doc["version"].number() != 1 || !doc["hints"].is_array()
        || doc["hints"].items().size() > 128
        || doc["target"]["game"].string() != manifest["game"].string()
        || doc["target"]["version"].string() != manifest["version"].string()
        || doc["target"]["level"].number(-1) != manifest["level"].number(-2)) {
        throw std::runtime_error(
            "structure hints belong to a different level or have an invalid version"
        );
    }
}

// Loads the collision the hints of `level` and its `overrides` were picked on. Throws when it
// cannot be loaded or is empty.
std::shared_ptr<const Mesh> load_hint_mesh(
    const std::filesystem::path& level,
    const std::filesystem::path& overrides,
    const json::Value& manifest
) {
    auto collision = load_coverage_collision(level, overrides);

    // Hints need the level's collision.
    if (!collision) {
        throw std::runtime_error(
            "could not load collision for structure hints: " + collision.error().message
        );
    }

    // And it must not be empty.
    if (collision->empty()) {
        throw std::runtime_error("structure hints require nonempty collision");
    }

    // Feltzin's ship movement accepts surface 6 hits without collision response.
    // Keep original triangle and piece IDs for authored picks and debugger reports.
    const bool ship_collision =
        manifest["game"].string() == "rac2" && manifest["level"].number() == 5;

    return std::make_shared<const Mesh>(std::move(*collision), ship_collision);
}

// Returns the support triangles of `mesh` as a bake scene for visibility.
BakeScene visibility_geometry(const Mesh& mesh) {
    BakeScene geometry;

    // Visibility uses only support triangles.
    for (unsigned i = 0; i < mesh.triangles.size(); ++i) {
        // Copy each support triangle.
        if (mesh.supports(i)) {
            BakeTriangle solid;

            solid.vertices = mesh.triangles[i].vertices;
            geometry.triangles.push_back(solid);
        }
    }

    return geometry;
}

// One hint group being planned: the structure's pieces, its sampled triangles and its bounds.
struct HintGroup {
    std::set<unsigned> picked;             // Support pieces the picks name.
    std::set<unsigned> sampled_triangles;  // Triangles that get receivers.
    std::set<unsigned> members;            // Picked pieces and the pieces touching them.
    Bounds bounds;                         // Box around the members.
};

// Returns the triangle that `pick` names in `mesh`. Throws when the pick does not match.
unsigned checked_pick(const Mesh& mesh, const json::Value& pick) {
    const auto index = pick["triangle_index"].number(-1);
    const auto& vertices = pick["triangle_vertices"];
    const auto& fingerprint = pick["triangle_fingerprint"];

    // The index must be whole, in range and of the named piece.
    if (!(index >= 0 && index < double(mesh.triangles.size())) || std::trunc(index) != index
        || pick["piece_id"].number(-1) != mesh.pieces[static_cast<unsigned>(index)]
        || (fingerprint.is_null() && vertices.items().size() != 3)) {
        throw std::runtime_error(
            "structure pick does not match the collision used for this bake; re-pick the "
            "piece"
        );
    }

    const auto triangle = static_cast<unsigned>(index);
    const auto& actual = mesh.triangles[triangle].vertices;

    const bool matches =
        fingerprint.is_null()
            ? std::array{point(vertices[0]), point(vertices[1]), point(vertices[2])} == actual
            : fingerprint.number(-1) == triangle_fingerprint(actual);

    // The triangle's vertices or fingerprint must match.
    if (!matches) {
        throw std::runtime_error("structure pick vertices changed; re-pick the piece");
    }

    return triangle;
}

// Reads the picks of `hint` into the pieces and triangles of a new hint group.
HintGroup read_picks(const Mesh& mesh, const json::Value& hint) {
    HintGroup structure;

    // Each pick must name a triangle of this collision.
    for (const auto& pick : hint["picks"].items()) {
        const auto triangle = checked_pick(mesh, pick);

        // Only support triangles pick their piece.
        if (mesh.triangles[triangle].support) {
            structure.picked.insert(mesh.pieces[triangle]);
        }

        structure.sampled_triangles.insert(triangle);
    }

    return structure;
}

// Makes the picked pieces and the pieces touching them the members of `structure`, and writes
// the hint's name and contacts to the report. Returns the number of touching pieces.
std::size_t add_contacts(
    const PlanContext& context, const json::Value& hint, unsigned group, HintGroup& structure
) {
    const auto added = direct_contacts(*context.mesh, structure.picked);
    auto& report = context.report;

    structure.members = structure.picked;
    report << (group ? "," : "") << "{\"name\":" << bake_json::json_text(hint["name"])
           << ",\"contacts\":[";
    bool comma = false;

    // Pieces that touch the picks join the structure.
    for (const auto& [piece, triangles] : added) {
        structure.members.insert(piece);
        report << (comma ? "," : "") << "{\"piece\":" << piece
               << ",\"source_triangle\":" << triangles.first
               << ",\"contact_triangle\":" << triangles.second << '}';
        comma = true;
    }

    return added.size();
}

// Samples triangles of each member piece of `structure` and grows its bounds over them.
void sample_members(const Mesh& mesh, HintGroup& structure) {
    // Sample about eight triangles from each member piece.
    for (const auto piece : structure.members) {
        const auto& triangles = mesh.members[piece];
        const auto stride = std::max<std::size_t>(1, triangles.size() / 8);

        // Every stride-th triangle.
        for (std::size_t i = 0; i < triangles.size(); i += stride) {
            structure.sampled_triangles.insert(triangles[i]);
        }

        // Grow the bounds over the piece.
        for (const auto triangle : mesh.members[piece]) {
            // Each vertex.
            for (const auto p : mesh.triangles[triangle].vertices) {
                structure.bounds.add_point(p);
            }
        }
    }
}

// The spacings and distances one hint asks for.
struct HintSpacing {
    float spacing;                // Probe spacing outside; the outside lattice is half of it.
    float interior_cell_spacing;  // Lattice step inside.
    float interior_spacing;       // Probe spacing inside.
    float exterior_spacing;       // Probe spacing of the outside grids.
    float exterior_band;          // How far outside air reaches from the structure.
    float reach;                  // How far a seed may be from the structure.
};

// Reads the spacings of `hint`, with their defaults. Throws on a value out of range.
HintSpacing read_spacing(const json::Value& hint) {
    const auto spacing =
        hint.members().contains("spacing") ? number(hint["spacing"], .1f, 128) : 8.f;
    const auto interior_cell_spacing = std::clamp(spacing * .5f, .5f, 4.f) * .5f;

    const auto interior_spacing = hint.members().contains("interior_spacing")
                                      ? number(hint["interior_spacing"], .1f, 128)
                                      : interior_cell_spacing * 1.5f;
    const auto exterior_spacing = hint.members().contains("exterior_spacing")
                                      ? number(hint["exterior_spacing"], .1f, 128)
                                      : spacing;
    const auto exterior_band = number(hint["exterior_band"], .1f, 256);
    const auto reach = std::max(32.f, spacing * 4);

    return {
        spacing, interior_cell_spacing, interior_spacing, exterior_spacing, exterior_band, reach
    };
}

// Writes the bounds of `structure` to `report`; null for an empty structure.
void write_bounds(std::ostream& report, const HintGroup& structure) {
    report << "],\"bounds\":";

    // An empty structure has no bounds.
    if (structure.members.empty()) {
        report << "null";
    } else {
        report << '[';
        write_point(report, structure.bounds.lo);
        report << ',';
        write_point(report, structure.bounds.hi);
        report << ']';
    }
}

// Returns why a seed at `p` cannot join `domain`, given the rays `enclosing` it; null when it can.
const char* seed_issue(
    const Domain& domain, const HintGroup& structure, Float3 p, const Enclosure& enclosing
) {
    // A seed must be near the structure, clear of it, and enclosed for its side.
    if (!structure.bounds.contains(p, domain.reach)) {
        return "Too far from the structure.";
    }

    // Clear of collision.
    if (near_surface(*domain.mesh, p, kClearance)) {
        return "Too close to collision.";
    }

    // Not inside a solid.
    if (inside_closed_piece(*domain.mesh, p)) {
        return "Inside a closed collision solid.";
    }

    // Inside, at least half of the 26 rays are blocked.
    if (domain.interior && enclosing.blocked < 13) {
        return "Interior seed opens into free space.";
    }

    // Outside, no more than 20 of the 26 rays are blocked.
    if (!domain.interior && enclosing.blocked > 20) {
        return "Exterior seed is enclosed by the structure.";
    }

    return nullptr;
}

// The two sides of one hint group.
struct HintSides {
    std::shared_ptr<Domain> inside;   // The air inside the structure.
    std::shared_ptr<Domain> outside;  // The air around it.
};

// Checks `seed` and adds it to its side when it has no issue; writes it to `report`, after a
// comma when `comma` is true. Throws on a seed of no side.
void add_seed(
    const json::Value& seed,
    const HintGroup& structure,
    HintSides& sides,
    bool comma,
    std::ostream& report
) {
    const auto p = point(seed["position"]);
    const auto side = seed["side"].string();

    // A seed is interior or exterior.
    if (side != "interior" && side != "exterior") {
        throw std::runtime_error("invalid structure seed side");
    }

    auto& domain = side == "interior" ? *sides.inside : *sides.outside;
    const auto enclosing = enclosure(*domain.mesh, structure.members, p, domain.reach);
    const char* issue = seed_issue(domain, structure, p, enclosing);

    // A seed without an issue joins the domain.
    if (!issue) {
        domain.seeds.push_back(p);
    }

    report << (comma ? "," : "") << "{\"side\":\"" << side << "\",\"position\":";
    write_point(report, p);
    report << ",\"blocked_directions\":" << enclosing.blocked
           << ",\"backface_directions\":" << enclosing.backfaces;

    // Report why a seed was refused.
    if (issue) {
        report << ",\"issue\":\"" << issue << '"';
    }

    report << '}';
}

// Plans hint `group`, `hint`: its structure, seeds, grids and receivers. Throws on a bad hint.
void plan_group(const PlanContext& context, const json::Value& hint, unsigned group) {
    // Picks and seeds are bounded lists.
    if (!hint["picks"].is_array() || hint["picks"].items().size() > 256 || !hint["seeds"].is_array()
        || hint["seeds"].items().size() > 256) {
        throw std::runtime_error("structure hints require bounded picks and seeds arrays");
    }

    const auto& mesh = context.mesh;
    auto structure = read_picks(*mesh, hint);
    const auto added = add_contacts(context, hint, group, structure);

    sample_members(*mesh, structure);
    const auto spacing = read_spacing(hint);
    constexpr float kInteriorBand = 8.f;
    const auto& members = structure.members;

    HintSides sides{
        std::make_shared<Domain>(Domain{mesh, members, {}, true, kInteriorBand, spacing.reach}),
        std::make_shared<Domain>(
            Domain{mesh, members, {}, false, spacing.exterior_band, spacing.reach}
        )
    };
    auto& report = context.report;

    write_bounds(report, structure);
    report << ",\"seeds\":[";
    bool comma = false;

    // Check each seed.
    for (const auto& seed : hint["seeds"].items()) {
        add_seed(seed, structure, sides, comma, report);
        comma = true;
    }

    context.log << hint["name"].string() << ": " << structure.picked.size() << " picked pieces, "
                << added << " direct contacts, " << sides.inside->seeds.size() << " interior and "
                << sides.outside->seeds.size() << " exterior seeds accepted\n";
    report << ']';
    const FitContext fit{context, structure.bounds, group};

    const auto reachable =
        fit_domain(sides.inside, fit, spacing.interior_cell_spacing, spacing.interior_spacing);
    fit_domain(sides.outside, fit, spacing.spacing * .5f, spacing.exterior_spacing);
    const std::vector<unsigned> triangle_samples(
        structure.sampled_triangles.begin(), structure.sampled_triangles.end()
    );
    sample_receivers(*sides.inside, triangle_samples, reachable, group, context.result.receivers);
    sample_receivers(*sides.outside, triangle_samples, {}, group, context.result.receivers);
    report << '}';
}
}  // namespace

std::string structure_hints_hash(const std::filesystem::path& level) {
    const auto path = level / "structure-hints.json";

    return std::filesystem::is_regular_file(path) ? bake_json::file_hash(path) : std::string{};
}

StructurePlan plan_structure_hints(  // NOLINT(readability-function-size): arity of a cross-file API
    const std::filesystem::path& level,
    const std::filesystem::path& overrides,
    const ProbeGrid& base,
    std::size_t available_grids,
    std::ostream& log,
    unsigned maximum_probes,
    const BakeExecution& execution,
    const BakeSettings& bake_settings
) {
    StructurePlan result;
    const auto file = level / "structure-hints.json";

    result.source_sha256 = structure_hints_hash(level);

    // A level without a hint file has no plan.
    if (result.source_sha256.empty()) {
        return result;
    }

    const auto doc = bake_json::document(file);
    const auto manifest = bake_json::document(level / "manifest.json");

    check_hint_target(doc, manifest);

    // An empty hint list has no plan.
    if (doc["hints"].items().empty()) {
        return result;
    }

    const auto mesh = load_hint_mesh(level, overrides, manifest);
    const auto visibility = visibility_geometry(*mesh);

    const bake_detail::Scene visibility_scene(
        visibility,
        {},
        {.threads = execution.threads, .pool = execution.pool, .prepare_emission_averages = false}
    );
    result.visible = [mesh](Float3 a, Float3 b) {
        return mesh->scene.clear(a, b);
    };
    std::ostringstream report;

    report << std::setprecision(std::numeric_limits<float>::max_digits10)
           << "{\"version\":1,\"method\":\"spatial_watershed\",\"source_sha256\":\""
           << result.source_sha256 << "\",\"groups\":[";
    const PlanContext context{
        mesh,
        visibility_scene,
        bake_settings,
        base,
        available_grids,
        maximum_probes,
        execution,
        result,
        report,
        log
    };

    // Plan each hint group.
    for (unsigned group = 0; group < doc["hints"].items().size(); ++group) {
        plan_group(context, doc["hints"][group], group);
    }

    report << "],\"grid_count\":" << result.grids.size() << '}';
    result.preview = report.str();

    return result;
}

std::filesystem::path preview_structure_hints(
    const std::filesystem::path& level, const std::filesystem::path& output, std::ostream& log
) {
    const auto profile = load_level_bake_profile(level);

    const auto plan =
        plan_structure_hints(level, {}, {}, 1024, log, 4096, {1}, profile.activation.bake);

    // Previewing needs hints.
    if (plan.preview.empty()) {
        throw std::runtime_error("the level has no structure hints");
    }

    const auto file = output / kStructurePlacementReport;

    // A failed write is an error.
    if (const auto written = write_stage_file(file, plan.preview); !written) {
        throw std::runtime_error(written.error().message);
    }

    return file;
}

}  // namespace openrac::lighting
