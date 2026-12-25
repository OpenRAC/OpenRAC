// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Storage for the spatial watershed's link records, kept on disk so large levels fit in memory.

#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>

#include "polaris/enhanced/lighting/probes.h"

namespace openrac::lighting::bake_detail {
struct SpatialLink;

// Scratch storage for link records, with a compact index in global insertion order.
class TiledSpatialLinks {
public:
    // Makes empty storage with tiles `tile_size` wide and a read cache of `cache_bytes`.
    explicit TiledSpatialLinks(double tile_size, std::size_t cache_bytes);
    // Frees the storage.
    ~TiledSpatialLinks();
    TiledSpatialLinks(const TiledSpatialLinks&) = delete;
    TiledSpatialLinks& operator=(const TiledSpatialLinks&) = delete;

    // Adds `link`, stored in the tile of `source`.
    void append(SpatialLink link, Float3 source);
    // Returns link `index`.
    [[nodiscard]] SpatialLink link(unsigned index) const;
    // Returns the number of links.
    [[nodiscard]] std::size_t size() const;
    // Returns the bytes the read cache holds.
    [[nodiscard]] std::size_t cache_capacity() const;
    // Returns the cache size to use for a graph memory budget.
    static std::size_t cache_size(std::uint64_t graph_budget);

private:
    struct Storage;
    std::unique_ptr<Storage> m_storage;  // Tiles, pages and the cache.
};
}  // namespace openrac::lighting::bake_detail
