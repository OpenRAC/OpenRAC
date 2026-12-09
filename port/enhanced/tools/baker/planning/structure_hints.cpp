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

    bool contains(Float3 point, float margin) const {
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
        const auto root = [&](unsigned i) {
            // Union-find root, halving the path as it climbs.
            while (parent[i] != i) {
                parent[i] = parent[parent[i]];
                i = parent[i];
            }

            return i;
        };
        std::map<Float3, unsigned> unique_vertices;

        struct Edge {
            unsigned triangle;
            unsigned count = 0;
            int winding = 0;
        };

        std::map<std::pair<unsigned, unsigned>, Edge> edges;

        // Match the debugger's exact edge welding and first-triangle component order.
        for (unsigned i = 0; i < triangles.size(); ++i) {
            std::array<unsigned, 3> ids{};

            // Weld each corner to a shared vertex id by its position.
            for (unsigned corner = 0; corner < 3; ++corner) {
                ids[corner] = unique_vertices
                                  .try_emplace(
                                      triangles[i].vertices[corner],
                                      static_cast<unsigned>(unique_vertices.size())
                                  )
                                  .first->second;
            }

            // Count each edge's uses and winding, and join the triangles that share it.
            for (unsigned e = 0; e < 3; ++e) {
                const auto edge = std::minmax(ids[e], ids[(e + 1) % 3]);
                auto& entry = edges.try_emplace(edge, Edge{i}).first->second;

                ++entry.count;
                entry.winding += ids[e] < ids[(e + 1) % 3] ? 1 : -1;
                const auto a = root(i), b = root(entry.triangle);

                // Join the two pieces under the smaller root.
                if (a != b) {
                    parent[std::max(a, b)] = std::min(a, b);
                }
            }
        }

        std::map<unsigned, unsigned> by_root;

        // Group the triangles into pieces by their root.
        for (unsigned i = 0; i < triangles.size(); ++i) {
            const auto [piece, inserted] =
                by_root.try_emplace(root(i), static_cast<unsigned>(members.size()));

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

        // An edge not shared by exactly two triangles in opposite directions opens its piece.
        for (const auto& [key, edge] : edges) {
            // Open edge, wrong winding or degenerate edge.
            if (edge.count != 2 || edge.winding != 0 || key.first == key.second) {
                closed[pieces[edge.triangle]] = false;
            }
        }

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

    bool supports(unsigned triangle) const {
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
    const auto ea = triangle_edges(a), eb = triangle_edges(b);
    const auto na = cross(ea[0], ea[1]), nb = cross(eb[0], eb[1]);

    const auto separates = [&](Float3 axis) {
        const auto norm = length(axis);

        // A degenerate axis separates nothing.
        if (norm < 1e-8f) {
            return false;
        }

        axis = mul(axis, 1 / norm);
        float amin = INFINITY, amax = -INFINITY, bmin = INFINITY, bmax = -INFINITY;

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
    const unsigned id = args->primID, piece = query.mesh.pieces[id];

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
    const auto a = triangle.vertices[0], b = triangle.vertices[1], c = triangle.vertices[2];
    const auto ab = sub(b, a), ac = sub(c, a), ap = sub(p, a);
    const float d00 = dot(ab, ab), d01 = dot(ab, ac), d11 = dot(ac, ac);
    const float d20 = dot(ap, ab), d21 = dot(ap, ac);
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
        const auto from = triangle.vertices[i], edge = sub(triangle.vertices[(i + 1) % 3], from);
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
    constexpr std::array<Float3, 3> rays{{{1, .219f, .417f}, {.337f, 1, .213f}, {.271f, .391f, 1}}};
    unsigned votes = 0;

    // A point is inside a closed piece when two of three rays cross it an odd number of times.
    for (const auto ray : rays) {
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

    // Cast a ray at each of the 26 neighbours of the point.
    for (int z = -1; z <= 1; ++z) {
        // Each row.
        for (int y = -1; y <= 1; ++y) {
            // Each column.
            for (int x = -1; x <= 1; ++x) {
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

    bool observes(Float3 receiver, Float3 facing) const {
        return std::ranges::any_of(seeds, [&](Float3 seed) {
            const auto delta = sub(seed, receiver);
            const auto distance = length(delta);
            return dot(delta, facing) > .06f * distance && mesh->scene.clear(seed, receiver);
        });
    }

    bool has_visible_receiver(Float3 p) const {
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

    bool contains(Float3 p) const {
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

    unsigned index(unsigned x, unsigned y, unsigned z) const {
        return x + size[0] * (y + size[1] * z);
    }

    Float3 position(unsigned index) const {
        return add(
            origin,
            {float(index % size[0]) * step,
             float((index / size[0]) % size[1]) * step,
             float(index / (size[0] * size[1])) * step}
        );
    }
};

float collision_clearance(const Mesh& mesh, Float3 p, float radius) {
    Nearest query{mesh, nullptr, p};

    return mesh.query(p, radius, nearest_candidate, &query);
}

unsigned retain_seeded_air(
    const Domain& domain,
    float step,
    float clearance_required,
    std::span<const bake_detail::SpatialLink> boundary_links,
    bake_detail::SpatialWatershed& field,
    std::vector<unsigned>& lattice_cells
) {
    std::vector<unsigned> remap(field.cells.size(), ~0u);
    std::vector<bool> visited(field.cells.size());
    std::queue<unsigned> pending;
    unsigned attached = 0;

    field.index_links();

    // Attach each seed to the nearest traversable cell it can see.
    for (const auto seed : domain.seeds) {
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
            if (candidate < distance && domain.mesh->scene.clear(seed, p)) {
                nearest = i;
                distance = candidate;
            }
        }

        // A seed with no cell attaches nothing.
        if (nearest == ~0u) {
            continue;
        }

        ++attached;

        // Flood from the attached cell.
        if (!visited[nearest]) {
            visited[nearest] = true;
            pending.push(nearest);
        }
    }

    // Breadth-first walk of the air reached from the seeds; it ends when the queue is empty.
    while (!pending.empty()) {
        const auto cell = pending.front();

        pending.pop();

        // Each neighbour.
        for (const auto adjacent : field.neighbours(cell)) {
            // Queue it once.
            if (!visited[adjacent]) {
                visited[adjacent] = true;
                pending.push(adjacent);
            }
        }
    }

    // Fit out to the nearest visible boundary cells after computing connectivity.
    // A boundary cell belongs to one reached neighbor and cannot join separate rooms.
    std::vector<const bake_detail::SpatialLink*> boundary(field.cells.size());

    // Keep the widest link from reached air into each boundary cell.
    for (const auto& link : boundary_links) {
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
            field.links.push_back(
                {std::min(link->a, link->b), std::max(link->a, link->b), link->aperture}
            );
        }
    }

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
    for (auto& cell : lattice_cells) {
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

    return attached;
}

std::vector<Float3> fit_domain(
    std::shared_ptr<const Domain> domain,
    const bake_detail::Scene& visibility_scene,
    const BakeSettings& bake_settings,
    Bounds bounds,
    const ProbeGrid& base,
    float step,
    float fit_spacing,
    unsigned group,
    std::size_t maximum,
    unsigned maximum_probes,
    const BakeExecution& execution,
    StructurePlan& plan,
    std::ostream& json
) {
    const auto side = domain->interior ? "interior" : "exterior";

    json << ",\"" << side << "_fit\":{";

    // A side without seeds has nothing to fit.
    if (domain->seeds.empty()) {
        json << "\"cells\":0,\"components\":0,\"basins\":0,\"visibility_splits\":0,\"boxes\":[]},\""
             << side << "_probes\":[]";
        return {};
    }

    const float clearance_required =
        domain->interior ? std::max(kClearance, bake_settings.traversal.player_radius) : kClearance;
    DomainLattice lattice{.step = step};
    std::size_t count = 1;

    // Size the lattice around the seeds' bounds, aligned to the first seed.
    for (unsigned axis = 0; axis < 3; ++axis) {
        const float anchor = domain->seeds.front()[axis];
        const float low = std::floor((bounds.lo[axis] - domain->band - anchor) / step);
        const float high = std::ceil((bounds.hi[axis] + domain->band - anchor) / step);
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

    bake_detail::SpatialWatershedSettings watershed;

    watershed.horizontal_step = watershed.vertical_step = step;
    std::vector<float> clearance(count);

    parallel_bake_indices(count, execution, [&](std::size_t i) {
        const auto p = lattice.position(static_cast<unsigned>(i));

        // Keep lattice points inside the domain with enough clearance.
        if (domain->contains(p)) {
            const auto distance =
                collision_clearance(*domain->mesh, p, watershed.maximum_clearance);

            // Points too close to collision are not air.
            if (distance >= kClearance) {
                clearance[i] = distance;
            }
        }
    });

    // These spans describe sampled air along each column. No floor or player
    // headroom is inferred, so the same graph also works around flying geometry.
    bake_detail::SpatialWatershed field;
    std::vector<unsigned> cells(count, ~0u);

    // Build vertical spans: each column's air runs, joined while clear.
    for (unsigned y = 0; y < lattice.size[1]; ++y) {
        // Each column.
        for (unsigned x = 0; x < lattice.size[0]; ++x) {
            bool continuing = false;

            // Climb the column.
            for (unsigned z = 0; z < lattice.size[2]; ++z) {
                const auto index = lattice.index(x, y, z);

                // Solid points end the span.
                if (clearance[index] == 0) {
                    continuing = false;
                    continue;
                }

                const auto p = lattice.position(index);

                // A point continues the span below it when the two see each other.
                if (continuing) {
                    const auto below = lattice.index(x, y, z - 1);

                    continuing = domain->mesh->scene.clear(lattice.position(below), p);
                }

                // A new span starts here.
                if (!continuing) {
                    field.spans.emplace_back();
                    field.spans.back().floor = p;
                    field.spans.back().bottom = p[2] - step * .5f;
                }

                auto& span = field.spans.back();

                span.top = p[2] + step * .5f;
                cells[index] = static_cast<unsigned>(field.cells.size());
                span.cells.push_back(cells[index]);
                field.cells.push_back(
                    {p, clearance[index], static_cast<unsigned>(field.spans.size() - 1)}
                );
                continuing = true;
            }
        }
    }

    // Connect diagonal air cells on curved or oblique surfaces as well as
    // face neighbours. Collision and midpoint clearance guard each edge.
    std::vector<bake_detail::SpatialLink> boundary_links;

    // Link each air cell with its neighbours.
    for (unsigned z = 0; z < lattice.size[2]; ++z) {
        // Each row.
        for (unsigned y = 0; y < lattice.size[1]; ++y) {
            // Each cell of the row.
            for (unsigned x = 0; x < lattice.size[0]; ++x) {
                const auto from = cells[lattice.index(x, y, z)];

                // Solid points have no links.
                if (from == ~0u) {
                    continue;
                }

                const auto link = [&](unsigned neighbour) {
                    const auto to = cells[neighbour];

                    // A solid neighbour has no link.
                    if (to == ~0u) {
                        return;
                    }

                    const auto& a = field.cells[from];
                    const auto& b = field.cells[to];
                    const bool from_traversable = a.lateral_clearance >= clearance_required;
                    const bool to_traversable = b.lateral_clearance >= clearance_required;

                    // One side must be traversable and the two must see each other.
                    if ((!from_traversable && !to_traversable)
                        || !domain->mesh->scene.clear(a.position, b.position)) {
                        return;
                    }

                    const auto midpoint = mul(add(a.position, b.position), .5f);
                    const auto aperture = collision_clearance(
                        *domain->mesh, midpoint, std::min(a.lateral_clearance, b.lateral_clearance)
                    );

                    // Wide enough apertures join the field; narrower ones into the boundary are
                    // kept apart.
                    if (aperture >= clearance_required) {
                        field.links.push_back({std::min(from, to), std::max(from, to), aperture});
                    } else if (from_traversable != to_traversable && aperture >= kClearance) {
                        // Direct these edges from the traversable cell to the boundary cell.
                        const auto core = from_traversable ? from : to;
                        const auto boundary = from_traversable ? to : from;

                        boundary_links.push_back({core, boundary, aperture});
                    }
                };

                // Each of the neighbour offsets.
                for (const auto [dx, dy, dz] : kAirNeighbourOffsets) {
                    const int nx = static_cast<int>(x) + dx;
                    const int ny = static_cast<int>(y) + dy;
                    const unsigned nz = z + dz;

                    // Only neighbours inside the lattice.
                    if (nx >= 0 && ny >= 0 && unsigned(nx) < lattice.size[0]
                        && unsigned(ny) < lattice.size[1] && nz < lattice.size[2]) {
                        link(lattice.index(nx, ny, nz));
                    }
                }
            }
        }
    }

    const auto attached =
        domain->interior
            ? retain_seeded_air(*domain, step, clearance_required, boundary_links, field, cells)
            : 0;
    bake_detail::segment_spatial_watershed(field, watershed);
    bake_detail::refine_spatial_visibility(visibility_scene, field, bake_settings, watershed);
    const auto remaining = maximum - plan.grids.size();
    bake_detail::SpatialVolumeFitSettings settings;

    settings.kind = bake_detail::SpatialVolumeKind::gi;
    settings.spacing.fill(fit_spacing);
    settings.padding = step * .25f;
    settings.maximum_dimension =
        std::min(16u, static_cast<unsigned>(std::floor(std::cbrt(maximum_probes) + 1e-5)));
    settings.maximum_parts = 0;
    settings.maximum_volumes = static_cast<unsigned>(remaining);

    // The structure takes what is left of the region budget.
    if (!remaining && !field.cells.empty()) {
        throw std::runtime_error("structure hints exceed the dense region budget");
    }

    const auto fit = bake_detail::fit_spatial_volumes(field, settings, execution);

    // The fit must cover the field within the budget.
    if (fit.uncovered || fit.over_budget || fit.volumes.size() > remaining) {
        throw std::runtime_error("structure watershed fit exceeds the dense region budget");
    }

    json << "\"voxel_spacing\":" << step << ",\"probe_spacing\":" << fit_spacing
         << ",\"cells\":" << field.cells.size() << ",\"attached_seeds\":" << attached
         << ",\"components\":" << field.components << ",\"basins\":" << field.basins.size()
         << ",\"visibility_splits\":" << field.visibility_splits.size() << ",\"boxes\":[";
    std::vector<Float3> probes;
    std::vector<bool> owned(field.cells.size());
    bool comma = false;

    // Mark the cells each fitted box owns.
    for (const auto& box : fit.volumes) {
        // The box's cells.
        for (const auto cell : box.cells) {
            owned[cell] = true;
        }

        auto grid = base;

        grid.frame = box.frame;
        grid.spacing = settings.spacing;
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
        std::vector<std::uint8_t> mask(grid.probe_count());
        unsigned valid = 0;
        auto first = grid.dimensions;
        std::array<unsigned, 3> last{};

        // Mark the grid's probes that have air near them.
        for (unsigned z = 0; z < grid.dimensions[2]; ++z) {
            // Each row.
            for (unsigned y = 0; y < grid.dimensions[1]; ++y) {
                // Each probe of the row.
                for (unsigned x = 0; x < grid.dimensions[0]; ++x) {
                    const auto pos =
                        add(grid.origin,
                            grid.frame.to_world(
                                {x * fit_spacing, y * fit_spacing, z * fit_spacing}
                            ));
                    std::array<int, 3> lower{};

                    // The lattice cell below the probe.
                    for (unsigned axis = 0; axis < 3; ++axis) {
                        lower[axis] =
                            static_cast<int>(std::floor((pos[axis] - lattice.origin[axis]) / step));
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
                            || unsigned(sample[0]) >= lattice.size[0]
                            || unsigned(sample[1]) >= lattice.size[1]
                            || unsigned(sample[2]) >= lattice.size[2]) {
                            continue;
                        }

                        const auto cell = cells[lattice.index(sample[0], sample[1], sample[2])];

                        supported = cell != ~0u && owned[cell]
                                    && domain->mesh->scene.clear(pos, field.cells[cell].position);
                    }

                    // A supported probe inside the domain is valid and grows the box.
                    if (supported && domain->contains(pos)) {
                        mask[x + grid.dimensions[0] * (y + grid.dimensions[1] * z)] = 1;
                        const std::array cell{x, y, z};

                        // Grow the box per axis.
                        for (unsigned axis = 0; axis < 3; ++axis) {
                            first[axis] = std::min(first[axis], cell[axis]);
                            last[axis] = std::max(last[axis], cell[axis]);
                        }

                        probes.push_back(pos);
                        ++valid;
                    }
                }
            }
        }

        // Release the box's cells.
        for (const auto cell : box.cells) {
            owned[cell] = false;
        }

        // An interior box is cropped to its valid probes plus one step.
        if (domain->interior && valid) {
            // Preserve a whole interpolation step around the reachable probes.
            // Empty planes farther out only inflate the box's overlap and atlas demand.
            const auto original = grid.dimensions;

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
                            mask.begin() + offset,
                            mask.begin() + offset + grid.dimensions[0]
                        );
                    }
                }

                mask = std::move(cropped);
                grid.validate();
            }
        }

        json << (comma ? "," : "") << "{\"basin\":" << box.basin
             << ",\"cells\":" << box.cells.size() << ",\"slots\":" << grid.probe_count()
             << ",\"probes\":" << valid << ",\"corners\":[";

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
        comma = true;

        // Only grids with valid probes join the plan.
        if (valid) {
            plan.grids.push_back(
                {grid,
                 std::move(mask),
                 [domain](Float3 nominal, Float3 actual) {
                     return nominal == actual
                            || (domain->mesh->scene.clear(nominal, actual)
                                && domain->contains(actual));
                 },
                 {},
                 group,
                 domain->interior}
            );
        }
    }

    json << "]},\"" << side << "_probes\":[";

    // Write the probe positions.
    for (unsigned i = 0; i < probes.size(); ++i) {
        if (i) {
            json << ',';
        }

        write_point(json, probes[i]);
    }

    json << ']';
    std::vector<Float3> reachable;

    // Inside, every reached cell is a probe position.
    if (domain->interior) {
        reachable.reserve(field.cells.size());

        // One per cell.
        for (const auto& cell : field.cells) {
            reachable.push_back(cell.position);
        }
    }

    return reachable;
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
}  // namespace

std::string structure_hints_hash(const std::filesystem::path& level) {
    const auto path = level / "structure-hints.json";

    return std::filesystem::is_regular_file(path) ? bake_json::file_hash(path) : std::string{};
}

StructurePlan plan_structure_hints(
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

    // An empty hint list has no plan.
    if (doc["hints"].items().empty()) {
        return result;
    }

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
    const auto mesh = std::make_shared<const Mesh>(std::move(*collision), ship_collision);
    BakeScene visibility_geometry;

    // Visibility uses only support triangles.
    for (unsigned i = 0; i < mesh->triangles.size(); ++i) {
        // Copy each support triangle.
        if (mesh->supports(i)) {
            BakeTriangle solid;

            solid.vertices = mesh->triangles[i].vertices;
            visibility_geometry.triangles.push_back(solid);
        }
    }

    const bake_detail::Scene visibility_scene(
        visibility_geometry,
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

    // Plan each hint group.
    for (unsigned group = 0; group < doc["hints"].items().size(); ++group) {
        const auto& hint = doc["hints"][group];

        // Picks and seeds are bounded lists.
        if (!hint["picks"].is_array() || hint["picks"].items().size() > 256
            || !hint["seeds"].is_array() || hint["seeds"].items().size() > 256) {
            throw std::runtime_error("structure hints require bounded picks and seeds arrays");
        }

        std::set<unsigned> picked;
        std::set<unsigned> sampled_triangles;

        // Each pick must name a triangle of this collision.
        for (const auto& pick : hint["picks"].items()) {
            const auto index = pick["triangle_index"].number(-1);
            const auto& vertices = pick["triangle_vertices"];
            const auto& fingerprint = pick["triangle_fingerprint"];

            // The index must be whole, in range and of the named piece.
            if (!(index >= 0 && index < double(mesh->triangles.size()))
                || std::trunc(index) != index
                || pick["piece_id"].number(-1) != mesh->pieces[static_cast<unsigned>(index)]
                || (fingerprint.is_null() && vertices.items().size() != 3)) {
                throw std::runtime_error(
                    "structure pick does not match the collision used for this bake; re-pick the "
                    "piece"
                );
            }

            const auto triangle = static_cast<unsigned>(index);
            const auto& actual = mesh->triangles[triangle].vertices;

            const bool matches =
                fingerprint.is_null()
                    ? std::array{point(vertices[0]), point(vertices[1]), point(vertices[2])}
                          == actual
                    : fingerprint.number(-1) == triangle_fingerprint(actual);

            // The triangle's vertices or fingerprint must match.
            if (!matches) {
                throw std::runtime_error("structure pick vertices changed; re-pick the piece");
            }

            // Only support triangles pick their piece.
            if (mesh->triangles[triangle].support) {
                picked.insert(mesh->pieces[triangle]);
            }

            sampled_triangles.insert(triangle);
        }

        const auto added = direct_contacts(*mesh, picked);
        auto members = picked;
        Bounds bounds;

        report << (group ? "," : "") << "{\"name\":" << bake_json::json_text(hint["name"])
               << ",\"contacts\":[";
        bool comma = false;

        // Pieces that touch the picks join the structure.
        for (const auto& [piece, triangles] : added) {
            members.insert(piece);
            report << (comma ? "," : "") << "{\"piece\":" << piece
                   << ",\"source_triangle\":" << triangles.first
                   << ",\"contact_triangle\":" << triangles.second << '}';
            comma = true;
        }

        // Sample about eight triangles from each member piece.
        for (const auto piece : members) {
            const auto& triangles = mesh->members[piece];
            const auto stride = std::max<std::size_t>(1, triangles.size() / 8);

            // Every stride-th triangle.
            for (std::size_t i = 0; i < triangles.size(); i += stride) {
                sampled_triangles.insert(triangles[i]);
            }

            // Grow the bounds over the piece.
            for (const auto triangle : mesh->members[piece]) {
                // Each vertex.
                for (const auto p : mesh->triangles[triangle].vertices) {
                    bounds.add_point(p);
                }
            }
        }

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
        constexpr float interior_band = 8.f;
        const auto reach = std::max(32.f, spacing * 4);

        auto inside =
            std::make_shared<Domain>(Domain{mesh, members, {}, true, interior_band, reach});
        auto outside =
            std::make_shared<Domain>(Domain{mesh, members, {}, false, exterior_band, reach});
        report << "],\"bounds\":";

        // An empty structure has no bounds.
        if (members.empty()) {
            report << "null";
        } else {
            report << '[';
            write_point(report, bounds.lo);
            report << ',';
            write_point(report, bounds.hi);
            report << ']';
        }

        report << ",\"seeds\":[";
        comma = false;

        // Check each seed.
        for (const auto& seed : hint["seeds"].items()) {
            const auto p = point(seed["position"]);
            const auto side = seed["side"].string();

            // A seed is interior or exterior.
            if (side != "interior" && side != "exterior") {
                throw std::runtime_error("invalid structure seed side");
            }

            auto& domain = side == "interior" ? *inside : *outside;
            const auto enclosing = enclosure(*mesh, members, p, reach);
            const char* issue = nullptr;

            // A seed must be near the structure, clear of it, and enclosed for its side.
            if (!bounds.contains(p, reach)) {
                issue = "Too far from the structure.";
            } else if (near_surface(*mesh, p, kClearance)) {
                issue = "Too close to collision.";
            } else if (inside_closed_piece(*mesh, p)) {
                issue = "Inside a closed collision solid.";
            } else if (domain.interior && enclosing.blocked < 13) {
                issue = "Interior seed opens into free space.";
            } else if (!domain.interior && enclosing.blocked > 20) {
                issue = "Exterior seed is enclosed by the structure.";
            }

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
            comma = true;
        }

        log << hint["name"].string() << ": " << picked.size() << " picked pieces, " << added.size()
            << " direct contacts, " << inside->seeds.size() << " interior and "
            << outside->seeds.size() << " exterior seeds accepted\n";
        report << ']';
        const auto reachable = fit_domain(
            inside,
            visibility_scene,
            bake_settings,
            bounds,
            base,
            interior_cell_spacing,
            interior_spacing,
            group,
            available_grids,
            maximum_probes,
            execution,
            result,
            report
        );
        fit_domain(
            outside,
            visibility_scene,
            bake_settings,
            bounds,
            base,
            spacing * .5f,
            exterior_spacing,
            group,
            available_grids,
            maximum_probes,
            execution,
            result,
            report
        );
        const std::vector<unsigned> triangle_samples(
            sampled_triangles.begin(), sampled_triangles.end()
        );
        sample_receivers(*inside, triangle_samples, reachable, group, result.receivers);
        sample_receivers(*outside, triangle_samples, {}, group, result.receivers);
        report << '}';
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
