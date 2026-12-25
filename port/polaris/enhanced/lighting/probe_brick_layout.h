// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Shared baked lookup layout and offline builder helpers.
#pragma once

#include <cmath>
#include <map>
#include <stdexcept>

#include "polaris/enhanced/lighting/probe_bricks.h"

namespace openrac::lighting::brick_detail {
using Cell = std::array<int, 3>;
using Word = std::uint32_t;
constexpr Word kMagic = 0x4B424749;
constexpr Word kVersion = 10;
constexpr Word kCoverageVersion = 9;
constexpr Word kExpandedVersion = 8;
constexpr Word kPreviousVersion = 7;
// List length flag: a clipped list can contribute to interpolation across this leaf's boundary.
constexpr Word kBlendList = 1u << 31;
// A shortened list cannot establish the original geometric support on its own.
constexpr Word kIncompleteList = 1u << 30;
constexpr Word kListFlags = kBlendList | kIncompleteList;
constexpr float kBlendApron = .375f;
// A 16-unit brick and its possible 8- and 4-unit leaves share one key range.
constexpr Word kVariableKeys = 1 + 8 + 64;
// A crowded 4-unit leaf directly indexes eight contiguous 2-unit list records.
constexpr Word kSubcellLists = 1u << 31;
// GPU parent codes point to a quarter table; a quarter code with this bit denotes an 8-unit leaf.
constexpr Word kQuarterTable = 1u << 30;
constexpr Word kDirectSlot = 1u << 31;
constexpr Word kCoarseSource = 1u << 31;
constexpr Word kAuthoredSource = 1u << 30;
constexpr Word kSourceFlags = kCoarseSource | kAuthoredSource;
constexpr float kCellSize = 2.f;
constexpr Word kHeader = 24;
constexpr std::size_t kMaxWords = kMaxBrickLookupBytes / sizeof(Word);
constexpr Word kUniformCoverage = 1u << 31;
constexpr Word kCoverageSide = 5;
constexpr Word kCoverageWords = 2 * kCoverageSide * kCoverageSide;

inline bool variable_layout(Word version) {
    return version >= kPreviousVersion && version <= kVersion;
}

inline std::size_t coverage_offset(std::span<const Word> words) {
    return (std::size_t(words[15]) + 5ull * words[16] + 3) & ~std::size_t(3);
}

inline int floor_cell(float value, float size) {
    if (!std::isfinite(value) || std::abs(value) > 1'000'000.f) {
        throw std::runtime_error("unsupported probe brick coordinates");
    }

    return int(std::floor(value / size));
}

inline std::size_t flatten(Cell cell, Cell dims) {
    return std::size_t(cell[0])
           + std::size_t(dims[0])
                 * (std::size_t(cell[1]) + std::size_t(dims[1]) * std::size_t(cell[2]));
}

inline Word packed_at(const std::vector<Word>& words, std::size_t start, Word index, bool narrow) {
    if (!narrow) {
        return words[start + index];
    }

    return words[start + index / 2] >> ((index % 2) * 16) & 0xFFFFu;
}

using ParentCandidates = std::map<Word, std::vector<Word>>;

Word region_slot(std::span<const Word> words, Word key);
void append_region_hash(std::vector<Word>& words, std::span<const std::array<Word, 2>> entries);
void append_ids(std::vector<Word>& words, std::span<const Word> ids, bool narrow);
ParentCandidates parent_candidates(
    std::span<const BrickProbe> probes, Cell origin, Cell dimensions
);
void append_coverage(
    std::vector<Word>& words,
    std::span<const BrickProbe> probes,
    const ParentCandidates& roots,
    Cell origin,
    Cell dimensions
);
std::vector<Word> select_candidates(
    std::span<const BrickProbe> probes,
    std::span<const Word> candidates,
    Cell cell,
    std::span<const BrickReceiver* const> receivers,
    const BrickSelection& selection
);
std::vector<Word> prune_lighting_candidates(
    std::span<const BrickProbe> probes,
    const std::vector<Word>& selected,
    Cell cell,
    float size,
    std::span<const BrickReceiver* const> receivers,
    const BrickSelection& selection
);

}  // namespace openrac::lighting::brick_detail
