// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The tables that find a pipeline or a descriptor set by its key (PipelineTable, DescriptorCache).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <volk.h>

#include "polaris/backends/vulkan/pipelines/vk_pipelines_internal.h"
#include "polaris/backends/vulkan/vk_internal.h"

namespace openrac::vk::detail {

namespace {

// The finaliser of SplitMix64 (documented: Steele, Lea and Flood's SplitMix), which spreads FNV's
// weak low bits over the whole word before they pick a slot.
constexpr std::uint64_t kMixFirst = 0xBF58476D1CE4E5B9u;
constexpr std::uint64_t kMixSecond = 0x94D049BB133111EBu;
constexpr int kMixShiftFirst = 30;
constexpr int kMixShiftSecond = 27;
constexpr int kMixShiftLast = 31;

// The slots PipelineTable starts with, a power of two.
constexpr std::size_t kFirstSlots = 64;

}  // namespace

std::uint64_t hash_words(std::span<const std::uint64_t> words) {
    std::uint64_t hash = kFnvBasis;

    // FNV-1a a word at a time rather than a byte: a key is read once a draw.
    for (const std::uint64_t word : words) {
        hash = (hash ^ word) * kFnvPrime;
    }

    hash = (hash ^ (hash >> kMixShiftFirst)) * kMixFirst;
    hash = (hash ^ (hash >> kMixShiftSecond)) * kMixSecond;

    return hash ^ (hash >> kMixShiftLast);
}

std::uint64_t hash_key(const PipelineKey& key) {
    constexpr std::size_t kWords = sizeof(PipelineKey) / sizeof(std::uint64_t);
    std::array<std::uint64_t, kWords> words{};

    std::memcpy(words.data(), &key, sizeof key);
    return hash_words(words);
}

std::size_t PipelineTable::find_index(const PipelineKey& key, std::uint64_t hash) const {
    // Nothing made yet.
    if (m_slots.empty()) {
        return kNone;
    }

    const std::size_t mask = m_slots.size() - 1;

    // Linear probing from the hash's slot; a free slot ends the search, and the table is never
    // more than half full, so one is always reached.
    for (std::size_t at = hash & mask;; at = (at + 1) & mask) {
        const std::uint32_t slot = m_slots[at];

        // A free slot: the key was never added.
        if (slot == 0) {
            return kNone;
        }

        const std::size_t index = slot - 1;

        // A hash match is only a candidate: the whole key decides, so a collision never returns
        // another key's pipeline.
        if (m_hashes[index] == hash && same_key(m_entries[index].first, key)) {
            return index;
        }
    }
}

const VkPipeline* PipelineTable::find(const PipelineKey& key, std::uint64_t hash) const {
    const std::size_t index = find_index(key, hash);

    return index != kNone ? &m_entries[index].second : nullptr;
}

const VkPipeline* PipelineTable::find_reference(const std::string& key) const {
    const auto found = m_reference.find(key);

    return found != m_reference.end() ? &m_entries[found->second].second : nullptr;
}

void PipelineTable::insert(const PipelineKey& key, std::uint64_t hash, VkPipeline pipeline) {
    m_entries.emplace_back(key, pipeline);
    m_hashes.push_back(hash);

    // The slots are kept at least twice the entries, so a probe meets a free slot soon.
    if (m_entries.size() * 2 > m_slots.size()) {
        rebuild();
        return;
    }

    const std::size_t index = m_entries.size() - 1;

    place(index, hash);
    m_reference.emplace(
        std::string(reinterpret_cast<const char*>(&m_entries[index].first), sizeof key), index
    );
}

VkPipeline PipelineTable::replace(const PipelineKey& key, std::uint64_t hash, VkPipeline pipeline) {
    const std::size_t index = find_index(key, hash);

    // Never made: nothing to replace. Both indexes name the entry, so both find the new one.
    return index != kNone ? std::exchange(m_entries[index].second, pipeline) : VK_NULL_HANDLE;
}

void PipelineTable::rename_program(std::uint64_t from, std::uint64_t to) {
    bool changed = false;

    // Hand each pipeline of the old program serial to the new one.
    for (auto& [key, pipeline] : m_entries) {
        // Only the deleted owner's immutable pipelines change ownership.
        if (key.program == from) {
            key.program = to;
            changed = true;
        }
    }

    // Compute-only and never-drawn programs have no graphics keys to reindex.
    if (changed) {
        rebuild();
    }
}

void PipelineTable::place(std::size_t index, std::uint64_t hash) {
    const std::size_t mask = m_slots.size() - 1;
    std::size_t at = hash & mask;

    // The first free slot from the hash's.
    while (m_slots[at] != 0) {
        at = (at + 1) & mask;
    }

    m_slots[at] = static_cast<std::uint32_t>(index + 1);
}

void PipelineTable::rebuild() {
    std::size_t slots = kFirstSlots;

    // The smallest power of two at least twice the entries.
    while (slots < m_entries.size() * 2) {
        slots *= 2;
    }

    m_slots.assign(slots, 0);
    m_hashes.resize(m_entries.size());
    m_reference.clear();

    // Each entry into both indexes again.
    for (std::size_t index = 0; index < m_entries.size(); ++index) {
        const PipelineKey& key = m_entries[index].first;

        m_hashes[index] = hash_key(key);
        place(index, m_hashes[index]);
        m_reference.emplace(std::string(reinterpret_cast<const char*>(&key), sizeof key), index);
    }
}

// ---- A program's descriptor sets by key ----

void DescriptorCache::clear() {
    words.clear();
    items.clear();
    slots.fill(0);
}

VkDescriptorSet DescriptorCache::find(
    std::span<const std::uint64_t> key, std::uint64_t hash
) const {
    constexpr std::size_t kMask = kSlots - 1;

    // Linear probing from the hash's slot; at most half the slots are full, so one is free.
    for (std::size_t at = hash & kMask;; at = (at + 1) & kMask) {
        const std::uint16_t slot = slots[at];

        // A free slot: no set has this key.
        if (slot == 0) {
            return VK_NULL_HANDLE;
        }

        const Item& item = items[slot - 1u];
        const std::span<const std::uint64_t> held(words.data() + item.at, item.size);

        // The hash picks candidates; the key's words decide.
        if (item.hash == hash && std::ranges::equal(held, key)) {
            return item.set;
        }
    }
}

void DescriptorCache::insert(
    std::span<const std::uint64_t> key, std::uint64_t hash, VkDescriptorSet set
) {
    // Full: the reference path stops keeping sets at the same count.
    if (items.size() >= kCapacity) {
        return;
    }

    constexpr std::size_t kMask = kSlots - 1;
    std::size_t at = hash & kMask;

    // The first free slot from the hash's.
    while (slots[at] != 0) {
        at = (at + 1) & kMask;
    }

    items.push_back(
        {hash,
         static_cast<std::uint32_t>(words.size()),
         static_cast<std::uint32_t>(key.size()),
         set}
    );
    words.insert(words.end(), key.begin(), key.end());
    slots[at] = static_cast<std::uint16_t>(items.size());
}

}  // namespace openrac::vk::detail
