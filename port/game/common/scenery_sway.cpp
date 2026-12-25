// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// scenery_sway.h: which instances TieProc and ShrubProc sway, and by how much.

#include "game/common/scenery_sway.h"

#include <cstdio>

#include "assets/geometry/shrub.h"
#include "game/common/guest_read.h"

namespace openrac::host {
namespace {

// Past these counts the globals are not a level's (not set up yet).
constexpr std::int32_t kMostClasses = 0x100;
constexpr std::int32_t kMostInstances = 0x10000;

// Both layers' instance records are 0x20 bytes, a shrub's matrix block 0x40.
constexpr std::uint32_t kRecordSize = 0x20;
constexpr std::uint32_t kShrubBlockSize = 0x40;

// One layer's classes as the game's globals give them.
struct Layer {
    std::uint32_t table = 0;   // the class pointers
    std::int32_t classes = 0;  // how many
    std::int32_t count = 0;    // the level's instances
    std::uint32_t blocks = 0;  // their matrix blocks

    // Whether the globals are a level's.
    [[nodiscard]] bool ready() const {
        return table != 0 && classes > 0 && classes <= kMostClasses && count > 0
               && count <= kMostInstances;
    }
};

// Where a class keeps what the wind reads.
struct ClassLayout {
    std::uint32_t mode = 0;     // u16: bits 1 and 2 are the sway mode
    std::uint16_t skip = 0;     // the mode bits that leave the class out
    std::uint32_t count = 0;    // u16: its instances
    std::uint32_t records = 0;  // u32: its first instance record
};

// ShrubProc's class (rac2 0x2E14C4).
constexpr ClassLayout kShrubClass{.mode = 0x14, .skip = 1, .count = 0x16, .records = 0x18};
// TieProc leaves out a class with mode bit 0 or 3 (rac2 0x2F127C).
constexpr std::uint16_t kTieSkip = 9;

// The wind both layers share: the frame counter and the eye, read once a frame.
struct Wind {
    std::span<const std::uint8_t> ram;
    std::uint32_t tick = 0;
    std::array<float, 3> eye{};

    // The lean of the instance whose matrix block is at `block`; none past the wind's reach.
    [[nodiscard]] std::array<float, 2> lean(
        std::uint16_t mode, std::uint32_t block, std::uint32_t phase
    ) const {
        const auto origin = read_guest<std::array<float, 3>>(ram, block + 0x30);

        return assets::rac1::wind_sway(
                   mode, phase, tick, {origin[0] - eye[0], origin[1] - eye[1], origin[2] - eye[2]}
        )
            .value_or(std::array<float, 2>{});
    }
};

// Calls `each(records, number, mode)` for each instance of each class of `layer` that sways, in the
// order the game walks them: `records` is what the class has for its first record.
template <class Each>
void each_swaying(
    std::span<const std::uint8_t> ram, const Layer& layer, const ClassLayout& layout, Each each
) {
    // Each class of the table.
    for (std::uint32_t c = 0; c < static_cast<std::uint32_t>(layer.classes); ++c) {
        const auto cls = read_guest<std::uint32_t>(ram, layer.table + 4 * c);
        const auto mode = read_guest<std::uint16_t>(ram, cls + layout.mode);
        const auto sway = static_cast<std::uint16_t>((mode & 6) >> 1);

        // A class left out is not drawn; bits 1 and 2 clear do not sway it.
        if ((mode & layout.skip) != 0 || sway == 0) {
            continue;
        }

        const std::uint32_t instances = read_guest<std::uint16_t>(ram, cls + layout.count);
        const auto records = read_guest<std::uint32_t>(ram, cls + layout.records);

        // Each instance of the class.
        for (std::uint32_t n = 0; n < instances; ++n) {
            each(records, n, sway);
        }
    }
}

// Gives instance `index` of `layer` its lean, making room for the layer's on the first.
void put(
    std::vector<std::array<float, 2>>& out,
    const Layer& layer,
    std::uint32_t index,
    const std::array<float, 2>& lean
) {
    out.resize(static_cast<std::size_t>(layer.count));

    // A number past the level's instances is no instance of it.
    if (index < out.size()) {
        out[index] = lean;
    }
}

// The ties' leans.
std::vector<std::array<float, 2>> tie_sway(
    const Wind& wind, const SwayAddresses& a, const TieSwayLayout& ties
) {
    const auto ram = wind.ram;
    const Layer layer{
        a.tie_classes,
        read_guest<std::int32_t>(ram, a.tie_globals),
        read_guest<std::int32_t>(ram, a.tie_globals + 0x10),
        read_guest<std::uint32_t>(ram, a.tie_globals + 0xC),
    };
    std::vector<std::array<float, 2>> out;

    // No globals, or not a level's: nothing sways.
    if (a.tie_globals == 0 || !layer.ready()) {
        return out;
    }

    const auto first = read_guest<std::uint32_t>(ram, a.tie_globals + 4);
    const ClassLayout layout{ties.mode, kTieSkip, ties.count, ties.records};

    each_swaying(ram, layer, layout, [&](std::uint32_t records, std::uint32_t n, auto mode) {
        const std::uint32_t record =
            (ties.records_by_number ? first + kRecordSize * records : records) + kRecordSize * n;

        // Ratchet & Clank's phase is bits 9 to 17 of the block's address (0x2366E8). The later
        // games kept that code but no longer load the address, so all their ties lean together: the
        // register holds the first word of a VIF packet, whose bits 9 to 17 are 0 (rac2 0x2F120C).
        if (ties.block_pointers) {
            const auto block = read_guest<std::uint32_t>(ram, record + 0x10);
            const std::uint32_t index = (block - layer.blocks) / ties.block_size;

            put(out, layer, index, wind.lean(mode, block, (block >> 9) & 0x1FF));
        } else {
            const std::uint32_t index = read_guest<std::uint16_t>(ram, record + 0x12);

            put(out, layer, index, wind.lean(mode, layer.blocks + ties.block_size * index, 0));
        }
    });

    return out;
}

// The shrubs' leans.
std::vector<std::array<float, 2>> shrub_sway(const Wind& wind, const SwayAddresses& a) {
    const auto ram = wind.ram;
    const Layer layer{
        a.shrub_classes,
        read_guest<std::int32_t>(ram, a.shrub_globals),
        read_guest<std::int32_t>(ram, a.shrub_globals + 4),
        read_guest<std::uint32_t>(ram, a.shrub_globals + 0x10),
    };
    std::vector<std::array<float, 2>> out;

    // No globals, or not a level's: nothing sways.
    if (a.shrub_globals == 0 || !layer.ready()) {
        return out;
    }

    each_swaying(ram, layer, kShrubClass, [&](std::uint32_t records, std::uint32_t n, auto mode) {
        const std::uint32_t index =
            read_guest<std::uint16_t>(ram, records + kRecordSize * n + 0x18);
        const std::uint32_t block = layer.blocks + kShrubBlockSize * index;

        // A shrub's phase is its block's address.
        put(out, layer, index, wind.lean(mode, block, block));
    });

    return out;
}

}  // namespace

std::array<std::vector<std::array<float, 2>>, 2> scenery_sway(
    std::span<const std::uint8_t> ram, const SwayAddresses& a, const TieSwayLayout& ties
) {
    const Wind wind{
        ram, read_guest<std::uint32_t>(ram, a.frames), read_guest<std::array<float, 3>>(ram, a.eye)
    };

    return {tie_sway(wind, a, ties), shrub_sway(wind, a)};
}

}  // namespace openrac::host
