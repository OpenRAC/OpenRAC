// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The last displayed pose of each object, keyed by its identity, so motion vectors can be drawn
// from where an object was a frame ago.

#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>

#include "polaris/features/scene/level.h"

namespace openrac::enhanced::fsr3_detail {
// Last displayed object poses, retaining nodes only while their identities remain present.
class ObjectHistory {
public:
    // What an update added and removed.
    struct Changes {
        // Entries added, and entries removed.
        std::size_t inserted = 0, erased = 0;
    };

    // Records the frame's `instances`, dropping those no longer present.
    Changes update(std::span<const scene::Instance> instances, bool deformation_active);
    // Returns the last pose of `identity`; null when it has none.
    const scene::Instance* find(std::uint64_t identity) const;

    // Forgets every pose.
    void clear() { m_entries.clear(); }

    // Returns the number of poses kept.
    std::size_t size() const { return m_entries.size(); }

private:
    // One kept pose.
    struct Entry {
        // Copies `source`; it floats on water only when `deformation_active`.
        Entry(const scene::Instance& source, bool deformation_active) : instance(source) {
            instance.floats_on_water = source.floats_on_water && deformation_active;
        }

        scene::Instance instance;  // The pose.
        bool mark = false;         // Mark of the last update that saw it.
    };

    // Poses by identity.
    std::unordered_map<std::uint64_t, Entry> m_entries;
    bool m_mark = false;  // Mark of the current update.
};
}  // namespace openrac::enhanced::fsr3_detail
