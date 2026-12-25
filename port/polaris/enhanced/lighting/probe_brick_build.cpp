// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Offline placement, candidate selection and spatial coverage for probe bricks.
#include <algorithm>
#include <bit>
#include <climits>
#include <limits>
#include <map>
#include <numeric>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "common/profiler.h"
#include "polaris/enhanced/lighting/probe_brick_layout.h"

namespace openrac::lighting {
using namespace brick_detail;

namespace {
// These tables are only queried by key. Their iteration order never affects the bake.
struct CellHash {
    std::size_t operator()(const Cell& cell) const noexcept {
        std::uint64_t hash = 14695981039346656037ull;

        for (int coordinate : cell) {
            hash = (hash ^ static_cast<Word>(coordinate)) * 1099511628211ull;
        }

        return static_cast<std::size_t>(hash);
    }
};

struct CandidateListHash {
    std::size_t operator()(const std::pair<std::vector<Word>, bool>& list) const noexcept {
        std::uint64_t hash = 14695981039346656037ull ^ std::uint64_t(list.second);

        for (Word id : list.first) {
            hash = (hash ^ id) * 1099511628211ull;
        }

        return static_cast<std::size_t>(hash);
    }
};
}  // namespace

namespace brick_detail {
bool overlaps_cell(const BrickProbe& probe, Cell cell, float size) {
    double distance = 0;

    for (unsigned axis = 0; axis < 3; ++axis) {
        const double lower = static_cast<double>(cell[axis]) * size;

        const double delta = std::max(
            {lower - kBlendApron - probe.position[axis],
             0.,
             probe.position[axis] - lower - size - kBlendApron}
        );
        distance += delta * delta;
    }

    const double radius = double(probe.radius) + .0001;

    return distance <= radius * radius;
}

ParentCandidates parent_candidates(
    std::span<const BrickProbe> probes, Cell origin, Cell dimensions
) {
    ParentCandidates roots;
    std::size_t assignments = 0;

    for (Word id = 0; id < probes.size(); ++id) {
        const auto& probe = probes[id];
        Cell first{}, last{};

        for (unsigned axis = 0; axis < 3; ++axis) {
            first[axis] =
                floor_cell(probe.position[axis] - probe.radius - kBlendApron - .0001f, 16);
            last[axis] = floor_cell(probe.position[axis] + probe.radius + kBlendApron + .0001f, 16);
        }

        for (int z = first[2]; z <= last[2]; ++z) {
            for (int y = first[1]; y <= last[1]; ++y) {
                for (int x = first[0]; x <= last[0]; ++x) {
                    if (overlaps_cell(probe, {x, y, z}, 16)) {
                        if (++assignments > 64 * 1024 * 1024) {
                            throw std::runtime_error(
                                "variable brick candidates exceed bake budget"
                            );
                        }

                        roots[Word(
                                  flatten({x - origin[0], y - origin[1], z - origin[2]}, dimensions)
                              )]
                            .push_back(id);
                    }
                }
            }
        }
    }

    return roots;
}

Cell parent_cell(Word key, Cell origin, Cell dimensions) {
    return {
        origin[0] + int(key % dimensions[0]),
        origin[1] + int(key / dimensions[0] % dimensions[1]),
        origin[2] + int(key / dimensions[0] / dimensions[1])
    };
}

// Sample a continuous, normal-independent coverage field on a four-unit world lattice.
// Shared parent faces use identical samples. Identical tiles require no sample payload.
void append_coverage(
    std::vector<Word>& words,
    std::span<const BrickProbe> probes,
    const ParentCandidates& roots,
    Cell origin,
    Cell dimensions
) {
    const auto table = words.size();

    if (table + 1 + 2 * roots.size() + 3 > kMaxWords) {
        throw std::runtime_error("probe coverage field exceeds storage budget");
    }

    words.push_back(Word(roots.size()));
    words.resize(words.size() + 2 * roots.size());
    const auto data = words.size();
    std::size_t entry = table + 1;

    for (const auto& [key, candidates] : roots) {
        const auto cell = parent_cell(key, origin, dimensions);
        std::array<Word, kCoverageWords> tile{};
        Word minimum = 255, maximum = 0;

        for (unsigned z = 0; z < kCoverageSide; ++z) {
            for (unsigned y = 0; y < kCoverageSide; ++y) {
                std::array<Word, kCoverageSide> row{};

                for (unsigned x = 0; x < kCoverageSide; ++x) {
                    const Float3 point{
                        float(cell[0] * 16 + int(x) * 4),
                        float(cell[1] * 16 + int(y) * 4),
                        float(cell[2] * 16 + int(z) * 4)
                    };
                    float radial = 0;

                    for (Word id : candidates) {
                        const auto& probe = probes[id];
                        float distance_squared = 0;

                        for (unsigned axis = 0; axis < 3; ++axis) {
                            const float delta = point[axis] - probe.position[axis];

                            distance_squared += delta * delta;
                        }

                        radial = std::max(radial, 1 - std::sqrt(distance_squared) / probe.radius);

                        if (radial >= 1.f / 3) {
                            break;
                        }
                    }

                    row[x] = Word(std::round(std::clamp(3 * radial, 0.f, 1.f) * 255));
                    minimum = std::min(minimum, row[x]);
                    maximum = std::max(maximum, row[x]);
                }

                const auto at = 2 * (z * kCoverageSide + y);

                // Overlap the packed rows so each adjacent x pair needs one word.
                tile[at] = row[0] | (row[1] << 8) | (row[2] << 16) | (row[3] << 24);
                tile[at + 1] = row[2] | (row[3] << 8) | (row[4] << 16);
            }
        }

        words[entry++] = key;

        if (minimum == maximum) {
            words[entry++] = kUniformCoverage | minimum;
        } else {
            if (words.size() + tile.size() + 3 > kMaxWords) {
                throw std::runtime_error("probe coverage field exceeds storage budget");
            }

            words[entry++] = Word(words.size() - data);
            words.insert(words.end(), tile.begin(), tile.end());
        }
    }

    words.resize((words.size() + 3) & ~std::size_t(3));
}

}  // namespace brick_detail

std::vector<BrickProbe> import_brick_probes(
    const ProbeVolume& base,
    std::span<const ProbeVolume> regions,
    float radius_multiplier,
    std::size_t& duplicates
) {
    if (!std::isfinite(radius_multiplier) || radius_multiplier <= 0 || radius_multiplier > 4) {
        throw std::runtime_error("probe brick radius multiplier must be in (0, 4]");
    }

    std::vector<BrickProbe> result;
    std::vector<std::size_t> offsets{base.atlas_capacity()};

    for (const auto& region : regions) {
        offsets.push_back(offsets.back() + region.atlas_capacity());
    }

    if (offsets.back() >= kAuthoredSource) {
        throw std::runtime_error("probe brick atlas exceeds tile index limit");
    }

    std::map<Cell, std::size_t> occupied;

    const auto add = [&](const ProbeVolume& volume, std::size_t offset, bool coarse) {
        const auto& d = volume.grid.spacing;
        const float size = std::cbrt(d[0] * d[1] * d[2]);
        const float radius = std::clamp(size * radius_multiplier, .5f, coarse ? 20.f : 16.f);

        for (std::size_t i = 0; i < volume.probes.size(); ++i) {
            if (!volume.probes[i].valid) {
                continue;
            }

            const auto p = volume.position(i);
            const Cell key{floor_cell(p[0], .01f), floor_cell(p[1], .01f), floor_cell(p[2], .01f)};
            const BrickProbe probe{p, radius, Word(offset + i) | (coarse ? kCoarseSource : 0)};

            const auto [found, inserted] = occupied.emplace(key, result.size());

            if (inserted) {
                result.push_back(probe);
            } else {
                ++duplicates;
                auto& previous = result[found->second];

                if ((previous.tile & kCoarseSource) || radius < previous.radius) {
                    previous = probe;
                }
            }
        }
    };
    add(base, 0, true);

    for (std::size_t i = 0; i < regions.size(); ++i) {
        add(regions[i], offsets[i], false);
    }

    return result;
}

ProbeBricks import_legacy_brick_lookup(
    const ProbeVolume& base, std::span<const ProbeVolume> regions
) {
    std::size_t duplicates = 0;
    const auto probes = import_brick_probes(base, regions, .95f, duplicates);

    if (probes.empty()) {
        return {};
    }

    ProbeBrickStats stats;

    return build_probe_bricks(probes, brick_source_fingerprint(base, regions), stats);
}

ProbeBricks build_probe_bricks(
    std::span<const BrickProbe> probes,
    std::uint64_t fingerprint,
    ProbeBrickStats& stats,
    bool free_placement,
    const BrickSelection& selection
) {
    const profiling::Zone timing("Build probe brick lookup");

    if (probes.empty() || probes.size() > 500'000) {
        throw std::runtime_error("unsupported probe brick count");
    }

    stats = {};
    Cell origin{INT_MAX, INT_MAX, INT_MAX};
    Cell upper{INT_MIN, INT_MIN, INT_MIN};

    for (const auto& probe : probes) {
        if (!std::isfinite(probe.radius) || probe.radius <= 0 || probe.radius > 64) {
            throw std::runtime_error("unsupported probe influence radius");
        }

        for (unsigned axis = 0; axis < 3; ++axis) {
            origin[axis] = std::min(
                origin[axis],
                floor_cell(probe.position[axis] - probe.radius - kBlendApron - .0001f, 16)
            );
            upper[axis] = std::max(
                upper[axis],
                floor_cell(probe.position[axis] + probe.radius + kBlendApron + .0001f, 16)
            );
        }
    }

    Cell dimensions{};

    for (unsigned axis = 0; axis < 3; ++axis) {
        dimensions[axis] = upper[axis] - origin[axis] + 1;
    }

    const auto root_count = std::uint64_t(dimensions[0]) * dimensions[1] * dimensions[2];

    if (root_count > std::numeric_limits<Word>::max() / kVariableKeys) {
        throw std::runtime_error("world bounds exceed variable brick key range");
    }

    const auto roots = parent_candidates(probes, origin, dimensions);
    std::unordered_map<Cell, std::vector<const BrickReceiver*>, CellHash> receiver_cells;

    if (selection.visible) {
        for (const auto& receiver : selection.receivers) {
            Cell cell{}, neighbour{};

            for (unsigned axis = 0; axis < 3; ++axis) {
                cell[axis] = floor_cell(receiver.position[axis], kCellSize);
                const float local = receiver.position[axis] - float(cell[axis]) * kCellSize;

                // Give adjoining fine cells the same near-boundary surface evidence, including
                // receivers whose normal/view bias can move their lookup across the boundary.
                if (local < .75f) {
                    neighbour[axis] = -1;
                } else if (local > kCellSize - .75f) {
                    neighbour[axis] = 1;
                }
            }

            receiver_cells[cell].push_back(&receiver);

            for (unsigned mask = 1; mask < 8; ++mask) {
                Cell adjacent = cell;
                bool valid = true;

                for (unsigned axis = 0; axis < 3; ++axis) {
                    if (mask & (1u << axis)) {
                        valid &= neighbour[axis] != 0;
                        adjacent[axis] += neighbour[axis];
                    }
                }

                if (valid) {
                    receiver_cells[adjacent].push_back(&receiver);
                }
            }
        }
    }

    std::vector<std::array<Word, 2>> entries;
    std::unordered_map<std::pair<std::vector<Word>, bool>, Word, CandidateListHash> interned;

    std::vector<Word> lists{0, 0}, ids;

    struct Leaf {
        Cell cell;
        unsigned level;
        Word code;
        bool clipped;
    };

    std::vector<Leaf> leaves;
    constexpr std::size_t target = 16;
    const bool narrow_probes = probes.size() <= 65'536;

    const auto intern_list = [&](const std::vector<Word>& selected, bool incomplete) {
        const auto [found, inserted] =
            interned.try_emplace(std::pair{selected, incomplete}, Word(lists.size() / 2));

        if (inserted) {
            lists.push_back(Word(ids.size()));
            lists.push_back(Word(selected.size()) | (incomplete ? kIncompleteList : 0u));
            ids.insert(ids.end(), selected.begin(), selected.end());
        }

        return found->second;
    };

    struct PlannedLeaf {
        Cell cell;
        unsigned level;
        std::size_t local_count;
        std::size_t visibility_pruned = 0;
        std::size_t lighting_pruned = 0;
        bool capped = false;
        std::vector<Word> selected{};
    };

    struct PlannedEntry {
        Word key;
        std::size_t first;
        bool subcells;
    };

    struct RootPlan {
        std::vector<PlannedEntry> entries;
        std::vector<PlannedLeaf> leaves;
    };

    const auto choose_leaf = [&](Cell cell, unsigned level, const std::vector<Word>& local) {
        PlannedLeaf plan{cell, level, local.size()};

        if (local.empty()) {
            return plan;
        }

        auto filtered = local;

        if (selection.occluded) {
            const float size = float(16 >> level);
            Float3 lower{}, upper{};

            for (unsigned axis = 0; axis < 3; ++axis) {
                lower[axis] = float(cell[axis]) * size - kBlendApron;
                upper[axis] = float(cell[axis] + 1) * size + kBlendApron;
            }

            std::erase_if(filtered, [&](Word id) {
                return selection.occluded(probes[id], lower, upper);
            });
            plan.visibility_pruned = local.size() - filtered.size();
        }

        std::span<const BrickReceiver* const> receivers;
        plan.capped = filtered.size() > kMaxExpandedBrickCandidates;
        const bool clipped = local.size() > kMaxExpandedBrickCandidates;

        if (plan.capped || (clipped && selection.lighting)) {
            if (const auto found = receiver_cells.find(cell); found != receiver_cells.end()) {
                receivers = found->second;
            }
        }

        plan.selected = plan.capped
                            ? select_candidates(probes, filtered, cell, receivers, selection)
                            : std::move(filtered);

        // Only already clipped leaves need interpolation when pruning changes their lists.
        if (selection.lighting && clipped && plan.selected.size() >= 8) {
            auto reduced = prune_lighting_candidates(
                probes, plan.selected, cell, float(16 >> level), receivers, selection
            );
            plan.lighting_pruned = plan.selected.size() - reduced.size();
            plan.selected = std::move(reduced);
        }

        return plan;
    };
    const auto make_leaf = [&](const PlannedLeaf& plan) {
        const auto& [cell, level, local_count, visibility_pruned, lighting_pruned, capped, selected] =
            plan;

        if (!local_count) {
            return Word{0};
        }

        const std::size_t cells = 512 >> (3 * level);
        stats.candidate_assignments += cells * local_count;
        stats.visibility_pruned_candidates += cells * visibility_pruned;
        stats.lighting_pruned_candidates += cells * lighting_pruned;
        const auto code = intern_list(selected, selected.size() != local_count);
        leaves.push_back({cell, level, code, local_count > kMaxExpandedBrickCandidates});
        ++stats.bricks_by_size[level];
        stats.uncapped_max = std::max(stats.uncapped_max, local_count);

        if (capped) {
            stats.capped_cells += cells;
        }

        stats.candidate_histogram.resize(
            std::max(stats.candidate_histogram.size(), selected.size() + 1)
        );
        stats.candidate_histogram[selected.size()] += cells;
        stats.occupied_cells += cells;

        if (local_count > target) {
            stats.overflow_cells += cells;
        }

        return code;
    };
    const auto child_cell = [](Cell cell, unsigned child) {
        return Cell{
            cell[0] * 2 + int(child & 1),
            cell[1] * 2 + int((child >> 1) & 1),
            cell[2] * 2 + int((child >> 2) & 1)
        };
    };
    const auto child_candidates = [&](Cell cell, float size, const std::vector<Word>& local) {
        std::vector<Word> filtered;

        for (Word id : local) {
            if (overlaps_cell(probes[id], cell, size)) {
                filtered.push_back(id);
            }
        }

        return filtered;
    };
    const auto plan_root = [&](const auto& entry, RootPlan& plan) {
        const auto& [key, candidates] = entry;
        const Cell root = parent_cell(key, origin, dimensions);
        const auto split =
            [&](auto&& self, Cell cell, unsigned level, const std::vector<Word>& local) -> void {
            if (local.empty()) {
                return;
            }

            if (local.size() <= target || level == 2) {
                const bool subcells = level == 2 && local.size() > kMaxBrickCandidates;
                const int scale = 1 << level;

                const Cell offset{
                    cell[0] - root[0] * scale, cell[1] - root[1] * scale, cell[2] - root[2] * scale
                };
                constexpr Word starts[]{0, 1, 9};

                plan.entries.push_back(
                    {key * kVariableKeys + starts[level]
                         + Word(flatten(offset, {scale, scale, scale})),
                     plan.leaves.size(),
                     subcells}
                );

                if (subcells) {
                    for (unsigned child = 0; child < 8; ++child) {
                        const auto next = child_cell(cell, child);

                        plan.leaves.push_back(
                            choose_leaf(next, 3, child_candidates(next, kCellSize, local))
                        );
                    }
                } else {
                    plan.leaves.push_back(choose_leaf(cell, level, local));
                }

                return;
            }

            const float size = float(16 >> (level + 1));

            for (unsigned child = 0; child < 8; ++child) {
                const auto next = child_cell(cell, child);

                self(self, next, level + 1, child_candidates(next, size, local));
            }
        };
        split(split, root, 0, candidates);
    };
    // Bound temporary storage and publish in original root order so list IDs and hashes are stable.
    constexpr std::size_t kRootBatch = 32;
    auto next_root = roots.begin();

    while (next_root != roots.end()) {
        std::vector<ParentCandidates::const_iterator> batch;

        for (; next_root != roots.end() && batch.size() < kRootBatch; ++next_root) {
            batch.push_back(next_root);
        }

        std::vector<RootPlan> plans(batch.size());

        const auto task = [&](std::size_t index) {
            plan_root(*batch[index], plans[index]);
        };

        if (selection.parallel) {
            selection.parallel(batch.size(), task);
        } else {
            for (std::size_t i = 0; i < batch.size(); ++i) {
                task(i);
            }
        }

        for (const auto& plan : plans) {
            for (const auto& entry : plan.entries) {
                Word code;

                if (entry.subcells) {
                    const Word first = Word(lists.size() / 2);

                    lists.resize(lists.size() + 16);

                    for (unsigned child = 0; child < 8; ++child) {
                        const auto child_code = make_leaf(plan.leaves[entry.first + child]);

                        lists[2 * (first + child)] = lists[2 * child_code];
                        lists[2 * (first + child) + 1] = lists[2 * child_code + 1];

                        if (child_code) {
                            leaves.back().code = first + child;
                        }
                    }

                    code = first | kSubcellLists;
                } else {
                    code = make_leaf(plan.leaves[entry.first]);
                }

                entries.push_back({entry.key, code});
                const auto packed_ids = narrow_probes ? (ids.size() + 1) / 2 : ids.size();

                if (kHeader + 2 * entries.size() + lists.size() + packed_ids + 5 * probes.size()
                    > kMaxWords) {
                    throw std::runtime_error("probe brick lookup exceeds storage budget");
                }
            }
        }
    }

    // Only leaves touching a clipped fine cell need runtime interpolation. Complete apron lists
    // contain every nonzero contributor throughout the transition, so direct sampling is seamless.
    std::unordered_set<Cell, CellHash> blend_cells;

    for (const auto& leaf : leaves) {
        if (!leaf.clipped) {
            continue;
        }

        for (int z = -1; z <= 1; ++z) {
            for (int y = -1; y <= 1; ++y) {
                for (int x = -1; x <= 1; ++x) {
                    blend_cells.insert({leaf.cell[0] + x, leaf.cell[1] + y, leaf.cell[2] + z});
                }
            }
        }
    }

    for (const auto& leaf : leaves) {
        const int side = 8 >> leaf.level;
        bool blend = false;

        for (int z = 0; z < side && !blend; ++z) {
            for (int y = 0; y < side && !blend; ++y) {
                for (int x = 0; x < side && !blend; ++x) {
                    blend = blend_cells.contains(
                        {leaf.cell[0] * side + x, leaf.cell[1] * side + y, leaf.cell[2] * side + z}
                    );
                }
            }
        }

        if (blend) {
            lists[2 * leaf.code + 1] |= kBlendList;
        }
    }

    for (const auto& leaf : leaves) {
        if (lists[2 * leaf.code + 1] & kBlendList) {
            stats.blend_cells += 512 >> (3 * leaf.level);
        }
    }

    ProbeBricks result;
    auto& words = result.words;

    words.resize(kHeader);
    words[0] = kMagic;
    words[1] = kVersion;

    for (unsigned axis = 0; axis < 3; ++axis) {
        words[4 + axis] = std::bit_cast<Word>(origin[axis]);
        words[8 + axis] = Word(dimensions[axis]);
    }

    words[7] = narrow_probes ? 2 : 0;
    words[11] = kHeader;
    words[16] = Word(probes.size());
    words[19] = Word(free_placement);
    append_region_hash(words, entries);

    words[12] = words[13] = Word(words.size());
    words.insert(words.end(), lists.begin(), lists.end());
    words[14] = Word(words.size());
    append_ids(words, ids, words[7] & 2u);
    words.resize((words.size() + 3) & ~std::size_t(3));
    words[15] = Word(words.size());
    words[17] = Word(lists.size() / 2);
    words[18] = Word(ids.size());

    for (const auto& probe : probes) {
        for (float value : probe.position) {
            words.push_back(std::bit_cast<Word>(value));
        }

        words.push_back(std::bit_cast<Word>(probe.radius));
    }

    for (const auto& probe : probes) {
        words.push_back(probe.tile | (probe.authored ? kAuthoredSource : 0));
    }

    words.resize((words.size() + 3) & ~std::size_t(3));
    append_coverage(words, probes, roots, origin, dimensions);
    result.rebind_source(fingerprint);
    result.validate(fingerprint, kAuthoredSource);

    return result;
}

}  // namespace openrac::lighting
