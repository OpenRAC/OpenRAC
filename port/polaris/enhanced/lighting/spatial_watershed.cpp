// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The spatial watershed (spatial_watershed.h): the cells of open space, the links between them, and
// the basins and portals found by flooding the clearance field.

#include "polaris/enhanced/lighting/spatial_watershed.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <queue>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

#include "common/profiler.h"
#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/room_distance_field.h"

namespace openrac::lighting::bake_detail {
namespace {
using Bin = std::array<int, 3>;

// Column lookup is by key only; insertion order within a column defines the traversal order.
struct BinHash {
    std::size_t operator()(const Bin& bin) const noexcept {
        std::uint64_t hash = 14695981039346656037ull;

        for (int coordinate : bin) {
            hash = (hash ^ static_cast<std::uint32_t>(coordinate)) * 1099511628211ull;
        }

        return static_cast<std::size_t>(hash);
    }
};

float distance(Float3 a, Float3 b) {
    const auto d = add(a, mul(b, -1));

    return std::sqrt(dot(d, d));
}

bool clear(const Scene& scene, Float3 a, Float3 b, float bias) {
    const float length = distance(a, b);

    return length <= bias * 2
           || !scene.occluded(
               a, mul(add(b, mul(a, -1)), 1 / length), bias, std::max(bias, length - bias)
           );
}

void validate(const SpatialWatershedSettings& o) {
    // Every step, scale and limit must be finite and in range.
    if (!std::isfinite(o.horizontal_step) || o.horizontal_step <= 0
        || !std::isfinite(o.vertical_step) || o.vertical_step <= 0
        || !std::isfinite(o.air_height_scale) || o.air_height_scale <= 0
        || !std::isfinite(o.maximum_height) || o.maximum_height <= 0
        || !std::isfinite(o.maximum_clearance) || o.maximum_clearance <= 0
        || !std::isfinite(o.relative_prominence) || o.relative_prominence < 0
        || o.relative_prominence > 1 || o.maximum_cells == 0 || o.maximum_cells > 1000000
        || o.graph_memory_budget == 0) {
        throw std::runtime_error("invalid spatial watershed limits");
    }
}

// Reserve headroom for allocation growth, the incidence index, sorting and
// portal scratch. This budget applies to graph processing, not scene storage.
bool fits_graph_budget(
    std::size_t cells, std::size_t links, std::uint64_t budget, unsigned bytes_per_link
) {
    constexpr std::uint64_t kBytesPerCell = 160;
    const auto cell_bytes = std::uint64_t(cells) * kBytesPerCell;

    return cell_bytes <= budget && links <= (budget - cell_bytes) / bytes_per_link
           && links <= std::numeric_limits<unsigned>::max() / 2;
}

constexpr unsigned kDigitBits = 16;
constexpr unsigned kDigitCount = 1u << kDigitBits;
constexpr unsigned kDigitMask = kDigitCount - 1;

// The sort key of `clearance`, widest first.
std::uint32_t clearance_key(float clearance) {
    // Nonnegative IEEE floats sort by their bits. Reverse that order and
    // treat both signs of zero as equal, as in the floating-point comparison.
    return ~(clearance == 0 ? 0u : std::bit_cast<std::uint32_t>(clearance));
}

// Turns each of the digit counts into start offsets.
void counts_to_offsets(std::vector<unsigned>& low, std::vector<unsigned>& high) {
    // Turn both counts into start offsets.
    for (auto* offsets : {&low, &high}) {
        unsigned next = 0;

        // Each bucket.
        for (auto& count : *offsets) {
            const unsigned start = next;

            next += count;
            count = start;
        }
    }
}

// Orders the field's links by clearance, widest first, with a two-digit radix sort.
std::vector<unsigned> order_links_by_clearance(const SpatialWatershed& field) {
    const auto key = clearance_key;
    std::vector<unsigned> low(kDigitCount);
    std::vector<unsigned> high(kDigitCount);
    const auto link_count = field.link_count();

    // Count each link's clearance key.
    for (unsigned link = 0; link < link_count; ++link) {
        const float clearance = field.clearance(link);

        // A clearance must be finite and not negative.
        if (!std::isfinite(clearance) || clearance < 0) {
            throw std::runtime_error("invalid spatial aperture");
        }

        const auto bits = key(clearance);

        ++low[bits & kDigitMask];
        ++high[bits >> kDigitBits];
    }

    counts_to_offsets(low, high);

    // Scatter in the original source-cell/incident order to preserve equal-key ties.
    std::vector<unsigned> by_low(link_count);
    std::vector<unsigned> sorted(link_count);

    // Sort by the low digit first.
    for (unsigned cell = 0; cell < field.cells.size(); ++cell) {
        // Each link of the cell.
        for (auto link : field.incident_links(cell)) {
            const auto edge = field.link(link);

            // Each link once, from its first cell.
            if (edge.a == cell) {
                by_low[low[key(field.clearance(edge)) & kDigitMask]++] = link;
            }
        }
    }

    // Then by the high digit.
    for (auto link : by_low) {
        sorted[high[key(field.clearance(link)) >> kDigitBits]++] = link;
    }

    return sorted;
}
}  // namespace

void SpatialWatershed::prepare_link_storage(
    const SpatialWatershedSettings& options, std::size_t count
) {
    constexpr unsigned kInMemoryBytes = 48;
    constexpr unsigned kTiledBytes = 28;

    // Links that fit in memory stay there.
    if (!m_tiled_links
        && fits_graph_budget(cells.size(), count, options.graph_memory_budget, kInMemoryBytes)) {
        return;
    }

    // The packed link index, incidence, radix scratch and portal processing stay resident.
    const auto cache_bytes = m_tiled_links
                                 ? m_tiled_links->cache_capacity()
                                 : TiledSpatialLinks::cache_size(options.graph_memory_budget);

    // Tiled links must fit what is left after the cache.
    if (cache_bytes > options.graph_memory_budget
        || !fits_graph_budget(
            cells.size(), count, options.graph_memory_budget - cache_bytes, kTiledBytes
        )) {
        throw std::runtime_error("spatial watershed graph memory budget exceeded");
    }

    // Move the links into tiles once.
    if (!m_tiled_links) {
        auto tiled =
            std::make_unique<TiledSpatialLinks>(double(options.horizontal_step) * 32, cache_bytes);

        // Each link.
        for (const auto& edge : links) {
            // Its first cell must exist.
            if (edge.a >= cells.size()) {
                throw std::runtime_error("invalid spatial watershed link");
            }

            tiled->append(edge, cells[edge.a].position);
        }

        m_tiled_links = std::move(tiled);
        std::vector<SpatialLink>().swap(links);
    }
}

void SpatialWatershed::append_link(SpatialLink edge, const SpatialWatershedSettings& options) {
    prepare_link_storage(options, link_count() + 1);

    // Tiled storage checks the link.
    if (m_tiled_links) {
        // Its first cell must exist.
        if (edge.a >= cells.size()) {
            throw std::runtime_error("invalid spatial watershed link");
        }

        m_tiled_links->append(edge, cells[edge.a].position);
    } else {
        links.push_back(edge);
    }
}

void SpatialWatershed::index_links() {
    offsets.assign(cells.size() + 1, 0);
    const auto count = link_count();

    // Count each cell's links.
    for (unsigned i = 0; i < count; ++i) {
        const auto edge = link(i);

        // Both cells must exist and differ.
        if (edge.a >= cells.size() || edge.b >= cells.size() || edge.a == edge.b) {
            throw std::runtime_error("invalid spatial watershed link");
        }

        ++offsets[edge.a + 1];
        ++offsets[edge.b + 1];
    }

    std::partial_sum(offsets.begin(), offsets.end(), offsets.begin());
    incident.resize(offsets.back());
    auto cursor = offsets;

    // Then list them.
    for (unsigned i = 0; i < count; ++i) {
        const auto edge = link(i);

        incident[cursor[edge.a]++] = i;
        incident[cursor[edge.b]++] = i;
    }
}

namespace {
constexpr std::size_t kBatchSize = std::size_t{16} * 1024;

// Nearby links can share an exact midpoint. Bound cache memory independently of graph size.
constexpr unsigned kCacheBits = 12;

// A cached wall distance at a link midpoint.
struct MidpointClearance {
    std::array<std::uint32_t, 3> position{};  // Bits of the midpoint.
    float radius = -1;                        // Search radius.
    float distance = 0;                       // Distance found.
};

using MidpointCache = std::array<MidpointClearance, 1u << kCacheBits>;

// The ray bias and body size must be finite and positive.
void check_clearance_settings(const BakeSettings& settings) {
    // Every value must be in range.
    if (!std::isfinite(settings.ray_bias) || settings.ray_bias <= 0
        || !std::isfinite(settings.traversal.player_height) || settings.traversal.player_height <= 0
        || !std::isfinite(settings.traversal.player_radius)
        || settings.traversal.player_radius < 0) {
        throw std::runtime_error("invalid spatial watershed clearance settings");
    }
}

// Returns the floors reached from the anchored floors.
std::vector<bool> reached_floors(std::span<const EnvironmentFloorSample> floors) {
    std::vector<bool> reached(floors.size());
    std::queue<unsigned> roots;

    // Start from the anchored floors.
    for (unsigned i = 0; i < floors.size(); ++i) {
        // Only anchors.
        if (floors[i].anchor) {
            reached[i] = true;
            roots.push(i);
        }
    }

    // Flood through the floor graph.
    while (!roots.empty()) {
        const auto i = roots.front();

        roots.pop();

        // Each neighbour.
        for (auto j : floors[i].neighbours) {
            // A neighbour outside the list is an error.
            if (j >= floors.size()) {
                throw std::runtime_error("invalid spatial source edge");
            }

            // Visit each floor once.
            if (!reached[j]) {
                reached[j] = true;
                roots.push(j);
            }
        }
    }

    return reached;
}

// Builds the cells and links of a spatial watershed from floors.
struct WatershedBuilder {
    // Builds over `floors` against `scene`.
    WatershedBuilder(
        const Scene& scene,
        std::span<const EnvironmentFloorSample> floors,
        const BakeSettings& settings,
        const SpatialWatershedSettings& options
    )
        : scene(scene),
          floors(floors),
          settings(settings),
          options(options),
          margin(std::max(.05f, settings.ray_bias * 2)) {}

    // Turn each reached floor into a span.
    void add_spans(const std::vector<bool>& reached) {
        // Each floor.
        for (unsigned f = 0; f < floors.size(); ++f) {
            // Unreached floors are rejected.
            if (!reached[f]) {
                ++field.rejected_spans;
                continue;
            }

            add_span(f);
        }
    }

    // Make a pool when none was given and more than one thread is asked for.
    void prepare_queries(const BakeExecution& execution) {
        collision_execution = execution;

        // Only without a pool.
        if (!collision_execution.pool && collision_execution.threads != 1) {
            local_pool = std::make_unique<BakeThreadPool>(collision_execution.threads);
            collision_execution.pool = local_pool.get();
        }

        chunk_size = collision_execution.pool && collision_execution.pool->size() > 1
                             && execution.threads != 1
                         ? std::size_t{1024}
                         : kBatchSize;
        pending_cells.reserve(kBatchSize);
        midpoint_caches.resize(kBatchSize / chunk_size);
        pending_links.reserve(kBatchSize);
    }

    // Stack cells up each span.
    void stack_cells() {
        // Each span.
        for (unsigned s = 0; s < field.spans.size(); ++s) {
            auto& span = field.spans[s];
            const double layers = std::ceil(double(span.top - span.bottom) / options.vertical_step);

            // Layers are capped.
            if (!std::isfinite(layers) || layers > options.maximum_cells) {
                throw std::runtime_error("spatial watershed column budget exceeded");
            }

            const unsigned count = std::max(1u, unsigned(layers));

            // Resolve queued samples before testing a column that might exceed the cell budget.
            if (count > options.maximum_cells - field.cells.size() - pending_cells.size()) {
                publish_cells();
            }

            // Cells are capped.
            if (count > options.maximum_cells - field.cells.size()) {
                throw std::runtime_error("spatial watershed cell budget exceeded");
            }

            // One cell per layer.
            for (unsigned z = 0; z < count; ++z) {
                const auto p = span.point(
                    span.bottom + (span.top - span.bottom) * (float(z) + .5f) / float(count)
                );
                pending_cells.push_back({p, 0, s});

                // Publish full batches.
                if (pending_cells.size() == kBatchSize) {
                    publish_cells();
                }
            }
        }
    }

    // Works out the clearance of the pending cells and keeps those wide enough.
    void publish_cells() {
        query_batch(pending_cells.size(), [&](std::size_t, std::size_t start, std::size_t end) {
            // Work out each pending cell.
            for (auto i = start; i < end; ++i) {
                auto& cell = pending_cells[i];
                // The field never uses distances beyond its configured clearance cap.
                cell.lateral_clearance = room_wall_distance(
                                             scene,
                                             cell.position,
                                             std::min(32.f, options.maximum_clearance),
                                             field.spans[cell.span].up
                )
                                             .distance;
            }
        });

        // Keep each finished cell.
        for (const auto& cell : pending_cells) {
            // Regions describe usable interior space, not thin slivers at walls.
            if (cell.lateral_clearance + .001f >= settings.traversal.player_radius) {
                field.spans[cell.span].cells.push_back(unsigned(field.cells.size()));
                field.cells.push_back(cell);
            }
        }

        pending_cells.clear();
    }

    // Link each span's cells upward.
    void link_layers() {
        // Each span.
        for (const auto& span : field.spans) {
            // Each pair of layers.
            for (unsigned i = 1; i < span.cells.size(); ++i) {
                const auto a = span.cells[i - 1];
                const auto b = span.cells[i];

                // Only cells one vertical step apart.
                if (distance(field.cells[a].position, field.cells[b].position)
                    <= options.vertical_step * 1.01f) {
                    queue_link(a, b, false);
                }
            }
        }

        publish_links(false);
    }

    // Link each span to its neighbouring columns.
    void link_columns() {
        // Each span.
        for (unsigned a = 0; a < field.spans.size(); ++a) {
            link_span(a);
        }

        publish_links(true);
    }

    const Scene& scene;                                               // Collision.
    std::span<const EnvironmentFloorSample> floors;                   // Source floors.
    const BakeSettings& settings;                                     // Ray bias and body size.
    const SpatialWatershedSettings& options;                          // Steps and limits.
    float margin;                                                     // Gap kept from surfaces.
    SpatialWatershed field;                                           // The result.
    std::unordered_map<Bin, std::vector<unsigned>, BinHash> columns;  // Spans of each column.
    BakeExecution collision_execution;                                // Query threads.
    std::unique_ptr<BakeThreadPool> local_pool;                       // A pool made here, if any.
    std::size_t chunk_size = kBatchSize;                              // Queries per task.
    std::vector<SpatialCell> pending_cells;                           // Cells awaiting clearance.
    std::vector<MidpointCache> midpoint_caches;                       // One per chunk.
    std::vector<SpatialLink> pending_links;                           // Links awaiting checks.

private:
    [[nodiscard]] Float3 up_at(Float3 p) const {
        return options.gravity_centre ? unit(add(p, mul(*options.gravity_centre, -1)))
                                      : Float3{0, 0, 1};
    }

    // The column of `p`.
    [[nodiscard]] Bin bin(Float3 p) const {
        Bin result{};

        // The column on each horizontal axis.
        const unsigned axes = options.gravity_centre ? 3 : 2;

        for (unsigned a = 0; a < axes; ++a) {
            const double v = std::floor(double(p[a]) / options.horizontal_step);

            // Columns are capped at ten million steps.
            if (!std::isfinite(v) || std::abs(v) > 10000000) {
                throw std::runtime_error("spatial watershed coordinate out of bounds");
            }

            result[a] = int(v);
        }

        return result;
    }

    // Adds floor `f` to its planar span or starts a new span.
    void add_span(unsigned f) {
        const auto& source = floors[f];
        const auto key = bin(source.position);

        if (!std::isfinite(source.position[2])) {
            throw std::runtime_error("invalid spatial floor");
        }

        SpatialSpan candidate;

        candidate.floor = source.position;
        candidate.underwater = source.underwater;
        candidate.up = up_at(candidate.floor);

        if (options.gravity_centre) {
            candidate.height_offset = dot(*options.gravity_centre, candidate.up);
        }

        if (!set_span_heights(candidate, source.water_height)) {
            ++field.rejected_spans;
            return;
        }

        const unsigned existing = options.gravity_centre ? ~0u : overlapping_span(key, candidate);

        if (existing != ~0u) {
            auto& span = field.spans[existing];

            span.bottom = std::min(span.bottom, candidate.bottom);
            span.top = std::max(span.top, candidate.top);
            span.floor[2] = std::min(span.floor[2], candidate.floor[2]);
            span.sources.push_back(f);
            return;
        }

        if (field.spans.size() >= options.maximum_cells) {
            throw std::runtime_error("spatial watershed span budget exceeded");
        }

        columns[key].push_back(unsigned(field.spans.size()));
        candidate.sources.push_back(f);
        field.spans.push_back(std::move(candidate));
    }

    // Sets the free interval above the floor if it is thick enough to use.
    bool set_span_heights(SpatialSpan& span, std::optional<float> water_height) const {
        const float floor = span.height(span.floor);

        span.bottom = floor + margin;
        const auto start = span.point(span.bottom);
        const auto roof = scene.trace(start, span.up, settings.ray_bias, options.maximum_height);

        span.top =
            floor
            + std::min(
                options.maximum_height, settings.traversal.player_height * options.air_height_scale
            );

        if (span.underwater) {
            if (!water_height || !std::isfinite(*water_height)) {
                return false;
            }

            span.top = std::min(*water_height - margin, span.floor[2] + options.maximum_height);
        }

        if (roof.hit.geomID != RTC_INVALID_GEOMETRY_ID) {
            span.ceiling = span.bottom + roof.ray.tfar;
            span.top = std::min(span.top, *span.ceiling - margin);
        }

        span.capped = !span.ceiling || span.top < *span.ceiling - margin;

        // Dry spans must leave enough clearance for the player.
        if (!span.underwater && span.ceiling
            && *span.ceiling - floor + margin < settings.traversal.player_height) {
            return false;
        }

        return !(span.top <= span.bottom + margin);
    }

    // Planar floors share a span only when their open intervals overlap at the same point.
    [[nodiscard]] unsigned overlapping_span(const Bin& key, const SpatialSpan& candidate) {
        for (auto s : columns[key]) {
            const auto& span = field.spans[s];

            if (span.underwater == candidate.underwater
                && std::hypot(
                       span.floor[0] - candidate.floor[0], span.floor[1] - candidate.floor[1]
                   ) < .001f
                && candidate.bottom <= span.top && candidate.top >= span.bottom) {
                return s;
            }
        }

        return ~0u;
    }

    // Runs `query` over `size` items in chunks.
    template <class Query>
    void query_batch(std::size_t size, const Query& query) {
        parallel_bake_indices(
            (size + chunk_size - 1) / chunk_size, collision_execution, [&](std::size_t chunk) {
                const auto start = chunk * chunk_size;
                query(chunk, start, std::min(size, start + chunk_size));
                scene.check_error();
            }
        );
    }

    // The wall distance at `midpoint` up to `radius`, through `cache`.
    float midpoint_clearance(MidpointCache& cache, Float3 midpoint, float radius) const {
        const auto key = std::bit_cast<std::array<std::uint32_t, 3>>(midpoint);

        const std::uint64_t hash = std::uint64_t(key[0]) * 0x9e3779b185ebca87ull
                                   + std::uint64_t(key[1]) * 0xc2b2ae3d27d4eb4full
                                   + std::uint64_t(key[2]) * 0x165667b19e3779f9ull;
        auto& entry = cache[hash >> (64 - kCacheBits)];

        // A wall hit gives the nearest distance at any radius. A miss only covers
        // searches up to the cached radius.
        if (entry.position == key && (radius <= entry.radius || entry.distance < entry.radius)) {
            return std::min(entry.distance, radius);
        }

        const float distance =
            room_wall_distance(scene, midpoint, radius, up_at(midpoint)).distance;

        entry = {key, radius, distance};

        return distance;
    }

    // Sets the aperture of `link`, or -1 when the player cannot pass.
    void check_link(MidpointCache& cache, SpatialLink& link, bool lateral) const {
        const auto& a = field.cells[link.a];
        const auto& b = field.cells[link.b];

        // A blocked segment cannot be linked. Avoid the more expensive cross-section query.
        if (!clear(scene, a.position, b.position, settings.ray_bias)) {
            link.aperture = -1;
            return;
        }

        // Lateral links take the tighter endpoint's clearance.
        if (lateral) {
            // The graph caps aperture at the tighter of the two usable endpoints.
            const auto midpoint = mul(add(a.position, b.position), .5f);
            const float radius = std::min(a.lateral_clearance, b.lateral_clearance);

            link.aperture = midpoint_clearance(cache, midpoint, radius);
        }

        // A gap narrower than the player drops the link.
        if (link.aperture + .001f < settings.traversal.player_radius) {
            link.aperture = -1;
        }
    }

    // Checks the pending links and keeps those that pass.
    void publish_links(bool lateral) {
        query_batch(
            pending_links.size(), [&](std::size_t chunk, std::size_t start, std::size_t end) {
                auto& cache = midpoint_caches[chunk];

                // Check each pending link.
                for (auto i = start; i < end; ++i) {
                    check_link(cache, pending_links[i], lateral);
                }
            }
        );

        // Retire in generation order. Equal-aperture links rely on stable graph ordering.
        for (const auto& link : pending_links) {
            // Keep the links that passed.
            if (link.aperture >= 0) {
                field.append_link(
                    {std::min(link.a, link.b), std::max(link.a, link.b), link.aperture}, options
                );
            }
        }

        pending_links.clear();
    }

    // Queues the link from cell `a` to cell `b`.
    void queue_link(unsigned a, unsigned b, bool lateral) {
        pending_links.push_back({a, b, INFINITY});

        // Publish full batches.
        if (pending_links.size() == kBatchSize) {
            publish_links(lateral);
        }
    }

    // Links span `a` to the spans of its own and neighbouring columns.
    void link_span(unsigned a) {
        const auto& span = field.spans[a];
        const auto key = bin(span.floor);

        // Radial neighbours may straddle bins on any world axis.
        const int reach = options.gravity_centre ? 2 : 1;
        const int depth = options.gravity_centre ? reach : 0;
        const int width = 2 * reach + 1;

        for (int k = 0; k < width * width; ++k) {
            const int x = k / width - reach;
            const int y = k % width - reach;

            for (int z = -depth; z <= depth; ++z) {
                link_column(a, span, {key[0] + x, key[1] + y, key[2] + z});
            }
        }
    }

    void link_column(unsigned a, const SpatialSpan& span, const Bin& key) {
        const auto found = columns.find(key);

        if (found == columns.end()) {
            return;
        }

        for (auto b : found->second) {
            const auto& other = field.spans[b];

            if (b <= a || span.underwater != other.underwater
                || std::max(span.bottom, other.bottom) >= std::min(span.top, other.top)) {
                continue;
            }

            const auto gap =
                options.gravity_centre
                    ? distance(span.floor, other.floor)
                    : std::hypot(span.floor[0] - other.floor[0], span.floor[1] - other.floor[1]);

            if (gap <= options.horizontal_step * 1.415f) {
                link_cells(span, other);
            }
        }
    }

    // Both spans are ordered by height, so the window only moves up. Compare differences rather
    // than rounded height bounds to retain the same inclusive threshold and visit order as the full
    // scan.
    void link_cells(const SpatialSpan& span, const SpatialSpan& other) {
        auto first = other.cells.begin();
        auto last = first;

        // Link each cell to the other span's cells near its height.
        for (auto i : span.cells) {
            const float height = span.height(field.cells[i].position);

            // Skip cells more than a step below.
            while (first != other.cells.end()
                   && other.height(field.cells[*first].position) - height
                          < -options.vertical_step) {
                ++first;
            }

            last = std::max(last, first);

            // Stop past cells more than a step above.
            while (last != other.cells.end()
                   && other.height(field.cells[*last].position) - height <= options.vertical_step) {
                ++last;
            }

            // Queue a link to each.
            for (auto cell = first; cell != last; ++cell) {
                queue_link(i, *cell, true);
            }
        }
    }
};
}  // namespace

SpatialWatershed build_spatial_watershed(
    const Scene& scene,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    const SpatialWatershedSettings& options,
    const BakeExecution& execution
) {
    const profiling::Zone timing("Build spatial watershed");

    validate(options);

    check_clearance_settings(settings);

    WatershedBuilder builder(scene, floors, settings, options);

    {
        const profiling::Zone phase("Collect watershed spans and cells");
        builder.add_spans(reached_floors(floors));
        scene.check_error();
        builder.prepare_queries(execution);
        builder.stack_cells();
        builder.publish_cells();
    }
    {
        const profiling::Zone phase("Link watershed cells");
        builder.field.prepare_link_storage(options, 0);
        builder.link_layers();
        builder.link_columns();
    }

    auto field = std::move(builder.field);

    {
        const profiling::Zone phase("Segment watershed basins");
        segment_spatial_watershed(field, options);
    }

    // Refine with visibility when asked.
    if (options.refine_visibility) {
        const profiling::Zone phase("Refine watershed visibility");

        refine_spatial_visibility(scene, field, settings, options);
    }

    scene.check_error();

    return field;
}

SpatialWatershed build_spatial_watershed(
    const BakeScene& geometry,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    const SpatialWatershedSettings& options,
    const BakeExecution& execution
) {
    const Scene scene(geometry);

    return build_spatial_watershed(scene, floors, settings, options, execution);
}

namespace {
// A queued flood step.
struct Visit {
    float capacity, distance;
    unsigned node, basin;
};

// Orders visits widest, then nearest, then by basin and node.
struct VisitLess {
    // True when `a` comes after `b`.
    bool operator()(const Visit& a, const Visit& b) const {
        return std::tuple{a.capacity, -a.distance, ~a.basin, ~a.node}
               < std::tuple{b.capacity, -b.distance, ~b.basin, ~b.node};
    }
};

// The widest-path flood's queue and best visits.
struct FloodState {
    std::priority_queue<Visit, std::vector<Visit>, VisitLess> pending;  // Queued steps.
    std::vector<float> capacity;                                        // Widest path per cell.
    std::vector<float> length;                                          // Its length.

    // Sized for `n` cells, none reached.
    explicit FloodState(unsigned n) : capacity(n, -1), length(n, INFINITY) {}
};

// The XY spread of a basin's cells.

struct Footprint {
    unsigned count = 0;
    double x = 0, y = 0, xx = 0, xy = 0, yy = 0;

    void add(double px, double py) {
        ++count;
        const double dx = px - x;
        const double dy = py - y;

        x += dx / count;
        y += dy / count;
        xx += dx * (px - x);
        xy += dx * (py - y);
        yy += dy * (py - y);
    }

    [[nodiscard]] std::array<float, 2> axes() const {
        // No cells, no basins.
        if (!count) {
            return {};
        }

        const double delta = std::hypot(xx - yy, 2 * xy);

        // Equivalent uniform-rectangle lengths, independent of world yaw.
        return {
            float(std::sqrt(std::max(0., 6 * (xx + yy + delta) / count))),
            float(std::sqrt(std::max(0., 6 * (xx + yy - delta) / count)))
        };
    }
};

// Segments the cells into basins by widest-path flooding from prominent peaks.
struct Segmenter {
    // Starts with each cell alone.
    Segmenter(SpatialWatershed& field, const SpatialWatershedSettings& options)
        : field(field),
          options(options),
          n(unsigned(field.cells.size())),
          parent(n),
          peak(n),
          merge(n, ~0u),
          saddle(n) {
        std::iota(parent.begin(), parent.end(), 0u);
        std::iota(peak.begin(), peak.end(), 0u);
    }

    // Returns the root of `v`, pointing its path at it.
    unsigned root(unsigned v) {
        unsigned r = v;

        // Find the root.
        while (parent[r] != r) {
            r = parent[r];
        }

        // Then point the path at it.
        while (parent[v] != v) {
            const auto next = parent[v];

            parent[v] = r;
            v = next;
        }

        return r;
    }

    // Filter edges by measured aperture. A doorway can be narrower than either endpoint in a
    // coarse heightfield; its actual saddle must not disappear.
    void merge_links() {
        const auto sorted = order_links_by_clearance(field);

        // Merge across each link, widest first.
        for (auto link : sorted) {
            const auto e = field.link(link);
            auto a = root(e.a);
            auto b = root(e.b);

            // Links inside one component are skipped.
            if (a == b) {
                continue;
            }

            auto p = peak[a];
            auto q = peak[b];

            // The component with the lower peak joins the other.
            if (field.cells[p].lateral_clearance < field.cells[q].lateral_clearance
                || (field.cells[p].lateral_clearance == field.cells[q].lateral_clearance
                    && p > q)) {
                std::swap(a, b);
                std::swap(p, q);
            }

            merge[q] = p;
            saddle[q] = field.clearance(e);
            parent[b] = a;
            peak[a] = p;
        }
    }

    // Number the components; roots and prominent peaks become seeds.
    void number_components() {
        field.raw_peaks = 0;
        std::map<unsigned, unsigned> components;

        // Number the components.
        for (unsigned i = 0; i < n; ++i) {
            const auto id = components.try_emplace(root(i), unsigned(components.size())).first;

            field.cells[i].component = id->second;
            const float prominence = field.cells[i].lateral_clearance - saddle[i];

            field.raw_peaks += merge[i] == ~0u || prominence > 1e-4f;

            // Roots and prominent peaks become seeds.
            if (merge[i] == ~0u || prominence > 1e-4f) {
                seeds.push_back(i);
            }
        }

        field.components = unsigned(components.size());
    }

    // Floods the basins of `sources`.
    void flood(std::span<const unsigned> sources) {
        field.basins.clear();
        FloodState state(n);

        // Start each seed's basin.
        for (unsigned s = 0; s < sources.size(); ++s) {
            seed_basin(state, s, sources[s]);
        }

        spread(state);
    }

    // Count each XY location once. More vertical bands or a taller analysis envelope must not
    // make a small feature look like a long corridor. Returns the support of `count` basins.
    [[nodiscard]] std::vector<Footprint> measure_support(std::size_t count) const {
        std::vector<Footprint> support(count);

        std::vector<std::tuple<unsigned, float, float>> footprint;

        footprint.reserve(n);

        // Record each cell's footprint.
        for (const auto& cell : field.cells) {
            footprint.emplace_back(cell.basin, cell.position[0], cell.position[1]);
        }

        std::sort(footprint.begin(), footprint.end());
        footprint.erase(std::unique(footprint.begin(), footprint.end()), footprint.end());

        // Each location.
        for (const auto& [basin, x, y] : footprint) {
            support[basin].add(x, y);
        }

        return support;
    }

    // Keeps the roots and salient peaks of `raw_seeds` as seeds, with their indices in
    // `retained`. Returns the salience of each raw seed.
    std::vector<float> prune_seeds(
        std::span<const unsigned> raw_seeds,
        const std::vector<Footprint>& support,
        std::vector<unsigned>& retained
    ) {
        seeds.clear();
        std::vector<float> salience(raw_seeds.size());

        // Measure each raw seed's salience.
        for (unsigned r = 0; r < raw_seeds.size(); ++r) {
            const auto i = raw_seeds[r];

            const auto [length, width] = support[r].axes();
            const float peak_clearance = field.cells[i].lateral_clearance;
            const float relative = (peak_clearance - saddle[i]) / std::max(peak_clearance, 1e-4f);
            // Require support beyond a full clearance diameter (and sample step)
            // before rewarding elongation. Compact bumps retain the old threshold.
            const float breadth = std::max({width, 2 * peak_clearance, options.horizontal_step});

            salience[r] = relative * std::max(1.f, length / breadth);

            // Roots and salient peaks stay seeds.
            if (merge[i] == ~0u || salience[r] > options.relative_prominence) {
                seeds.push_back(i);
                retained.push_back(r);
            }
        }

        return salience;
    }

    // Fill in each basin.
    void fill_basins(
        const std::vector<Footprint>& support,
        const std::vector<unsigned>& retained,
        const std::vector<float>& salience
    ) {
        // Each seed.
        for (unsigned b = 0; b < seeds.size(); ++b) {
            auto& basin = field.basins[b];
            const auto r = retained[b];

            const auto [length, width] = support[r].axes();
            basin.seed_cell = seeds[b];
            basin.watershed_parent = b;
            basin.watershed_peak_clearance = basin.peak_clearance;
            basin.support_length = length;
            basin.support_width = width;
            basin.relative_prominence =
                (basin.peak_clearance - saddle[seeds[b]]) / std::max(basin.peak_clearance, 1e-4f);
            basin.salience = salience[r];
        }
    }

    SpatialWatershed& field;                  // The cells.
    const SpatialWatershedSettings& options;  // Prominence.
    unsigned n;                               // Cells.
    std::vector<unsigned> parent;             // Union-find parent.
    std::vector<unsigned> peak;               // Peak of each component.
    std::vector<unsigned> merge;              // Peak each peak merged into.
    std::vector<float> saddle;                // Saddle of each merged peak.
    std::vector<unsigned> seeds;              // Basin seeds.

private:
    // Starts basin `s` at cell `i`, across its peak's plateau.
    void seed_basin(FloodState& state, unsigned s, unsigned i) {
        auto& capacity = state.capacity;
        auto& length = state.length;
        auto& pending = state.pending;
        std::vector<unsigned> plateau;

        capacity[i] = field.cells[i].lateral_clearance;
        length[i] = 0;
        field.cells[i].basin = s;
        SpatialBasin basin;

        basin.centre = field.cells[i].position;
        basin.peak_clearance = capacity[i];
        basin.component = field.cells[i].component;
        basin.underwater = field.spans[field.cells[i].span].underwater;
        basin.minimum = {INFINITY, INFINITY, INFINITY};
        basin.maximum = {-INFINITY, -INFINITY, -INFINITY};
        field.basins.push_back(basin);
        // A flat regional maximum is one source region, not one arbitrary
        // first-indexed cell. Start the distance tie-break at its entire extent.
        // Only peak-level edges qualify: a lower saddle must keep peaks separate.
        plateau = {i};

        // Spread over the peak's plateau.
        for (unsigned head = 0; head < plateau.size(); ++head) {
            const auto node = plateau[head];

            pending.push({capacity[node], 0, node, s});

            // Each link of the node.
            for (auto link : field.incident_links(node)) {
                const auto edge = field.link(link);
                const auto j = edge.other(node);

                // Visited cells and narrower links are skipped.
                if (capacity[j] >= 0 || field.clearance(edge) < basin.peak_clearance) {
                    continue;
                }

                capacity[j] = basin.peak_clearance;
                length[j] = 0;
                field.cells[j].basin = s;
                plateau.push_back(j);
            }
        }
    }

    // Widest-path flood, with geodesic ties, assigns flat plateaus spatially.
    void spread(FloodState& state) {
        auto& capacity = state.capacity;
        auto& length = state.length;
        auto& pending = state.pending;

        // Take the best step.
        while (!pending.empty()) {
            const auto v = pending.top();

            pending.pop();

            // Stale entries are skipped.
            if (v.capacity != capacity[v.node] || v.distance != length[v.node]
                || v.basin != field.cells[v.node].basin) {
                continue;
            }

            // Each link of the node.
            for (auto link : field.incident_links(v.node)) {
                const auto edge = field.link(link);
                const auto j = edge.other(v.node);
                const float c = std::min(v.capacity, field.clearance(edge));

                const float d =
                    v.distance + distance(field.cells[v.node].position, field.cells[j].position);

                // Keep a wider path, or a shorter one of the same width.
                if (c > capacity[j] || (c == capacity[j] && d < length[j])) {
                    capacity[j] = c;
                    length[j] = d;
                    field.cells[j].basin = v.basin;
                    pending.push({c, d, j, v.basin});
                }
            }
        }
    }
};
}  // namespace

void segment_spatial_watershed(SpatialWatershed& field, const SpatialWatershedSettings& options) {
    validate(options);
    const unsigned n = unsigned(field.cells.size());

    // Cells are capped.
    if (n > options.maximum_cells) {
        throw std::runtime_error("spatial watershed cell budget exceeded");
    }

    field.basins.clear();
    field.portals.clear();
    field.visibility_splits.clear();
    field.visibility_assessments.clear();
    field.prepare_link_storage(options, field.link_count());
    field.index_links();

    // Every cell must name a real span.
    for (const auto& cell : field.cells) {
        // A cell outside the spans is an error.
        if (cell.span >= field.spans.size()) {
            throw std::runtime_error("invalid spatial span");
        }
    }

    Segmenter segmenter(field, options);

    segmenter.merge_links();
    segmenter.number_components();

    // Measure the unsimplified catchments before pruning peaks. A shallow but
    // sustained corridor has more support than a compact surface bump.
    const auto raw_seeds = segmenter.seeds;

    segmenter.flood(raw_seeds);
    const auto support = segmenter.measure_support(raw_seeds.size());
    std::vector<unsigned> retained;
    const auto salience = segmenter.prune_seeds(raw_seeds, support, retained);

    segmenter.flood(segmenter.seeds);
    segmenter.fill_basins(support, retained, salience);

    rebuild_spatial_basins(field);
}

namespace {
// A link between two basins.
struct Crossing {
    unsigned a, b;    // Cells, the lower basin first.
    float clearance;  // Its aperture.
};

// Reset each basin.
void reset_basins(SpatialWatershed& field) {
    // Each basin.
    for (auto& basin : field.basins) {
        basin.cells = 0;
        basin.peak_clearance = -1;
        basin.minimum = {INFINITY, INFINITY, INFINITY};
        basin.maximum = {-INFINITY, -INFINITY, -INFINITY};
    }
}

// Grows each basin's bounds and returns the sum of its cell positions.
std::vector<Float3> grow_basin_bounds(SpatialWatershed& field) {
    std::vector<Float3> means(field.basins.size());

    // Grow each basin's bounds.
    for (const auto& cell : field.cells) {
        auto& basin = field.basins[cell.basin];

        ++basin.cells;
        means[cell.basin] = add(means[cell.basin], cell.position);

        // Per axis.
        for (unsigned a = 0; a < 3; ++a) {
            basin.minimum[a] = std::min(basin.minimum[a], cell.position[a]);
            basin.maximum[a] = std::max(basin.maximum[a], cell.position[a]);
        }
    }

    return means;
}

// A representative doorway stays on a real clear connection, and a basin centre stays on a
// deepest-interior cell near its clearance plateau centre.
void centre_basins(SpatialWatershed& field, std::vector<Float3>& means) {
    // Average each basin's positions.
    for (unsigned i = 0; i < means.size(); ++i) {
        means[i] = mul(means[i], 1.f / float(field.basins[i].cells));
    }

    std::vector<float> closest(means.size(), INFINITY);

    // Find each basin's centre among its widest cells.
    for (const auto& cell : field.cells) {
        auto& basin = field.basins[cell.basin];

        // Narrower cells are skipped.
        if (cell.lateral_clearance + 1e-4f < basin.peak_clearance) {
            continue;
        }

        const float d = distance(cell.position, means[cell.basin]);

        // Keep the closest.
        if (d < closest[cell.basin]) {
            closest[cell.basin] = d;
            basin.centre = cell.position;
        }
    }
}

// Groups the links between basins into portals.
struct PortalBuilder {
    SpatialWatershed& field;                      // The cells.
    std::vector<Crossing> crossings;              // Links between basins.
    std::vector<std::vector<unsigned>> incident;  // Crossings at each cell.
    std::vector<unsigned> patch;                  // Portal of each crossing.
    std::vector<unsigned> queue;                  // Crossings of the portal being grown.

    // Gathers the crossings and the peaks of the basins of `field`.
    explicit PortalBuilder(SpatialWatershed& field) : field(field), incident(field.cells.size()) {
        const auto n = unsigned(field.cells.size());

        // Gather each cell's basin.
        for (unsigned i = 0; i < n; ++i) {
            const auto& cell = field.cells[i];
            auto& basin = field.basins[cell.basin];

            // Track the basin's peak.
            if (cell.lateral_clearance > basin.peak_clearance) {
                basin.peak_clearance = cell.lateral_clearance;
                basin.seed_cell = i;
            }

            // Each link of the cell.
            for (auto link : field.incident_links(i)) {
                const auto connection = field.link(link);

                // Only links that leave the basin, counted once.
                if (connection.a != i || cell.basin == field.cells[connection.b].basin) {
                    continue;
                }

                Crossing crossing{i, connection.b, field.clearance(link)};

                // Order the crossing by basin.
                if (cell.basin > field.cells[crossing.b].basin) {
                    std::swap(crossing.a, crossing.b);
                }

                incident[crossing.a].push_back(unsigned(crossings.size()));
                crossings.push_back(crossing);
            }
        }

        patch.assign(crossings.size(), ~0u);
    }

    // Group the crossings into portals.
    void group() {
        // Each crossing.
        for (unsigned seed = 0; seed < crossings.size(); ++seed) {
            // Crossings already grouped are skipped.
            if (patch[seed] != ~0u) {
                continue;
            }

            field.portals.push_back(build_portal(seed));
        }
    }

private:
    // Grows the portal of crossing `seed`.
    SpatialPortal build_portal(unsigned seed) {
        const auto id = unsigned(field.portals.size());
        const auto& first = crossings[seed];
        SpatialPortal portal;

        portal.a = field.cells[first.a].basin;
        portal.b = field.cells[first.b].basin;
        queue = {seed};
        patch[seed] = id;
        Float3 mean{};

        // Flood through the crossings.
        for (unsigned head = 0; head < queue.size(); ++head) {
            const auto& e = crossings[queue[head]];

            portal.crossings.emplace_back(e.a, e.b);
            mean = add(mean, mul(add(field.cells[e.a].position, field.cells[e.b].position), .5f));
            portal.saddle_clearance = std::max(portal.saddle_clearance, e.clearance);
            visit_crossings(e, e.a, portal, id);

            // Each neighbour of the crossing's first cell.
            for (const auto node : field.neighbours(e.a)) {
                // Visit those in the first basin.
                if (field.cells[node].basin == portal.a) {
                    visit_crossings(e, node, portal, id);
                }
            }
        }

        portal.connections = unsigned(queue.size());
        mean = mul(mean, 1.f / float(portal.connections));
        portal.centre = portal_centre(portal, mean);

        return portal;
    }

    // Adds each ungrouped crossing at `node` into `portal`'s basin, landing on or beside the far
    // cell of `e`, to portal `id`.
    void visit_crossings(
        const Crossing& e, unsigned node, const SpatialPortal& portal, unsigned id
    ) {
        // Each crossing at the node.
        for (const auto next : incident[node]) {
            const auto& f = crossings[next];

            // Only ungrouped crossings into the same basin.
            if (patch[next] != ~0u || field.cells[f.b].basin != portal.b) {
                continue;
            }

            const auto neighbours = field.neighbours(e.b);

            // Crossings into the same cell or a neighbour join the portal.
            if (f.b == e.b
                || std::find(neighbours.begin(), neighbours.end(), f.b) != neighbours.end()) {
                patch[next] = id;
                queue.push_back(next);
            }
        }
    }

    // Find the portal's centre among its widest crossings, nearest `mean`.
    [[nodiscard]] Float3 portal_centre(const SpatialPortal& portal, Float3 mean) const {
        Float3 centre = portal.centre;

        float closest = INFINITY;

        // Find the portal's centre among its widest crossings.
        for (const auto index : queue) {
            const auto& e = crossings[index];

            // Narrower crossings are skipped.
            if (e.clearance + 1e-4f < portal.saddle_clearance) {
                continue;
            }

            const auto point = mul(add(field.cells[e.a].position, field.cells[e.b].position), .5f);
            const float d = distance(point, mean);

            // Keep the closest.
            if (d < closest) {
                closest = d;
                centre = point;
            }
        }

        return centre;
    }
};
}  // namespace

void rebuild_spatial_basins(SpatialWatershed& field) {
    field.portals.clear();

    reset_basins(field);

    PortalBuilder portals(field);
    auto means = grow_basin_bounds(field);

    // A basin pair can meet at several separate doors. Group crossing edges
    // only when their endpoints touch through the local graph on BOTH sides.
    // This uses collision-checked topology, never a world-distance weld.
    portals.group();
    centre_basins(field, means);
}
}  // namespace openrac::lighting::bake_detail
