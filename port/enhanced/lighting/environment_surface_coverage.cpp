// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Surface receivers, independent of photograph selection and GI allocation.

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <map>
#include <numeric>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include "common/log.h"
#include "common/profiler.h"
#include "enhanced/lighting/bake_material.h"
#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/bake_scene.h"
#include "enhanced/lighting/environment_bake.h"

namespace openrac::lighting {
namespace {
using namespace bake_detail;
using Key = std::array<int, 4>;

struct Hash {
    size_t operator()(const Key& k) const {
        size_t h = 1469598103934665603ull;

        // FNV-1a over the key.
        for (auto v : k) {
            h = (h ^ size_t(unsigned(v))) * 1099511628211ull;
        }

        return h;
    }
};

float length(Float3 p) {
    return std::sqrt(dot(p, p));
}

Float3 subtract(Float3 a, Float3 b) {
    return add(a, mul(b, -1));
}

Float3 normalise(Float3 p) {
    return mul(p, 1 / std::max(.000001f, length(p)));
}

Float3 cross3(Float3 a, Float3 b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

float fade(const EnvironmentInfluence& v, Float3 p) {
    p = v.frame.to_local(p);
    float edge = 1;

    // The distance to the nearest face per axis.
    for (unsigned k = 0; k < 3; ++k) {
        edge = std::min({edge, p[k] - v.minimum[k], v.maximum[k] - p[k]});
    }

    const float t = std::clamp(edge / .75f, 0.f, 1.f);

    return t * t * (3 - 2 * t);
}

struct Cloud {
    Float3 p{}, n{}, lo{}, hi{};
    double area = 0;
    unsigned owner = ~0u;
};

struct Anchor {
    Float3 p;
    unsigned owner;
    bool underwater;
    std::optional<float> water;
};

std::array<Float3, 8> corners(Float3 lo, Float3 hi) {
    std::array<Float3, 8> p;

    // Each corner.
    for (unsigned i = 0; i < 8; ++i) {
        // Set bits pick the far side.
        for (unsigned k = 0; k < 3; ++k) {
            p[i][k] = i & (1 << k) ? hi[k] : lo[k];
        }
    }

    return p;
}

float coverage(const EnvironmentInfluence& v, const Cloud& c) {
    float result = 1;

    // The weakest fade over the cloud's corners.
    for (auto p : corners(c.lo, c.hi)) {
        result = std::min(result, fade(v, p));
    }

    return result;
}

bool clear(const Scene& scene, Float3 a, Float3 b, float bias) {
    const auto delta = subtract(b, a);
    const float d = length(delta);

    return d <= bias * 2 || !scene.occluded(a, mul(delta, 1 / d), bias, std::max(bias, d - bias));
}

struct Samples {
    std::vector<Cloud> cloud;
    std::vector<unsigned> sorted;
};

// Returns the coarse eight-unit cell of `p`.
Key coarse_bin(Float3 p) {
    return Key{int(std::floor(p[0] / 8)), int(std::floor(p[1] / 8)), int(std::floor(p[2] / 8)), 0};
}

// Returns the highest vertex of `geometry`.
float highest_vertex(const BakeScene& geometry) {
    float maximum_z = -INFINITY;

    // Find the highest vertex.
    for (const auto& t : geometry.triangles) {
        // Each corner.
        for (auto p : t.vertices) {
            maximum_z = std::max(maximum_z, p[2]);
        }
    }

    return maximum_z;
}

// Returns the cells of the search shell `reach` cells out: the first shell is full, later ones
// only their surface.
// Adds the cells of the search shell `reach` cells out in the Z row at `x`, `y` to `result`.
void add_shell_row(std::vector<Key>& result, int reach, int x, int y) {
    // Each Z.
    for (int z = -reach; z <= reach; ++z) {
        // The first shell is full; later ones only their surface.
        if (reach == 1 || std::max({std::abs(x), std::abs(y), std::abs(z)}) == reach) {
            result.push_back({x, y, z, 0});
        }
    }
}

// Returns the cells of the search shell `reach` cells out, in X, Y, Z order.
std::vector<Key> search_shell(int reach) {
    std::vector<Key> result;

    // Each X.
    for (int x = -reach; x <= reach; ++x) {
        // Each Y.
        for (int y = -reach; y <= reach; ++y) {
            add_shell_row(result, reach, x, y);
        }
    }

    return result;
}

// A corner of a split render triangle, with its texture barycentrics.
struct Vertex {
    Float3 p;
    Float2 bary;
};

// A part of a render triangle, and how many times it was split.
struct Triangle {
    std::array<Vertex, 3> v;
    unsigned depth;
};

// The longest edge of a part.
struct LongestEdge {
    unsigned edge = 0;  // Its first corner.
    float longest = 0;  // Its length.
};

// Finds the longest edge of `part`.
LongestEdge longest_edge(const Triangle& part) {
    unsigned edge = 0;
    float longest = 0;

    // Find the longest edge.
    for (unsigned k = 0; k < 3; ++k) {
        const float d = length(subtract(part.v[k].p, part.v[(k + 1) % 3].p));

        // Keep the longest.
        if (d > longest) {
            longest = d;
            edge = k;
        }
    }

    return {edge, longest};
}

// What a sample is in: the regions that hold it and how strongly.
struct RegionMarks {
    unsigned words = 1;                      // Words per sample's capture bit set.
    std::vector<std::uint64_t> photographs;  // Capture bits of each sample.
    std::vector<float> confidence;           // Strongest region coverage of each sample.
    std::vector<unsigned> overlap_counts;    // Regions that hold each sample strongly.
};

// Surface samples, the reachable witnesses that can see them and the regions that hold them.
class SurfaceAudit {
public:
    // Audits with the scenes `collision` and `visible`, for regions `original` and `captures`.
    SurfaceAudit(
        const Scene& collision,
        const Scene& visible,
        const BakeSettings& settings,
        std::span<const EnvironmentInfluence> original,
        std::span<const EnvironmentProbe> captures
    )
        : m_collision(collision),
          m_visible(visible),
          m_settings(settings),
          m_original(original),
          m_captures(captures) {}

    // Adds the witness anchors above each floor of `floors`, under the roof or below `maximum_z`.
    void add_anchors(std::span<const EnvironmentFloorSample> floors, float maximum_z) {
        const profiling::Zone timing("Reflection witness anchors");
        // Add an anchor for each floor.
        for (const auto& f : floors) {
            add_floor_anchors(f, maximum_z);
        }
    }

    // Samples both sides of each render triangle of `render`.
    void sample_render(const BakeScene& render) {
        const profiling::Zone timing("Sample reflection surfaces");
        // Split each render triangle.
        for (const auto& t : render.triangles) {
            sample_triangle(render, t);
        }
    }

    // Swimming surfaces are samples too.
    void sample_swimming_surfaces(std::span<const EnvironmentFloorSample> floors) {
        // Each floor.
        for (const auto& f : floors) {
            // Facing up.
            if (f.swimming_surface) {
                add_sample(f.position, {0, 0, 1}, 4);
                add_sample(f.position, {0, 0, -1}, 4);
            }
        }
    }

    // Returns the samples.
    [[nodiscard]] const std::vector<Cloud>& clouds() const { return m_samples.cloud; }

    // Returns the witness anchors.
    [[nodiscard]] const std::vector<Anchor>& witnesses() const { return m_anchors; }

    // Each side needs a collision-clear witness in reachable air/water. Roof backs, sealed
    // cavities and distant background surfaces cannot claim a local probe: finds each sample's
    // owner, dropping those without one.
    void find_witnesses(const BakeExecution& execution) {
        const profiling::Zone timing("Find reflection surface witnesses");
        auto& samples = m_samples;
        const auto& collision = m_collision;
        const auto& visible = m_visible;

        constexpr std::size_t kChunkSize = 2048;

        parallel_bake_indices(
            (samples.cloud.size() + kChunkSize - 1) / kChunkSize,
            execution,
            [&](std::size_t chunk) {
                const auto begin = chunk * kChunkSize;
                const auto end = std::min(begin + kChunkSize, samples.cloud.size());

                // Find each sample's owner.
                for (auto i = begin; i < end; ++i) {
                    find_witness(samples.cloud[i]);
                }
                collision.check_error();
                visible.check_error();
            }
        );
        // Preserve sample order and the original sequence of floating-point sums.
        std::erase_if(samples.cloud, [](const Cloud& c) { return c.owner == ~0u; });
    }

    // Measures the samples' coverage by `influences` into `report`.
    void measure(
        std::span<const EnvironmentInfluence> influences,
        EnvironmentPlacementReport::SurfaceCoverage& report
    ) {
        const profiling::Zone timing("Measure reflection surface coverage");
        auto& samples = m_samples;

        samples.sorted.resize(samples.cloud.size());
        std::iota(samples.sorted.begin(), samples.sorted.end(), 0u);
        std::stable_sort(samples.sorted.begin(), samples.sorted.end(), [&](unsigned a, unsigned b) {
            return samples.cloud[a].p[0] < samples.cloud[b].p[0];
        });
        report.parents.resize(influences.size());
        std::iota(report.parents.begin(), report.parents.end(), 0u);
        RegionMarks marks;
        auto& words = marks.words;

        marks.confidence.resize(samples.cloud.size());
        marks.overlap_counts.resize(samples.cloud.size());

        // Words for the capture bit sets.
        for (const auto& box : m_original) {
            words = std::max(words, box.capture / 64 + 1);
        }

        marks.photographs.resize(samples.cloud.size() * words);

        // Mark the samples inside each region.
        for (const auto& box : influences) {
            mark_region(box, marks);
        }

        sum_samples(marks, report);

        // Compatibility fields describe the same immutable allocation.
        report.initial_covered_area = report.covered_area;
        report.initial_overlap_area = report.overlap_area;
        report.initial_distinct_overlaps = report.distinct_overlaps;
        report.initial_weighted_overlaps = report.weighted_overlaps;
    }

private:
    // Returns the centre of region `i`: its capture, or its box's centre.
    [[nodiscard]] Float3 region_centre(unsigned i) const {
        const auto& original = m_original;
        const auto& captures = m_captures;

        return original[i].capture < captures.size()
                   ? captures[original[i].capture].position
                   : original[i].frame.to_world(
                         mul(add(original[i].minimum, original[i].maximum), .5f)
                     );
    }

    // Returns the region that best holds `body`, or ~0u.
    [[nodiscard]] unsigned best_owner(Float3 body) const {
        const auto& original = m_original;

        unsigned owner = ~0u;
        float best = 0;

        // The region that best holds the floor owns it.
        for (unsigned i = 0; i < original.size(); ++i) {
            const auto centre = region_centre(i);
            const auto delta = subtract(body, centre);
            const float score = fade(original[i], body) / (1 + dot(delta, delta) / (24 * 24));

            // Keep the best.
            if (score > best) {
                best = score;
                owner = i;
            }
        }

        return owner;
    }

    // Returns the region nearest to `body`.
    [[nodiscard]] unsigned nearest_owner(Float3 body) const {
        unsigned owner = ~0u;

        float nearest = INFINITY;

        // Each region.
        for (unsigned i = 0; i < m_original.size(); ++i) {
            const auto centre = region_centre(i);
            const auto d = subtract(body, centre);

            // Keep the nearest.
            if (dot(d, d) < nearest) {
                nearest = dot(d, d);
                owner = i;
            }
        }

        return owner;
    }

    // Adds the witness anchors above floor `f`.
    void add_floor_anchors(const EnvironmentFloorSample& f, float maximum_z) {
        const auto& settings = m_settings;
        const auto& collision = m_collision;
        const auto& visible = m_visible;
        auto& anchors = m_anchors;
        auto& grid = m_grid;

        auto p = f.position;

        p[2] += .1f;
        const auto roof =
            collision.trace(p, {0, 0, 1}, settings.ray_bias, std::max(30.f, maximum_z - p[2] + 1));
        float top = roof.hit.geomID != RTC_INVALID_GEOMETRY_ID
                        ? p[2] + roof.ray.tfar
                        : f.position[2] + settings.traversal.player_height * 12;

        // Underwater floors stop at the water.
        if (f.underwater && f.water_height) {
            top = std::min(top, *f.water_height);
        }

        auto body = f.position;

        body[2] = std::min(f.position[2] + 1.25f, top - .25f);
        unsigned owner = best_owner(body);

        // Without one, the nearest region owns it.
        if (owner == ~0u) {
            owner = nearest_owner(body);
        }

        // Try the anchor at several heights.
        for (const float z :
             {std::min(f.position[2] + .15f, top - .25f),
              body[2],
              std::min(f.position[2] + 2.5f, top - .25f),
              (body[2] + top - .5f) * .5f,
              top - .5f}) {
            p = body;
            p[2] = z;

            // The line from the body must be clear.
            if (!clear(collision, body, p, settings.ray_bias)
                || !clear(visible, body, p, settings.ray_bias)) {
                continue;
            }

            grid[coarse_bin(p)].push_back(unsigned(anchors.size()));
            anchors.push_back({p, owner, f.underwater, f.water_height});
        }
    }

    // True when an anchor of `cell` is in front of the surface at `p`, facing `n`, within 32 units.
    [[nodiscard]] bool anchor_in_cell(const Key& cell, Float3 p, Float3 n) const {
        const auto& anchors = m_anchors;
        const auto found = m_grid.find(cell);

        // Empty cells are skipped.
        if (found == m_grid.end()) {
            return false;
        }

        // Each anchor of the cell.
        for (auto i : found->second) {
            const auto d = subtract(anchors[i].p, p);

            // In front of the surface and within 32 units.
            if (dot(d, n) > .35f && dot(d, d) <= 32 * 32) {
                return true;
            }
        }

        return false;
    }

    // True when the shell `reach` cells out of `cell` has an anchor in front of the surface.
    [[nodiscard]] bool anchor_in_shell(const Key& cell, int reach, Float3 p, Float3 n) const {
        // Each cell of the shell, which past the first shell is only its surface.
        for (const auto& offset : m_shells[reach - 1]) {
            // An anchor of the cell.
            if (anchor_in_cell(
                    {cell[0] + offset[0], cell[1] + offset[1], cell[2] + offset[2], 0}, p, n
                )) {
                return true;
            }
        }

        return false;
    }

    // Returns the conservative normal/view-biased selection footprint of the surface at `p` facing
    // `n`, including grazing views.
    static std::pair<Float3, Float3> footprint(Float3 p, Float3 n) {
        const auto u =
            normalise(cross3(n, std::abs(n[2]) < .9f ? Float3{0, 0, 1} : Float3{0, 1, 0}));
        const auto v = cross3(n, u);
        auto lo = add(p, mul(n, .5f));
        auto hi = lo;

        // Each side of the sample.
        for (const float a : {-1.f, 1.f}) {
            // Four corners around the sample.
            for (const float b : {-1.f, 1.f}) {
                auto q = add(add(p, mul(n, .35f)), add(mul(u, a * .36f), mul(v, b * .36f)));

                // Grow the bounds per axis.
                for (unsigned k = 0; k < 3; ++k) {
                    lo[k] = std::min(lo[k], q[k]);
                    hi[k] = std::max(hi[k], q[k]);
                }
            }
        }

        return {lo, hi};
    }

    // Adds a sample of `area` at `p` facing `n`, if an anchor can see it, to its cell's cloud.
    void add_sample(Float3 p, Float3 n, double area) {
        auto& samples = m_samples;
        const auto cell = coarse_bin(p);
        bool nearby = false;

        // Look for an anchor in growing shells.
        for (int reach = 1; reach <= 3 && !nearby; ++reach) {
            nearby = anchor_in_shell(cell, reach, p, n);
        }

        // Samples no anchor can see are dropped.
        if (!nearby) {
            return;
        }

        unsigned axis = 0;

        // Find the normal's major axis.
        for (unsigned k = 1; k < 3; ++k) {
            // Keep the larger.
            if (std::abs(n[k]) > std::abs(n[axis])) {
                axis = k;
            }
        }

        const int direction =
            int(axis * 8) + (n[0] < 0 ? 1 : 0) + (n[1] < 0 ? 2 : 0) + (n[2] < 0 ? 4 : 0);
        const Key key{
            int(std::floor(p[0])), int(std::floor(p[1])), int(std::floor(p[2])), direction
        };
        const auto [lo, hi] = footprint(p, n);

        const auto [it, inserted] = m_sample_index.try_emplace(key, unsigned(samples.cloud.size()));

        // New cells add a cloud.
        if (inserted) {
            // Clouds are capped at four million.
            if (samples.cloud.size() >= 4000000) {
                throw std::runtime_error("reflection surface sample budget exceeded");
            }

            samples.cloud.push_back({p, n, lo, hi, area});
        } else {
            auto& c = samples.cloud[it->second];

            c.area += area;

            // A known cell grows its bounds.
            for (unsigned k = 0; k < 3; ++k) {
                c.lo[k] = std::min(c.lo[k], lo[k]);
                c.hi[k] = std::max(c.hi[k], hi[k]);
            }
        }
    }

    // Samples the corners and the centre of `part` of render triangle `t`, facing `n`.
    void sample_part(
        const BakeScene& render,
        const BakeTriangle& t,
        const Triangle& part,
        Float3 n,
        float twice_area
    ) {
        const Vertex centre{
            mul(add(add(part.v[0].p, part.v[1].p), part.v[2].p), 1.f / 3),
            {(part.v[0].bary[0] + part.v[1].bary[0] + part.v[2].bary[0]) / 3,
             (part.v[0].bary[1] + part.v[1].bary[1] + part.v[2].bary[1]) / 3}
        };

        // Sample the corners and the centre.
        for (unsigned j = 0; j < 4; ++j) {
            const auto sample = j == 3 ? centre : part.v[j];

            // Cut-out texels are skipped.
            if (t.texture >= 0
                && material_opacity(render, t, sample.bary[0], sample.bary[1]) < t.alpha_cutoff) {
                continue;
            }

            const double area = double(twice_area) * .5 * (j == 3 ? .5 : 1. / 6);

            add_sample(sample.p, n, area);
            add_sample(sample.p, mul(n, -1), area);
        }
    }

    // Splits render triangle `t` into parts no longer than two units, up to 16 levels, and samples
    // each.
    void sample_triangle(const BakeScene& render, const BakeTriangle& t) {
        std::vector<Triangle> pending;

        pending.push_back(
            {{{{t.vertices[0], {0, 0}}, {t.vertices[1], {1, 0}}, {t.vertices[2], {0, 1}}}}, 0}
        );

        // Until none are left.
        while (!pending.empty()) {
            auto part = pending.back();

            pending.pop_back();
            const auto normal =
                cross3(subtract(part.v[1].p, part.v[0].p), subtract(part.v[2].p, part.v[0].p));
            const float twice_area = length(normal);

            // Degenerate parts are skipped.
            if (twice_area < 1e-7f) {
                continue;
            }

            const auto [edge, longest] = longest_edge(part);

            // Large parts split along it, up to 16 levels.
            if (longest > 2 && part.depth < 16) {
                const auto a = part.v[edge];
                const auto b = part.v[(edge + 1) % 3];
                const auto c = part.v[(edge + 2) % 3];

                Vertex mid{
                    mul(add(a.p, b.p), .5f),
                    {(a.bary[0] + b.bary[0]) * .5f, (a.bary[1] + b.bary[1]) * .5f}
                };
                pending.push_back({{{a, mid, c}}, part.depth + 1});
                pending.push_back({{{mid, b, c}}, part.depth + 1});
                continue;
            }

            const auto n = mul(normal, 1 / twice_area);

            sample_part(render, t, part, n, twice_area);
        }
    }

    // Finds the closest few anchors of `shell` around `key` in front of `n` from `target` into
    // `nearest`, as a heap; returns how many.
    using Candidate = std::pair<float, unsigned>;

    std::size_t nearest_anchors(
        Float3 target,
        Float3 n,
        const std::vector<Key>& shell,
        const Key& key,
        std::array<Candidate, 16>& nearest
    ) const {
        const auto& anchors = m_anchors;
        const auto& witness_grid = m_grid;
        auto end = nearest.begin();

        // Each offset.
        for (const auto& offset : shell) {
            const auto found =
                witness_grid.find({key[0] + offset[0], key[1] + offset[1], key[2] + offset[2], 0});

            // Empty cells are skipped.
            if (found == witness_grid.end()) {
                continue;
            }

            // Each anchor of the cell.
            for (auto i : found->second) {
                const auto delta = subtract(anchors[i].p, target);
                const float squared = dot(delta, delta);

                // Behind the surface or past 32 units is skipped.
                if (dot(delta, n) <= 0 || squared > 32 * 32) {
                    continue;
                }

                const Candidate candidate{squared, i};

                // Keep the closest few.
                if (end != nearest.end()) {
                    *end++ = candidate;
                    std::push_heap(nearest.begin(), end);
                } else if (candidate < nearest.front()) {
                    std::pop_heap(nearest.begin(), end);
                    *(end - 1) = candidate;
                    std::push_heap(nearest.begin(), end);
                }
            }
        }

        return std::size_t(end - nearest.begin());
    }

    // True when anchor `a` sees `target` along a clear line on its side of the water.
    [[nodiscard]] bool witness_clear(const Anchor& a, Float3 target) const {
        const auto& settings = m_settings;
        const auto& collision = m_collision;
        const auto& visible = m_visible;

        // An anchor on the other side of its water is skipped.
        if (a.water
            && ((a.underwater && target[2] > *a.water)
                || (!a.underwater && target[2] < *a.water))) {
            return false;
        }

        // A clear line gives the owner.
        return clear(collision, a.p, target, settings.ray_bias)
               && clear(visible, a.p, target, settings.ray_bias);
    }

    // Gives sample `c` the owner of the closest clear anchor in its first shell that has one.
    void find_witness(Cloud& c) const {
        const auto& anchors = m_anchors;

        const auto target = add(c.p, mul(c.n, .35f));
        const auto key = coarse_bin(target);

        // Search shell by shell.
        for (const auto& shell : m_shells) {
            // Keep exactly the original closest candidates, ordered by distance
            // then anchor ID. Water and visibility still filter after selection.
            std::array<Candidate, 16> nearest;
            const auto end = nearest.begin() + nearest_anchors(target, c.n, shell, key, nearest);

            std::sort_heap(nearest.begin(), end);

            // Try the closest anchors.
            for (auto entry = nearest.begin(); entry != end; ++entry) {
                const auto& a = anchors[entry->second];

                // Only an anchor with a clear line gives the owner.
                if (!witness_clear(a, target)) {
                    continue;
                }

                c.owner = a.owner;

                // Stop at the first owner.
                if (c.owner != ~0u) {
                    return;
                }

                break;
            }
        }
    }

    // Marks the samples inside region `box` in `marks`.
    void mark_region(const EnvironmentInfluence& box, RegionMarks& marks) const {
        const auto& samples = m_samples;
        const auto words = marks.words;
        auto& photographs = marks.photographs;
        auto& confidence = marks.confidence;
        auto& overlap_counts = marks.overlap_counts;

        Float3 lo{INFINITY, INFINITY, INFINITY};
        Float3 hi{-INFINITY, -INFINITY, -INFINITY};

        // Each corner in world space.
        for (auto p : corners(box.minimum, box.maximum)) {
            p = box.frame.to_world(p);

            // Grow the bounds per axis.
            for (unsigned k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], p[k] - 1);
                hi[k] = std::max(hi[k], p[k] + 1);
            }
        }

        auto first = std::lower_bound(
            samples.sorted.begin(), samples.sorted.end(), lo[0], [&](unsigned j, float x) {
                return samples.cloud[j].p[0] < x;
            }
        );

        // Each sample in the X range.
        for (auto it = first; it != samples.sorted.end() && samples.cloud[*it].p[0] <= hi[0];
             ++it) {
            const auto& c = samples.cloud[*it];

            // Samples outside the Y and Z range are skipped.
            if (c.p[1] < lo[1] || c.p[1] > hi[1] || c.p[2] < lo[2] || c.p[2] > hi[2]) {
                continue;
            }

            const float f = fade(box, add(c.p, mul(c.n, .4f)));

            overlap_counts[*it] += f >= .2f;

            // Strong fades mark the capture.
            if (f >= .2f) {
                photographs[size_t(*it) * words + box.capture / 64] |= std::uint64_t(1)
                                                                       << (box.capture % 64);
            }

            // Any fade sets the confidence.
            if (f > 0) {
                confidence[*it] = std::max(confidence[*it], coverage(box, c));
            }
        }
    }

    // Sums each sample's area into `report`.
    void sum_samples(
        const RegionMarks& marks, EnvironmentPlacementReport::SurfaceCoverage& report
    ) const {
        const auto& samples = m_samples;
        const auto words = marks.words;
        const auto& photographs = marks.photographs;
        const auto& confidence = marks.confidence;
        const auto& overlap_counts = marks.overlap_counts;

        // Sum each sample's area.
        for (unsigned i = 0; i < samples.cloud.size(); ++i) {
            const auto& c = samples.cloud[i];
            const float strong = confidence[i];
            const unsigned overlaps = overlap_counts[i];

            // Zero-area samples are skipped.
            if (c.area == 0) {
                continue;
            }

            unsigned distinct = 0;

            // Count the distinct captures.
            for (unsigned word = 0; word < words; ++word) {
                distinct += std::popcount(photographs[size_t(i) * words + word]);
            }

            report.distinct_overlaps += c.area * distinct;
            report.weighted_overlaps += c.area * overlaps;
            report.relevant_area += c.area;

            // Fully covered area.
            if (strong > .999f) {
                report.covered_area += c.area;
            } else if (strong >= .01f) {
                report.weak_area += c.area;
            } else {
                report.uncovered_area += c.area;
            }

            // Area seen by more than one capture.
            if (overlaps > 1) {
                report.overlap_area += c.area;
            }

            report.samples.push_back(
                {c.p, c.n, float(c.area), strong, c.owner, overlaps, distinct}
            );
        }
    }

    const Scene& m_collision;                                     // Gameplay collision.
    const Scene& m_visible;                                       // Visible geometry.
    const BakeSettings& m_settings;                               // Ray bias and player size.
    std::span<const EnvironmentInfluence> m_original;             // Regions as given.
    std::span<const EnvironmentProbe> m_captures;                 // Region captures.
    std::vector<Anchor> m_anchors;                                // Reachable witnesses.
    std::unordered_map<Key, std::vector<unsigned>, Hash> m_grid;  // Anchors by coarse cell.
    std::unordered_map<Key, unsigned, Hash> m_sample_index;       // Cloud of each fine cell.
    Samples m_samples;                                            // Surface samples.
    // Precomputed search shells for every surface point.
    std::array<std::vector<Key>, 3> m_shells{search_shell(1), search_shell(2), search_shell(3)};
};

}  // namespace

// NOLINTNEXTLINE(readability-function-size): seven inputs, a public API the baker and tests call
EnvironmentPlacementReport::SurfaceCoverage measure_environment_surface_coverage(
    const BakeScene& render,
    const BakeScene& geometry,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    std::span<const EnvironmentInfluence> influences,
    std::span<const EnvironmentProbe> captures,
    const BakeExecution& execution
) {
    using namespace bake_detail;
    const profiling::Zone timing("Reflection surface coverage audit");
    EnvironmentPlacementReport::SurfaceCoverage report;

    // No regions or floors, nothing to measure.
    if (influences.empty() || floors.empty()) {
        return report;
    }

    // Inputs must be in range.
    if (influences.size() > kEnvironmentProbeLimit || !std::isfinite(settings.ray_bias)
        || settings.ray_bias <= 0 || !std::isfinite(settings.traversal.player_height)
        || settings.traversal.player_height <= 0) {
        throw std::runtime_error("invalid reflection surface coverage inputs");
    }

    const auto audit_start = std::chrono::steady_clock::now();

    const Scene collision(geometry, {}, {.prepare_emission_averages = false});
    const Scene visible(render, {}, {.prepare_emission_averages = false});
    SurfaceAudit audit(collision, visible, settings, influences, captures);

    audit.add_anchors(floors, highest_vertex(geometry));
    audit.sample_render(render);
    audit.sample_swimming_surfaces(floors);

    log::info(
        "reflection coverage: {} surface candidates, {} reachable witnesses",
        audit.clouds().size(),
        audit.witnesses().size()
    );
    const auto witness_start = std::chrono::steady_clock::now();

    audit.find_witnesses(execution);

    const auto witness_end = std::chrono::steady_clock::now();

    audit.measure(influences, report);

    collision.check_error();
    visible.check_error();
    const auto audit_end = std::chrono::steady_clock::now();

    const auto seconds = [](auto elapsed) {
        return std::chrono::duration<double>(elapsed).count();
    };
    log::info(
        "reflection coverage audit: {:.3f}s total ({:.3f}s prepare, {:.3f}s witnesses, {:.3f}s "
        "measure)",
        seconds(audit_end - audit_start),
        seconds(witness_start - audit_start),
        seconds(witness_end - witness_start),
        seconds(audit_end - witness_end)
    );

    return report;
}
}  // namespace openrac::lighting
