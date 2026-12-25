// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#include <algorithm>
#include <bit>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>

#include "polaris/enhanced/lighting/bake_lz4.h"
#include "polaris/enhanced/lighting/probe_bricks.h"
#include "polaris/enhanced/lighting/probe_depth.h"
#include "tests/check.h"

using namespace openrac::lighting;

namespace {
void test_candidate_atlas_locality() {
    std::vector<BrickProbe> probes;

    for (unsigned i = 0; i < 4; ++i) {
        probes.push_back({{2, 2, 2}, 2, 16 + 4 * i});
        probes.push_back({{40, 2, 2}, 2, 17 + 4 * i});
    }

    probes.front().authored = true;
    probes.push_back({{80, 2, 2}, 2, 0x80000000u});
    ProbeBrickStats stats;
    const auto lookup = build_probe_bricks(probes, 0, stats, true);
    const auto destinations = lookup.coherent_atlas_tiles(16, 80, 16);

    CHECK(destinations.size() == 80);
    CHECK(destinations == lookup.coherent_atlas_tiles(16, 80, 16));

    for (unsigned tile = 0; tile < 16; ++tile) {
        CHECK(destinations[tile] == tile);
    }

    const auto group = [](unsigned tile) {
        return tile / 64 * 4 + tile % 16 / 4;
    };

    for (unsigned i = 0; i < 4; ++i) {
        CHECK(group(destinations[16 + 4 * i]) == group(destinations[16]));
        CHECK(group(destinations[17 + 4 * i]) == group(destinations[17]));
    }

    auto sorted = destinations;

    std::ranges::sort(sorted);

    for (unsigned tile = 0; tile < sorted.size(); ++tile) {
        CHECK(sorted[tile] == tile);
    }

    // Remapping the packed GPU lookup keeps authored and sparse source flags.
    const std::vector<std::array<float, 4>> ranges(probes.size());
    const auto gpu = lookup.gpu_lookup(ranges, destinations);

    for (unsigned id = 0; id < probes.size(); ++id) {
        const auto& probe = probes[id];
        const auto source = gpu.words[gpu.words[15] + 8 * id + 7];

        CHECK((source & 0x3FFFFFFFu) == destinations[probe.atlas_tile()]);
        CHECK(
            (source & 0xC0000000u)
            == ((probe.tile & 0x80000000u) | (probe.authored ? 0x40000000u : 0u))
        );
    }
}

void test_candidate_limit_prefers_strong_weights() {
    std::vector<BrickProbe> probes;

    for (unsigned i = 0; i < 96; ++i) {
        probes.push_back({{1.9f, 1.9f, 1.9f}, .25f, i});
    }

    for (unsigned i = 96; i < 128; ++i) {
        probes.push_back({{2, 2, 2}, 8.f, i});
    }

    ProbeBrickStats stats;
    const auto lookup = build_probe_bricks(probes, 0, stats, true);
    const auto candidates = lookup.candidates({2, 2, 2});

    CHECK(candidates.size() == kMaxBrickCandidates);
    CHECK(std::ranges::all_of(candidates, [](auto id) { return id >= 96; }));
    CHECK(stats.capped_cells > 0 && stats.uncapped_max == 128);
    CHECK(stats.bricks_by_size[3] > 0);
    CHECK(stats.candidate_histogram.size() <= kMaxExpandedBrickCandidates + 1);

    // Repacking must retain selected tile IDs even when many fine leaves share lists.
    for (auto& probe : probes) {
        probe.tile = 127 - probe.tile;
    }

    auto packed = build_probe_bricks(probes, 0, stats, true);

    const auto tiles_at = [](const ProbeBricks& bricks, Float3 point) {
        std::vector<std::uint32_t> tiles;

        for (auto id : bricks.candidates(point)) {
            tiles.push_back(bricks.probe(id).tile);
        }

        std::ranges::sort(tiles);
        return tiles;
    };
    const auto original = packed;

    packed.sort_by_tile();
    packed.validate(0, probes.size());

    for (unsigned id = 0; id < probes.size(); ++id) {
        CHECK(packed.probe(id).tile == id);
        CHECK(packed.probe(id).position == probes[127 - id].position);
    }

    for (float x = -8; x < 12; x += 1) {
        CHECK(tiles_at(packed, {x, 2, 2}) == tiles_at(original, {x, 2, 2}));
        CHECK(std::ranges::is_sorted(packed.candidates({x, 2, 2})));
    }

    for (auto& probe : probes) {
        probe.tile = 127 - probe.tile;
    }

    auto old = lookup;

    old.words[1] = 5;
    old.rebind_source(0);
    CHECK(old.upgrade());
    CHECK(old.words == lookup.words);

    // When nearby candidates are blocked, retain the strongest visible candidate for each witness.
    for (auto& probe : probes) {
        probe.position = {2, 2, 2};
        probe.radius = 8;
    }

    std::vector<BrickReceiver> receivers;

    for (unsigned i = 0; i < 32; ++i) {
        receivers.push_back({{1.5f + float(i) / 32.f, 2, 1}, {0, 0, 1}});
    }

    const BrickSelection selection{
        receivers, [](const BrickProbe& probe, const BrickReceiver& receiver) {
            return probe.tile == 96 + unsigned((receiver.position[0] - 1.5f) * 32);
        }
    };
    const auto visible = build_probe_bricks(probes, 0, stats, true, selection);

    CHECK(visible.candidates({2, 2, 1}) == candidates);
}

void test_expanded_bricks() {
    // All forty captures fit the expanded list, including one whose influence starts just
    // outside the cell. A distant crowded cell must retain blending around its own boundary.
    std::vector<BrickProbe> probes;

    for (unsigned i = 0; i < 39; ++i) {
        probes.push_back({{1, 1, 1}, 4, i});
    }

    probes.push_back({{2.3f, 1, 1}, .2f, 39});

    for (unsigned i = 40; i < 105; ++i) {
        probes.push_back({{21, 1, 1}, 5, i});
    }

    ProbeBrickStats stats;
    const auto lookup = build_probe_bricks(probes, 0, stats, true);
    bool blend = true;
    const auto direct = lookup.candidates({1.9f, 1, 1}, &blend);

    CHECK(!blend && direct.size() == 40);
    CHECK(std::ranges::find(direct, 39u) != direct.end());
    CHECK(lookup.candidates({21, 1, 1}, &blend).size() == kMaxBrickCandidates && blend);
    lookup.validate(0, 105);
}

void test_occlusion_pruning() {
    ProbeOcclusionBounds bounds;

    bounds.distances.fill(20);
    bounds.distances[3 * 7 + 3] = 1;
    bounds.nearest = 1;
    bounds.farthest = 20;
    CHECK(probe_box_occluded(bounds, {0, 0, 0}, {-.1f, -.1f, 3}, {.1f, .1f, 4}));
    CHECK(!probe_box_occluded(bounds, {0, 0, 0}, {-.1f, -.1f, -4}, {.1f, .1f, -3}));
    CHECK(!probe_box_occluded(bounds, {0, 0, 0}, {-1, -1, -1}, {1, 1, 1}));
    CHECK(!probe_box_occluded(bounds, {0, 0, 0}, {-.1f, -.1f, .5f}, {.1f, .1f, .9f}));
    CHECK(probe_box_occluded(bounds, {0, 0, 0}, {21, -1, -1}, {22, 1, 1}));
    const std::array probes{BrickProbe{{1, 1, 1}, 4, 0}, BrickProbe{{1, 1, 1}, 4, 1}};
    BrickSelection selection{};

    selection.occluded = [](const BrickProbe& probe, Float3, Float3) {
        return probe.tile == 1;
    };
    ProbeBrickStats stats;
    const auto lookup = build_probe_bricks(probes, 0, stats, true, selection);

    CHECK(stats.visibility_pruned_candidates > 0);
    bool incomplete = false;

    CHECK(lookup.candidates({1, 1, 1}, nullptr, &incomplete) == (std::vector<std::uint32_t>{0}));
    CHECK(incomplete);
    selection.occluded = [](const BrickProbe&, Float3, Float3) {
        return true;
    };
    const auto blocked = build_probe_bricks(probes, 0, stats, true, selection);

    CHECK(stats.visibility_pruned_candidates > 0);
    CHECK(blocked.candidates({1, 1, 1}, nullptr, &incomplete).empty());
    CHECK(incomplete);
    CHECK(blocked.spatial_coverage({1, 1, 1}) > 0);
    CHECK(blocked.spatial_coverage({1, 1, 1}) == lookup.spatial_coverage({1, 1, 1}));
    CHECK(blocked.spatial_coverage({100, 100, 100}) == 0);

    const std::array crossing{BrickProbe{{16, 0, 0}, 5, 0}};
    const auto coverage = build_probe_bricks(crossing, 0, stats, true);

    CHECK(
        std::abs(
            coverage.spatial_coverage({15.999f, 3, 0}) - coverage.spatial_coverage({16.001f, 3, 0})
        )
        < .001f
    );
}

void test_free_capture_sampling() {
    ProbeGrid grid;
    auto sparse = ProbeVolume::allocate(grid);
    auto captures = ProbeVolume::allocate(grid);

    for (auto* volume : {&sparse, &captures}) {
        for (auto& probe : volume->probes) {
            probe.valid = true;
        }

        std::ranges::fill(volume->distance_moments, Float2{128, 16'384});
    }

    std::ranges::fill(sparse.irradiance, Float3{1, 0, 0});
    std::ranges::fill(captures.irradiance, Float3{0, 1, 0});
    const std::array probes{BrickProbe{{4, 4, 4}, 3, std::uint32_t(sparse.atlas_capacity())}};
    ProbeBrickStats stats;
    const auto lookup = build_probe_bricks(probes, 0, stats, true);
    float weight = 0;

    const auto local =
        sample_free_probe_bricks(lookup, sparse, captures, {4, 4, 4}, {0, 0, 1}, 0, {}, weight);
    CHECK(local && local->irradiance[1] > .99f && local->irradiance[0] == 0 && weight == 1);
    CHECK(free_probe_support(lookup, sparse, captures, {4, 4, 4}, {0, 0, 1}, 0, {}) == weight);
    const auto fallback =
        sample_free_probe_bricks(lookup, sparse, captures, {10, 4, 4}, {0, 0, 1}, 0, {}, weight);
    CHECK(
        fallback && fallback->irradiance[0] > .99f && fallback->irradiance[1] == 0 && weight == 0
    );
    CHECK(free_probe_support(lookup, sparse, captures, {10, 4, 4}, {0, 0, 1}, 0, {}) == weight);
    // Interpolated coverage extends beyond the sphere, but cannot suppress sparse light there.
    CHECK(lookup.spatial_coverage({7.5f, 4, 4}) > 0);
    const auto fringe =
        sample_free_probe_bricks(lookup, sparse, captures, {7.5f, 4, 4}, {0, 0, 1}, 0, {}, weight);
    CHECK(fringe && fringe->irradiance[0] > .99f && fringe->irradiance[1] == 0 && weight == 0);
    const auto blend =
        sample_free_probe_bricks(lookup, sparse, captures, {6.5f, 4, 4}, {0, 0, 1}, 0, {}, weight);
    CHECK(
        blend && weight > 0 && weight < 1 && blend->irradiance[0] > 0 && blend->irradiance[1] > 0
    );
    CHECK(free_probe_support(lookup, sparse, captures, {6.5f, 4, 4}, {0, 0, 1}, 0, {}) == weight);
    BrickSelection selection{};

    selection.occluded = [](const BrickProbe&, Float3, Float3) {
        return true;
    };
    const auto blocked = build_probe_bricks(probes, 0, stats, true, selection);

    const auto black =
        sample_free_probe_bricks(blocked, sparse, captures, {4, 4, 4}, {0, 0, 1}, 0, {}, weight);
    CHECK(black && black->irradiance == Float3{} && weight == 1);
    CHECK(free_probe_support(blocked, sparse, captures, {4, 4, 4}, {0, 0, 1}, 0, {}) == weight);
    CHECK(!free_probe_support(lookup, sparse, captures, {100, 100, 100}, {0, 0, 1}, 0, {}));
}

void test_capped_brick_boundary_blend() {
    ProbeGrid grid;

    grid.dimensions = {4, 4, 4};
    auto sparse = ProbeVolume::allocate(grid);
    auto captures = ProbeVolume::allocate(grid);

    for (auto* volume : {&sparse, &captures}) {
        for (auto& probe : volume->probes) {
            probe.valid = true;
        }

        std::ranges::fill(volume->distance_moments, Float2{128, 16'384});
    }

    const auto offset = std::uint32_t(sparse.atlas_capacity());
    std::vector<BrickProbe> probes{{{4, 2, 3}, 8, offset}};
    std::vector<BrickReceiver> receivers;

    for (unsigned side = 0; side < 2; ++side) {
        for (unsigned i = 0; i < 32; ++i) {
            receivers.push_back({{(side ? 5.f : 2.75f) + float(i) / 64, 2, 1}, {0, 0, 1}});

            if (i) {
                probes.push_back(
                    {{float(side * 2 + 3), 2, 3}, 8, offset + std::uint32_t(probes.size())}
                );
            }
        }
    }

    for (unsigned i = 0; i < probes.size(); ++i) {
        const Float3 colour =
            i == 0 ? Float3{0, 1, 0} : (i < 32 ? Float3{1, 0, 0} : Float3{0, 0, 1});
        std::fill_n(
            captures.irradiance.begin() + i * grid.texels_per_probe(),
            grid.texels_per_probe(),
            colour
        );
    }

    const BrickSelection selection{
        receivers, [offset](const BrickProbe& probe, const BrickReceiver& receiver) {
            const unsigned side = receiver.position[0] >= 4 ? 1 : 0;
            const unsigned i = unsigned((receiver.position[0] - (side ? 5.f : 2.75f)) * 64);
            return probe.tile == offset + (i ? side * 31 + i : 0);
        }
    };
    ProbeBrickStats stats;
    const auto lookup = build_probe_bricks(probes, 0, stats, true, selection);

    CHECK(lookup.candidates({3, 2, 1}).size() == kMaxBrickCandidates);
    CHECK(lookup.candidates({5, 2, 1}).size() == kMaxBrickCandidates);
    float weight = 0;

    const auto left = sample_free_probe_bricks(
        lookup, sparse, captures, {3.999f, 2, 1}, {0, 0, 1}, 0, {}, weight
    );
    const auto right = sample_free_probe_bricks(
        lookup, sparse, captures, {4.001f, 2, 1}, {0, 0, 1}, 0, {}, weight
    );
    CHECK(left && right);
    CHECK(left->irradiance[0] > .05f && left->irradiance[2] > .05f);

    for (unsigned axis = 0; axis < 3; ++axis) {
        CHECK(std::abs(left->irradiance[axis] - right->irradiance[axis]) < .01f);
    }

    // An occluded shared probe must stay dark through the blend.
    std::fill_n(captures.distance_moments.begin(), grid.texels_per_probe(), Float2{.1f, .01f});
    const auto blocked =
        sample_free_probe_bricks(lookup, sparse, captures, {4, 2, 1}, {0, 0, 1}, 0, {}, weight);
    CHECK(blocked && blocked->irradiance[1] < .001f && blocked->irradiance[0] > .05f);
}

bool contributes(const BrickProbe& probe, Float3 receiver) {
    double d = 0;

    for (unsigned axis = 0; axis < 3; ++axis) {
        const double delta = double(probe.position[axis]) - receiver[axis];

        d += delta * delta;
    }

    return d < double(probe.radius) * probe.radius;
}

void compare(const ProbeBricks& bricks, std::span<const BrickProbe> probes, Float3 point) {
    auto candidates = bricks.candidates(point);

    CHECK(std::ranges::is_sorted(candidates));
    CHECK(std::ranges::adjacent_find(candidates) == candidates.end());
    std::erase_if(candidates, [&](auto id) { return !contributes(probes[id], point); });
    std::vector<std::uint32_t> brute;

    for (std::uint32_t id = 0; id < probes.size(); ++id) {
        if (contributes(probes[id], point)) {
            brute.push_back(id);
        }
    }

    CHECK(candidates == brute);
}

// A valid version-2 lookup close to its former 64 MiB limit, with every coarse region occupied.
// The mixed regions use identical two-unit cell lists to isolate the cost of the coarse index.
void test_large_legacy_conversion() {
    constexpr std::uint32_t header = 24;
    constexpr std::uint32_t coarse_count = 1'000'000;
    constexpr std::uint32_t legacy_words = 64 * 1024 * 1024 / sizeof(std::uint32_t);
    constexpr std::uint32_t mixed_count = (legacy_words - header - coarse_count - 16) / 256;
    ProbeBricks legacy;
    auto& words = legacy.words;

    words.resize(header + coarse_count, 1);
    std::fill_n(words.begin(), header, 0);
    words[0] = 0x4B424749;
    words[1] = 2;
    words[7] = 3;
    words[8] = words[9] = words[10] = 100;
    words[11] = header;
    words[12] = static_cast<std::uint32_t>(words.size());
    words.resize(words.size() + mixed_count * 256, 0x00010001);

    for (std::uint32_t brick = 0; brick < mixed_count; ++brick) {
        words[header + brick] = 0x80000000u | (brick * 512);
        words[words[12] + brick * 256] = 0x00010000;
    }

    words[13] = static_cast<std::uint32_t>(words.size());
    words.insert(words.end(), {0, 0, 0, 1});
    words[14] = static_cast<std::uint32_t>(words.size());
    words.push_back(0);
    words.resize((words.size() + 3) & ~std::size_t(3));
    words[15] = static_cast<std::uint32_t>(words.size());
    words[16] = 1;
    words[17] = 2;
    words[18] = 1;
    words.insert(words.end(), {0, 0, 0, std::bit_cast<std::uint32_t>(2.f), 0});
    words.resize((words.size() + 3) & ~std::size_t(3));
    legacy.rebind_source(73);
    legacy.validate(73, 1);
    CHECK(words.size() <= legacy_words);
    CHECK(legacy.upgrade());
    legacy.validate(73, 1);
    CHECK(legacy.words.size() < 1000);
    CHECK(legacy.candidates({0, 0, 0}) == std::vector<std::uint32_t>{0});
    CHECK(legacy.candidates({2, 0, 0}) == std::vector<std::uint32_t>{0});
    CHECK(legacy.candidates({1598, 1598, 1598}).empty());
    CHECK(!legacy.upgrade());
}
}  // namespace

int main() {
    {
        std::vector<BrickProbe> probes;

        for (unsigned i = 0; i < 64; ++i) {
            probes.push_back({{2, 2, 2}, 4, i});
        }

        const std::array witnesses{BrickReceiver{{2, 2, 1}, {0, 0, 1}}};
        BrickSelection selection{witnesses, [](const BrickProbe&, const BrickReceiver&) {
                                     return true;
                                 }};
        selection.lighting = [](const BrickProbe&, const BrickReceiver&) {
            return BrickLightingContribution{{1, 2, 3}, 1, 1};
        };
        ProbeBrickStats stats;
        const auto lookup = build_probe_bricks(probes, 0, stats, true, selection);
        bool blend = false, incomplete = false;
        const auto candidates = lookup.candidates(witnesses[0].position, &blend, &incomplete);
        CHECK(stats.lighting_pruned_candidates > 0);
        CHECK(candidates.size() == 16);
        CHECK(std::ranges::find(candidates, 0u) != candidates.end());
        CHECK(blend);
        CHECK(incomplete);
        lookup.validate(0, probes.size());
    }
    test_candidate_limit_prefers_strong_weights();
    test_candidate_atlas_locality();
    test_expanded_bricks();
    test_occlusion_pruning();
    test_free_capture_sampling();
    test_capped_brick_boundary_blend();
    test_large_legacy_conversion();
    std::mt19937 random(7);
    std::uniform_real_distribution<float> position(-64.f, 64.f);
    std::uniform_real_distribution<float> radius(1.f, 9.f);
    std::vector<BrickProbe> probes{{{8.f, 8.f, 8.f}, 17.f, 0}};

    for (unsigned i = 1; i < 18; ++i) {
        probes.push_back({{-32.1f, -.25f, 15.99f + float(i) / 100}, 3.f, i});
    }

    for (unsigned i = 18; i < 156; ++i) {
        probes.push_back(
            {{position(random), position(random), position(random)}, radius(random), i}
        );
    }

    ProbeBrickStats stats;
    const auto bricks = build_probe_bricks(probes, 7, stats);

    bricks.validate(7, probes.size());
    CHECK(stats.bricks_by_size[0] > 0 && stats.bricks_by_size[2] > 0);
    CHECK(stats.overflow_cells);
    const auto broad = std::span(probes).first(1);
    const auto shared = build_probe_bricks(broad, 7, stats, true);

    shared.validate(7, broad.size());
    CHECK(stats.bricks_by_size[0] > 0);
    CHECK(shared.candidates({8, 8, 8}) == std::vector<std::uint32_t>{0});
    // Conservative lists can contain probes outside their exact radii.
    const Float3 outside{23, 23, 23};

    CHECK(!shared.candidates(outside).empty());
    compare(shared, broad, outside);
    compare(shared, broad, {16.01f, 8, 8});
    {
        const std::array<BrickProbe, 2> captures{
            {{{0, 0, 0}, 12, 120, true}, {{10, 0, 0}, 12, 0x8000007Au}}
        };
        auto remapped = build_probe_bricks(captures, 7, stats, true);
        remapped.validate(7, 123);
        CHECK(!remapped.relocate_atlas_tiles(121, 2, 4));
        CHECK(remapped.probe(0).tile == 120);
        CHECK(remapped.relocate_atlas_tiles(120, 3, 4));
        remapped.validate(7, 7);
        remapped.rebind_source(17);
        remapped.validate(17, 7);
        CHECK(remapped.probe(0).tile == 4);
        CHECK(remapped.probe(0).authored);
        CHECK(remapped.probe(1).tile == 0x80000006u);
        compare(remapped, captures, {4, 0, 0});
        const std::vector<std::array<float, 4>> ranges(
            remapped.probe_count(), {1.f, 2.f, 3.f, 4.f}
        );
        const auto gpu = remapped.gpu_lookup(ranges);

        for (unsigned id = 0; id < remapped.probe_count(); ++id) {
            const auto at = gpu.words[15] + 8 * id;
            const auto probe = remapped.probe(id);

            CHECK(gpu.words[at + 7] == (probe.tile | (probe.authored ? 0x40000000u : 0u)));

            for (unsigned channel = 0; channel < 3; ++channel) {
                CHECK(std::bit_cast<float>(gpu.words[at + 4 + channel]) == ranges[id][channel]);
            }
        }

        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto file = std::filesystem::temp_directory_path()
                          / ("openrac-bricks-" + std::to_string(stamp) + ".orpb");
        const std::vector<std::uint8_t> atlas(8192, 42);
        {
            std::ofstream out(file, std::ios::binary);
            write_probe_brick_asset(out, remapped, atlas);
            CHECK(out.good());
        }

        if (bake_lz4_available()) {
            CHECK(is_lz4_bake_asset(read_bake_asset(file, 1024 * 1024)));
        }

        const auto packaged = read_probe_brick_asset(file);
        std::filesystem::remove(file);
        CHECK(packaged.lookup.words == remapped.words);
        CHECK(packaged.captures == atlas);
    }

    for (unsigned i = 0; i < 2500; ++i) {
        const Float3 point{position(random), position(random), position(random)};

        compare(bricks, probes, point);
    }

    for (int edge = -64; edge <= 64; edge += 2) {
        for (float side : {-.0001f, 0.f, .0001f}) {
            compare(bricks, probes, {float(edge) + side, -.25f, 15.99f});
            compare(bricks, probes, {-32.1f, float(edge) + side, 15.99f});
            compare(bricks, probes, {-32.1f, -.25f, float(edge) + side});
        }
    }

    CHECK(bricks.candidates({400.f, 0.f, 0.f}).empty());
    // Two dense groups inside one 16-unit brick split into independent 8-unit leaves.
    std::vector<BrickProbe> medium;

    for (unsigned i = 0; i < 9; ++i) {
        medium.push_back({{2, 2, 2}, 1, i});
        medium.push_back({{10, 2, 2}, 1, i + 9});
    }

    const auto medium_bricks = build_probe_bricks(medium, 11, stats);

    CHECK(stats.bricks_by_size[1] == 2 && stats.bricks_by_size[2] == 0);
    compare(medium_bricks, medium, {2, 2, 2});
    compare(medium_bricks, medium, {10, 2, 2});
    CHECK(medium_bricks.candidates({6, 10, 2}).empty());
    // Two isolated regions should cost much less than a densely indexed world volume.
    const std::array<BrickProbe, 2> isolated{{{{0, 0, 0}, 2, 0}, {{1000, 1000, 1000}, 2, 1}}};
    const auto sparse_hash = build_probe_bricks(isolated, 9, stats);

    CHECK(sparse_hash.words.size() < 10'000);
    CHECK(sparse_hash.candidates({0, 0, 0}) == std::vector<std::uint32_t>{0});
    CHECK(sparse_hash.candidates({500, 500, 500}).empty());
    CHECK(sparse_hash.candidates({1000, 1000, 1000}) == std::vector<std::uint32_t>{1});
    const std::array<BrickProbe, 2> distant{{{{0, 0, 0}, 2, 0}, {{6000, 6000, 6000}, 2, 1}}};
    const auto large_world = build_probe_bricks(distant, 10, stats);

    large_world.validate(10, distant.size());
    CHECK(large_world.candidates({0, 0, 0}) == std::vector<std::uint32_t>{0});
    CHECK(large_world.candidates({6000, 6000, 6000}) == std::vector<std::uint32_t>{1});
    CHECK(large_world.candidates({3000, 3000, 3000}).empty());
    std::array<BrickProbe, 1> moved{{{{-.1f, -.1f, -.1f}, 1.f, 0}}};
    const Float3 witness{.8f, -.1f, -.1f};
    const auto original = build_probe_bricks(moved, 8, stats);

    CHECK(contributes(original.probe(0), witness));
    moved[0].position[0] -= .2f;
    const auto off_grid = build_probe_bricks(moved, 8, stats);

    CHECK(!contributes(off_grid.probe(0), witness));
    compare(off_grid, moved, witness);
    auto malformed = bricks;

    malformed.words[15] = 1;
    bool rejected = false;

    try {
        malformed.validate(7, probes.size());
    } catch (const std::runtime_error&) {
        rejected = true;
    }

    CHECK(rejected);

    return openrac::test::result();
}
