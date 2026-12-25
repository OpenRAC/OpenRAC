// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Baked brick assets, validation, compatibility and CPU lookup.
#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <numeric>
#include <ostream>

#include "polaris/enhanced/lighting/bake_lz4.h"
#include "polaris/enhanced/lighting/probe_brick_layout.h"

namespace openrac::lighting {
using namespace brick_detail;

namespace brick_detail {
// Keep these integer hashes identical to the GLSL lookup.
Word hash_key(Word key) {
    key ^= key >> 16;
    key *= 0x7FEB352Du;
    key ^= key >> 15;
    key *= 0x846CA68Bu;

    return key ^ (key >> 16);
}

Word hash_slot(Word key, Word seed, Word count) {
    return hash_key(key ^ (seed * 0x9E3779B9u)) % count;
}

Word region_slot(std::span<const Word> words, Word key) {
    const Word buckets = words[22];
    const Word seed = words[words[11] + hash_key(key) % buckets];

    return seed & kDirectSlot ? seed & ~kDirectSlot : hash_slot(key, seed, words[23]);
}

Word region_code(std::span<const Word> words, Word key) {
    const auto slot = words[11] + words[22] + 2 * region_slot(words, key);

    // Perfect hashing is collision-free only for the occupied keys.
    return words[slot] == key + 1 ? words[slot + 1] : 0;
}

struct RegionHash {
    std::vector<Word> seeds;
    std::vector<std::array<Word, 2>> slots;
};

// Assign the largest buckets first, then fill free slots for singleton buckets.
RegionHash build_region_hash(std::span<const std::array<Word, 2>> entries) {
    const Word occupied = Word(entries.size());
    const Word bucket_count = std::max(1u, (occupied + 1) / 2);
    const Word slot_count = std::max(1u, occupied + (occupied + 7) / 8);

    RegionHash result{
        std::vector<Word>(bucket_count), std::vector<std::array<Word, 2>>(slot_count)
    };
    std::vector<std::vector<Word>> buckets(bucket_count);

    for (Word i = 0; i < entries.size(); ++i) {
        buckets[hash_key(entries[i][0]) % bucket_count].push_back(i);
    }

    std::vector<Word> order(bucket_count);

    std::iota(order.begin(), order.end(), 0u);
    std::ranges::stable_sort(order, [&](Word a, Word b) {
        return buckets[a].size() > buckets[b].size();
    });

    Word next_free = 0;
    std::vector<Word> trial;

    for (Word bucket : order) {
        const auto& keys = buckets[bucket];

        if (keys.empty()) {
            break;
        }

        if (keys.size() == 1) {
            while (result.slots[next_free][0]) {
                ++next_free;
            }

            result.seeds[bucket] = kDirectSlot | next_free;
            const auto& entry = entries[keys.front()];

            result.slots[next_free++] = {entry[0] + 1, entry[1]};
            continue;
        }

        // Seed search is offline; neither lookup stage probes for collisions at runtime.
        constexpr Word kMaxSeeds = 65'536;
        bool placed = false;

        for (Word seed = 0; seed < kMaxSeeds; ++seed) {
            trial.clear();

            for (Word key : keys) {
                const auto slot = hash_slot(entries[key][0], seed, slot_count);

                if (result.slots[slot][0] || std::ranges::find(trial, slot) != trial.end()) {
                    break;
                }

                trial.push_back(slot);
            }

            if (trial.size() != keys.size()) {
                continue;
            }

            result.seeds[bucket] = seed;

            for (std::size_t i = 0; i < keys.size(); ++i) {
                const auto& entry = entries[keys[i]];

                result.slots[trial[i]] = {entry[0] + 1, entry[1]};
            }

            placed = true;
            break;
        }

        if (!placed) {
            throw std::runtime_error("could not construct a perfect region hash");
        }
    }

    return result;
}

void append_region_hash(std::vector<Word>& words, std::span<const std::array<Word, 2>> entries) {
    const auto hash = build_region_hash(entries);

    words[22] = Word(hash.seeds.size());
    words[23] = Word(hash.slots.size());
    words.insert(words.end(), hash.seeds.begin(), hash.seeds.end());

    for (const auto& slot : hash.slots) {
        words.insert(words.end(), slot.begin(), slot.end());
    }

    // Exact key tags reject every unoccupied region. Check all assigned keys as well.
    for (const auto& entry : entries) {
        if (region_code(words, entry[0]) != entry[1]) {
            throw std::runtime_error("perfect hash changed a lookup candidate list");
        }
    }
}

std::uint64_t brick_checksum(std::span<const Word> words) {
    std::uint64_t hash = 14695981039346656037ull;

    for (std::size_t i = 0; i < words.size(); ++i) {
        if (i != 20 && i != 21) {
            hash = (hash ^ words[i]) * 1099511628211ull;
        }
    }

    return hash;
}

void append_ids(std::vector<Word>& words, std::span<const Word> ids, bool narrow) {
    if (!narrow) {
        words.insert(words.end(), ids.begin(), ids.end());
        return;
    }

    for (std::size_t i = 0; i < ids.size(); i += 2) {
        const Word upper = i + 1 < ids.size() ? ids[i + 1] : 0;

        words.push_back(ids[i] | (upper << 16));
    }
}

}  // namespace brick_detail

namespace {
constexpr Word kPackageMagic = 0x3142504Fu;  // OPB1
}  // namespace

ProbeBrickAsset read_probe_brick_asset(const std::filesystem::path& path) {
    if (std::endian::native != std::endian::little) {
        throw std::runtime_error("probe bricks require a little-endian host");
    }

    constexpr auto limit = 2 * sizeof(Word) + kMaxWords * sizeof(Word) + kMaxProbeAssetBytes;
    auto bytes = read_bake_asset(path, limit);

    if (is_lz4_bake_asset(bytes)) {
        bytes = decompress_bake_asset(bytes, limit);
    }

    std::array<Word, 2> header{};

    if (bytes.size() < sizeof(header)) {
        throw std::runtime_error("cannot read probe brick asset header");
    }

    std::memcpy(header.data(), bytes.data(), sizeof(header));
    const bool packed = header[0] == kPackageMagic;
    const auto size = bytes.size();
    const auto lookup_size = packed ? std::size_t(header[1]) : size;
    const auto payload_size = packed ? size - sizeof(header) : size;

    if (lookup_size < kHeader * sizeof(Word) || lookup_size > kMaxWords * sizeof(Word)
        || lookup_size % sizeof(Word) != 0 || lookup_size > payload_size
        || (packed
            && (lookup_size == payload_size || payload_size - lookup_size > kMaxProbeAssetBytes))) {
        throw std::runtime_error("unsupported probe brick asset size");
    }

    ProbeBrickAsset asset;

    asset.lookup.words.resize(lookup_size / sizeof(Word));
    const auto payload = std::span(bytes).last(payload_size);

    std::memcpy(asset.lookup.words.data(), payload.data(), lookup_size);
    const auto captures = payload.subspan(lookup_size);

    asset.captures.assign(captures.begin(), captures.end());

    return asset;
}

void write_probe_brick_asset(
    std::ostream& output,
    const ProbeBricks& lookup,
    std::span<const std::uint8_t> captures,
    bool compress
) {
    const auto size = lookup.words.size() * sizeof(Word);

    if (size > kMaxWords * sizeof(Word) || captures.size() > kMaxProbeAssetBytes) {
        throw std::runtime_error("probe brick asset exceeds the storage limit");
    }

    std::vector<std::uint8_t> bytes;

    bytes.reserve(2 * sizeof(Word) + size + captures.size());

    if (!captures.empty()) {
        const std::array header{kPackageMagic, static_cast<Word>(size)};
        const auto* start = reinterpret_cast<const std::uint8_t*>(header.data());

        bytes.insert(bytes.end(), start, start + sizeof(header));
    }

    const auto* words = reinterpret_cast<const std::uint8_t*>(lookup.words.data());

    bytes.insert(bytes.end(), words, words + size);
    bytes.insert(bytes.end(), captures.begin(), captures.end());

    if (compress && bake_lz4_available()) {
        auto compressed = compress_bake_asset(bytes, 9);

        if (!compressed.empty()) {
            bytes = std::move(compressed);
        }
    }

    output.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

std::uint64_t brick_source_fingerprint(
    const ProbeVolume& base, std::span<const ProbeVolume> regions, const ProbeVolume* captures
) {
    std::uint64_t hash = 14695981039346656037ull;

    const auto add = [&](const ProbeVolume& volume) {
        for (const auto byte : volume.gpu_bytes) {
            hash = (hash ^ byte) * 1099511628211ull;
        }

        hash = (hash ^ volume.gpu_bytes.size()) * 1099511628211ull;
    };
    add(base);

    for (const auto& region : regions) {
        add(region);
    }

    if (captures) {
        add(*captures);
    }

    return hash;
}

bool ProbeBricks::free_placement() const {
    return words.size() >= kHeader && words[19] == 1;
}

std::uint32_t ProbeBricks::probe_count() const {
    return words[16];
}

BrickProbe ProbeBricks::probe(Word id) const {
    const std::size_t p = words[15] + 4 * id;
    const Word source = words[words[15] + 4 * words[16] + id];

    return {
        {std::bit_cast<float>(words[p]),
         std::bit_cast<float>(words[p + 1]),
         std::bit_cast<float>(words[p + 2])},
        std::bit_cast<float>(words[p + 3]),
        source & ~kAuthoredSource,
        (source & kAuthoredSource) != 0
    };
}

bool ProbeBricks::relocate_atlas_tiles(
    std::size_t first, std::size_t count, std::size_t destination
) {
    auto tiles = std::span(words).subspan(words[15] + 4ull * words[16], words[16]);

    // Only lookups entirely backed by this range can discard the other atlas tiles.
    if (destination >= kAuthoredSource || count > kAuthoredSource - destination
        || !std::ranges::all_of(tiles, [&](Word record) {
               const std::size_t tile = record & ~kSourceFlags;
               return tile >= first && tile - first < count;
           })) {
        return false;
    }

    for (auto& record : tiles) {
        record = (record & kSourceFlags) | Word((record & ~kSourceFlags) - first + destination);
    }

    rebind_source(std::uint64_t(words[2]) | (std::uint64_t(words[3]) << 32));

    return true;
}

void ProbeBricks::rebind_source(std::uint64_t fingerprint) {
    words[2] = Word(fingerprint);
    words[3] = Word(fingerprint >> 32);
    const auto checksum = brick_checksum(words);

    words[20] = Word(checksum);
    words[21] = Word(checksum >> 32);
}

std::vector<Word> ProbeBricks::candidates(
    Float3 receiver, bool* needs_blend, bool* incomplete
) const {
    std::array<Word, kMaxExpandedBrickCandidates> storage;
    const auto ids = candidate_ids(receiver, storage, needs_blend, incomplete);

    return {ids.begin(), ids.end()};
}

std::span<const Word> ProbeBricks::candidate_ids(
    Float3 receiver,
    std::span<Word, kMaxExpandedBrickCandidates> storage,
    bool* needs_blend,
    bool* incomplete
) const {
    if (words.size() < kHeader || !variable_layout(words[1])) {
        throw std::runtime_error("probe candidates require variable-sized bricks");
    }

    if (needs_blend) {
        *needs_blend =
            words[1] == kPreviousVersion || (words[1] >= kCoverageVersion && (words[7] & 1u));
    }

    if (incomplete) {
        *incomplete = false;
    }

    Cell brick{}, fine{}, dims{};

    for (unsigned a = 0; a < 3; ++a) {
        if (!std::isfinite(receiver[a]) || std::abs(receiver[a]) > 1'000'000.f) {
            return {};
        }

        const int local = floor_cell(receiver[a], kCellSize) - std::bit_cast<int>(words[4 + a]) * 8;

        dims[a] = int(words[8 + a]);

        if (local < 0 || local >= dims[a] * 8) {
            return {};
        }

        brick[a] = local / 8;
        fine[a] = local % 8;
    }

    const Word base = Word(flatten(brick, dims)) * kVariableKeys;
    Word list = region_code(words, base);

    if (!list) {
        const Cell half{fine[0] / 4, fine[1] / 4, fine[2] / 4};

        list = region_code(words, base + 1 + Word(flatten(half, {2, 2, 2})));
    }

    if (!list) {
        const Cell quarter{fine[0] / 2, fine[1] / 2, fine[2] / 2};

        list = region_code(words, base + 9 + Word(flatten(quarter, {4, 4, 4})));
    }

    if (list & kSubcellLists) {
        const Cell sub{fine[0] % 2, fine[1] % 2, fine[2] % 2};

        list = (list & ~kSubcellLists) + Word(flatten(sub, {2, 2, 2}));
    }

    const auto entry = words[13] + list * 2;
    const Word length = words[entry + 1];

    if (needs_blend) {
        *needs_blend |= (length & kBlendList) != 0;
    }

    if (incomplete) {
        *incomplete = (length & kIncompleteList) != 0;
    }

    const auto count = length & ~kListFlags;

    if (count > storage.size()) {
        throw std::runtime_error("probe candidate list exceeds storage");
    }

    const auto result = storage.first(count);

    for (Word i = 0; i < result.size(); ++i) {
        result[i] = packed_at(words, words[14], words[entry] + i, words[7] & 2);
    }

    return result;
}

float ProbeBricks::spatial_coverage(Float3 receiver) const {
    if (words[1] != kVersion) {
        throw std::runtime_error("probe coverage field requires an upgraded bake");
    }

    Cell cell{}, dimensions{};
    Float3 local{};

    for (unsigned axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(receiver[axis]) || std::abs(receiver[axis]) > 1'000'000.f) {
            return 0;
        }

        const int parent = floor_cell(receiver[axis], 16);

        cell[axis] = parent - std::bit_cast<int>(words[4 + axis]);
        dimensions[axis] = int(words[8 + axis]);

        if (cell[axis] < 0 || cell[axis] >= dimensions[axis]) {
            return 0;
        }

        local[axis] = (receiver[axis] - float(parent * 16)) * .25f;
    }

    const Word key = Word(flatten(cell, dimensions));
    const auto table = coverage_offset(words);
    const auto count = words[table];
    std::size_t first = 0, last = count;

    while (first < last) {
        const auto mid = first + (last - first) / 2;

        if (words[table + 1 + mid * 2] < key) {
            first = mid + 1;
        } else {
            last = mid;
        }
    }

    if (first == count || words[table + 1 + first * 2] != key) {
        return 0;
    }

    const Word reference = words[table + 2 + first * 2];
    float value;

    if (reference & kUniformCoverage) {
        value = float(reference & 255u) / 255;
    } else {
        Cell base{};
        Float3 fraction{};

        for (unsigned axis = 0; axis < 3; ++axis) {
            base[axis] = std::clamp(int(local[axis]), 0, 3);
            fraction[axis] = std::clamp(local[axis] - float(base[axis]), 0.f, 1.f);
        }

        const auto data = table + 1 + 2 * std::size_t(count) + reference;

        const auto row = [&](int y, int z) {
            const Word packed = words[data + 2 * (z * kCoverageSide + y) + base[0] / 2];
            const unsigned shift = unsigned(base[0] & 1) * 8;
            const float a = float((packed >> shift) & 255u) / 255;
            const float b = float((packed >> (shift + 8)) & 255u) / 255;
            return std::lerp(a, b, fraction[0]);
        };
        const float a = std::lerp(row(base[1], base[2]), row(base[1] + 1, base[2]), fraction[1]);

        const float b =
            std::lerp(row(base[1], base[2] + 1), row(base[1] + 1, base[2] + 1), fraction[1]);
        value = std::lerp(a, b, fraction[2]);
    }

    return value * value * (3 - 2 * value);
}

void ProbeBricks::validate(std::uint64_t fingerprint, std::size_t atlas_capacity) const {
    const auto& w = words;

    const auto require = [](bool valid) {
        if (!valid) {
            throw std::runtime_error("malformed or stale probe brick sidecar");
        }
    };
    require(w.size() >= kHeader && w.size() <= kMaxWords && w.size() % 4 == 0);
    require(
        w[0] == kMagic
        && (w[1] == 2 || w[1] == 3 || w[1] == 5 || w[1] == 6 || variable_layout(w[1]))
        && w[2] == Word(fingerprint) && w[3] == Word(fingerprint >> 32)
    );
    const auto checksum = brick_checksum(w);

    require(w[20] == Word(checksum) && w[21] == Word(checksum >> 32));
    require(
        w[7] <= 3 && w[19] <= 1 && w[11] == kHeader && w[11] <= w[12] && w[12] <= w[13]
        && w[13] <= w[14] && w[14] <= w[15] && w[15] <= w.size() && w[15] % 4 == 0 && w[16] > 0
        && w[16] <= 500'000 && std::size_t(w[15]) + 5ull * w[16] <= w.size()
    );

    // Earlier versions are capture containers only. Their discarded spatial tables are never read.
    if (variable_layout(w[1])) {
        require((w[1] >= kCoverageVersion || (w[7] & 1) == 0) && w[12] == w[13]);
        std::size_t bricks = 1;
        constexpr auto key_limit = std::size_t(std::numeric_limits<Word>::max()) / kVariableKeys;

        for (unsigned a = 0; a < 3; ++a) {
            require(w[8 + a] != 0 && w[8 + a] <= 125'003 && w[8 + a] <= key_limit / bricks);
            require(std::abs(std::int64_t(std::bit_cast<int>(w[4 + a]))) <= 62'501);
            bricks *= w[8 + a];
        }

        require(w[17] > 0 && std::size_t(w[13]) + 2ull * w[17] == w[14]);
        require(w[w[13]] == 0 && w[w[13] + 1] == 0);
        require(w[22] > 0 && w[23] > 0 && w[11] + std::size_t(w[22]) + 2ull * w[23] == w[12]);

        for (Word i = 0; i < w[22]; ++i) {
            const Word seed = w[w[11] + i];

            require(!(seed & kDirectSlot) || (seed & ~kDirectSlot) < w[23]);
        }

        for (Word slot = 0; slot < w[23]; ++slot) {
            const auto at = w[11] + w[22] + 2 * slot;
            const Word key = w[at], code = w[at + 1];

            if (key) {
                const Word list = code & ~kSubcellLists;

                require(
                    key <= bricks * kVariableKeys && list != 0 && list < w[17]
                    && (!(code & kSubcellLists)
                        || ((key - 1) % kVariableKeys >= 9 && std::size_t(list) + 7 < w[17]))
                    && region_slot(w, key - 1) == slot
                );
            } else {
                require(code == 0);
            }
        }

        require(std::size_t(w[14]) + ((w[7] & 2) ? (std::size_t(w[18]) + 1) / 2 : w[18]) <= w[15]);

        for (Word i = 0; i < w[17]; ++i) {
            const auto at = w[13] + 2 * i;
            const Word length = w[at + 1] & ~(w[1] == kVersion ? kListFlags : kBlendList);

            require(std::size_t(w[at]) + length <= w[18]);
            require(
                w[1] >= kExpandedVersion ? length <= kMaxExpandedBrickCandidates
                                         : w[at + 1] <= kMaxBrickCandidates
            );
        }

        for (Word i = 0; i < w[18]; ++i) {
            require(packed_at(w, w[14], i, w[7] & 2) < w[16]);
        }

        if (w[1] >= kCoverageVersion) {
            const auto table = coverage_offset(w);

            require(table < w.size());
            const Word count = w[table];
            const auto data = table + 1 + 2 * std::size_t(count);

            require(count > 0 && count <= bricks && data <= w.size());
            Word previous = 0;

            for (Word i = 0; i < count; ++i) {
                const Word key = w[table + 1 + 2 * i];
                const Word reference = w[table + 2 + 2 * i];

                require(key < bricks && (i == 0 || key > previous));

                if (reference & kUniformCoverage) {
                    require((reference & ~kUniformCoverage) <= 255u);
                } else {
                    require(
                        reference % kCoverageWords == 0
                        && std::size_t(reference) + kCoverageWords <= w.size() - data
                    );
                }

                previous = key;
            }
        }
    }

    for (Word i = 0; i < w[16]; ++i) {
        const auto record = probe(i);

        require(
            (record.tile & ~kCoarseSource) < atlas_capacity && std::isfinite(record.radius)
            && record.radius > 0 && record.radius <= 64
            && std::ranges::all_of(record.position, [](float v) { return std::isfinite(v); })
        );
    }
}

bool ProbeBricks::upgrade() {
    if (words.size() < kHeader) {
        throw std::runtime_error("missing probe lookup");
    }

    if (words[1] == kVersion) {
        return false;
    }

    const auto fingerprint = std::uint64_t(words[2]) | (std::uint64_t(words[3]) << 32);

    validate(fingerprint, kAuthoredSource);
    std::vector<BrickProbe> records;

    records.reserve(probe_count());

    for (Word id = 0; id < probe_count(); ++id) {
        records.push_back(probe(id));
    }

    if (variable_layout(words[1])) {
        // Older lists did not record whether they were pruned. Keep their baked
        // coverage until the level is rebaked with complete-list information.
        for (Word list = 1; list < words[17]; ++list) {
            words[words[13] + 2 * list + 1] |= kIncompleteList;
        }

        if (words[1] >= kCoverageVersion) {
            words[1] = kVersion;
            rebind_source(fingerprint);
            return true;
        }

        Cell origin{}, dimensions{};

        for (unsigned axis = 0; axis < 3; ++axis) {
            origin[axis] = std::bit_cast<int>(words[4 + axis]);
            dimensions[axis] = int(words[8 + axis]);
        }

        const auto roots = parent_candidates(records, origin, dimensions);

        words.resize(coverage_offset(words));

        if (words[1] == kPreviousVersion) {
            words[7] |= 1u;
        }

        words[1] = kVersion;
        append_coverage(words, records, roots, origin, dimensions);
        rebind_source(fingerprint);
        return true;
    }

    ProbeBrickStats stats;

    *this = build_probe_bricks(records, fingerprint, stats, free_placement());

    return true;
}

bool prepare_probe_brick_lookup(
    ProbeBricks& lookup,
    const ProbeVolume& sparse,
    std::span<const ProbeVolume> regions,
    const ProbeVolume* captures
) {
    const auto sparse_tiles = sparse.atlas_capacity();
    auto registered_tiles = sparse_tiles;

    for (const auto& region : regions) {
        registered_tiles += region.atlas_capacity();
    }

    if (!captures) {
        lookup.validate(brick_source_fingerprint(sparse, regions), registered_tiles);
        lookup.upgrade();
        return false;
    }

    // Free captures use a synthetic grid to describe their atlas, so spacing and bounds differ.
    if (captures->grid.game_version != sparse.grid.game_version
        || captures->grid.level != sparse.grid.level
        || captures->grid.scene_hash != sparse.grid.scene_hash
        || captures->grid.map_resolution != sparse.grid.map_resolution
        || captures->colour_format != sparse.colour_format
        || captures->depth_format != sparse.depth_format) {
        throw std::runtime_error("free capture atlas does not match its sparse fallback");
    }

    const auto capture_tiles = captures->atlas_capacity();

    lookup.validate(
        brick_source_fingerprint(sparse, regions, captures), registered_tiles + capture_tiles
    );
    lookup.upgrade();

    return lookup.relocate_atlas_tiles(registered_tiles, capture_tiles, sparse_tiles);
}

}  // namespace openrac::lighting
