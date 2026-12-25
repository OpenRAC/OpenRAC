// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Repack baked brick lookups and order capture tiles for the GPU.
#include <algorithm>
#include <bit>
#include <limits>
#include <numeric>

#include "polaris/enhanced/lighting/probe_brick_layout.h"

namespace openrac::lighting {
using namespace brick_detail;

std::array<std::uint32_t, 2> ProbeBrickGpuLookup::hash_reciprocals() const {
    constexpr auto maximum = std::numeric_limits<Word>::max();

    return {maximum / words[22], maximum / words[23]};
}

ProbeBrickGpuLookup ProbeBricks::gpu_lookup(
    std::span<const std::array<float, 4>> depth_ranges, std::span<const std::uint32_t> destinations
) const {
    if (words[1] != kVersion) {
        auto upgraded = *this;

        upgraded.upgrade();
        return upgraded.gpu_lookup(depth_ranges, destinations);
    }

    const auto count = probe_count();

    if (depth_ranges.size() != count) {
        throw std::runtime_error("GPU probe depth range count mismatch");
    }

    // Read occupied leaf entries from the validated perfect hash, grouped by parent.
    std::vector<std::array<Word, 2>> leaves;
    const auto slots = words[11] + words[22];

    for (Word slot = 0; slot < words[23]; ++slot) {
        const auto at = slots + 2 * slot;

        if (words[at]) {
            leaves.push_back({words[at] - 1, words[at + 1]});
        }
    }

    std::ranges::sort(leaves);
    std::vector<std::array<Word, 2>> parents;
    std::vector<Word> quarters;

    for (const auto& [key, code] : leaves) {
        const Word parent = key / kVariableKeys;
        const Word child = key % kVariableKeys;

        if (parents.empty() || parents.back()[0] != parent) {
            if (child == 0) {
                parents.push_back({parent, code});
            } else {
                if (quarters.size() + 64 > kMaxWords - (words.size() - words[13])) {
                    throw std::runtime_error("GPU parent brick lookup exceeds storage budget");
                }

                parents.push_back({parent, kQuarterTable | Word(quarters.size())});
                quarters.resize(quarters.size() + 64);
            }
        }

        const Word parent_code = parents.back()[1];

        if (!(parent_code & kQuarterTable)) {
            continue;
        }

        const Word first = parent_code & ~kQuarterTable;

        if (child < 9) {
            const Word half = child - 1;
            // Duplicate an 8-unit leaf across its eight quarter cells, retaining its size bit.
            const Word base = 2 * ((half & 1u) + 4 * ((half >> 1) & 1u) + 16 * (half >> 2));

            for (Word i = 0; i < 8; ++i) {
                quarters[first + base + (i & 1u) + 4 * ((i >> 1) & 1u) + 16 * (i >> 2)] =
                    code | kQuarterTable;
            }
        } else if (!(quarters[first + child - 9] & kQuarterTable)) {
            quarters[first + child - 9] = code;
        }
    }

    ProbeBrickGpuLookup gpu;
    auto& packed = gpu.words;

    packed.assign(words.begin(), words.begin() + kHeader);
    append_region_hash(packed, parents);

    if (packed.size() + quarters.size() + words.size() - words[13] + 3ull * count + 3 > kMaxWords) {
        throw std::runtime_error("GPU parent brick lookup exceeds storage budget");
    }

    packed[12] = Word(packed.size());
    packed.insert(packed.end(), quarters.begin(), quarters.end());
    packed[13] = Word(packed.size());
    packed.insert(packed.end(), words.begin() + words[13], words.begin() + words[14]);
    packed[14] = Word(packed.size());
    const auto id_words = (words[7] & 2u) ? (std::size_t(words[18]) + 1) / 2 : words[18];

    packed.insert(packed.end(), words.begin() + words[14], words.begin() + words[14] + id_words);
    packed.resize((packed.size() + 3) & ~std::size_t(3));
    packed[15] = Word(packed.size());
    const auto sources = words.begin() + words[15] + 4 * count;

    for (Word id = 0; id < count; ++id) {
        const auto record = words.begin() + words[15] + 4 * id;

        packed.insert(packed.end(), record, record + 4);
        const auto& ranges = depth_ranges[id];

        // Offset and reciprocal scale are enough for local-space visibility.
        for (unsigned i = 0; i < 3; ++i) {
            packed.push_back(std::bit_cast<Word>(ranges[i]));
        }

        const auto source = sources[id];
        const auto tile = source & ~kSourceFlags;

        if (!destinations.empty() && tile >= destinations.size()) {
            throw std::runtime_error("GPU probe atlas remapping is incomplete");
        }

        packed.push_back(
            destinations.empty() ? source : (source & kSourceFlags) | destinations[tile]
        );
    }

    // The transformed buffer uses the old checksum words for coverage table offsets.
    const auto coverage = coverage_offset(words);
    const Word coverage_count = words[coverage];
    const auto coverage_data = coverage + 1 + 2 * std::size_t(coverage_count);

    if (packed.size() + packed[23] + words.size() - coverage_data > kMaxWords) {
        throw std::runtime_error("GPU probe coverage field exceeds storage budget");
    }

    packed[20] = Word(packed.size());
    packed.resize(packed.size() + packed[23], kUniformCoverage);
    packed[21] = Word(packed.size());
    packed.insert(packed.end(), words.begin() + coverage_data, words.end());

    for (Word i = 0; i < coverage_count; ++i) {
        const Word key = words[coverage + 1 + 2 * i];
        const Word slot = region_slot(packed, key);

        if (packed[packed[11] + packed[22] + 2 * slot] == key + 1) {
            packed[packed[20] + slot] = words[coverage + 2 + 2 * i];
        }
    }

    if (packed.size() > kMaxWords) {
        throw std::runtime_error("GPU parent brick lookup exceeds storage budget");
    }

    return gpu;
}

void ProbeBricks::sort_by_tile() {
    const Word count = probe_count();
    const auto records = words[15];
    const auto sources = records + 4 * count;
    std::vector<Word> order(count), remap(count);

    std::iota(order.begin(), order.end(), 0u);
    std::ranges::stable_sort(order, [&](Word a, Word b) {
        return (words[sources + a] & ~kSourceFlags) < (words[sources + b] & ~kSourceFlags);
    });
    const std::vector<Word> original(words.begin() + records, words.begin() + sources + count);

    for (Word id = 0; id < count; ++id) {
        const Word old = order[id];

        remap[old] = id;
        std::copy_n(original.begin() + 4 * old, 4, words.begin() + records + 4 * id);
        words[sources + id] = original[4 * count + old];
    }

    const bool narrow = (words[7] & 2u) != 0;
    std::vector<Word> ids(words[18]);

    for (Word i = 0; i < ids.size(); ++i) {
        ids[i] = remap[packed_at(words, words[14], i, narrow)];
    }

    for (Word list = 0; list < words[17]; ++list) {
        const Word entry = words[13] + 2 * list;

        std::ranges::sort(std::span(ids).subspan(words[entry], words[entry + 1] & ~kListFlags));
    }

    std::vector<Word> packed;

    append_ids(packed, ids, narrow);
    std::ranges::copy(packed, words.begin() + words[14]);
    rebind_source(std::uint64_t(words[2]) | (std::uint64_t(words[3]) << 32));
}

std::vector<std::uint32_t> ProbeBricks::coherent_atlas_tiles(
    std::size_t first, std::size_t total, unsigned width
) const {
    if (words.empty() || words[1] != kVersion || !free_placement() || first >= total || width < 4
        || width % 4 != 0) {
        return {};
    }

    const auto count = probe_count();
    const auto list_count = words[17];
    const bool narrow = (words[7] & 2u) != 0;
    std::vector<Word> destinations(total);

    std::iota(destinations.begin(), destinations.end(), 0u);
    const auto group = [width](Word tile) {
        return (tile / width / 4) * (width / 4) + (tile % width / 4);
    };
    std::vector<Word> tiles(count);
    std::vector<bool> assigned(count, false), occupied(total, false);
    std::vector<Word> order;

    for (Word id = 0; id < count; ++id) {
        tiles[id] = probe(id).tile & ~kSourceFlags;

        if (tiles[id] >= first && tiles[id] < total) {
            if (occupied[tiles[id]]) {
                return {};
            }

            occupied[tiles[id]] = true;
            order.push_back(id);
        } else {
            assigned[id] = true;
        }
    }

    std::ranges::sort(order, {}, [&](Word id) { return tiles[id]; });

    if (order.empty()) {
        return {};
    }

    std::vector<std::vector<Word>> memberships(count);

    const auto list_at = [&](Word list) {
        const auto entry = words[13] + 2 * list;
        return std::pair{words[entry], words[entry + 1] & ~kListFlags};
    };

    for (Word list = 0; list < list_count; ++list) {
        const auto [start, length] = list_at(list);

        for (Word i = 0; i < length; ++i) {
            const auto id = packed_at(words, words[14], start + i, narrow);

            if (!assigned[id]) {
                memberships[id].push_back(list);
            }
        }
    }

    std::vector<Word> slots(total - first);

    std::iota(slots.begin(), slots.end(), Word(first));
    std::ranges::sort(slots, [&](Word a, Word b) {
        return std::pair{group(a), a} < std::pair{group(b), b};
    });
    std::vector<Word> scores(count), activated(list_count), touched;
    std::size_t seed = 0, slot = 0;
    Word epoch = 1;

    while (slot < order.size()) {
        const auto cell = group(slots[slot]);

        touched.clear();

        do {
            while (seed < order.size() && assigned[order[seed]]) {
                ++seed;
            }

            Word best = order[seed];

            for (Word id : touched) {
                if (!assigned[id]
                    && (scores[id] > scores[best]
                        || (scores[id] == scores[best] && tiles[id] < tiles[best]))) {
                    best = id;
                }
            }

            assigned[best] = true;
            destinations[tiles[best]] = slots[slot++];

            for (Word list : memberships[best]) {
                if (activated[list] == epoch) {
                    continue;
                }

                activated[list] = epoch;
                const auto [start, length] = list_at(list);

                for (Word i = 0; i < length; ++i) {
                    const Word id = packed_at(words, words[14], start + i, narrow);

                    if (!assigned[id] && scores[id]++ == 0) {
                        touched.push_back(id);
                    }
                }
            }
        } while (slot < order.size() && group(slots[slot]) == cell);

        for (Word id : touched) {
            scores[id] = 0;
        }

        ++epoch;
    }

    // Preserve every unused capture and padding tile as well.
    for (Word tile = Word(first); tile < total; ++tile) {
        if (!occupied[tile]) {
            destinations[tile] = slots[slot++];
        }
    }

    return destinations;
}

}  // namespace openrac::lighting
