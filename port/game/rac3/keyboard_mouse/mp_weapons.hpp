// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Up Your Arsenal's weapon keys in multiplayer. The number keys take the weapons in the order of
// the match's Quick Select ring (its weapon page, from the top clockwise), the wheel steps round
// that ring to the next weapon the player has, Last weapon goes back to the one before. Each is
// equipped through the game's own equip by id, which does nothing for a weapon the player lacks
// (mouse_cameras.h). Pure, for the tests.

#pragma once

#include <array>
#include <cstdint>

#include "game/common/keyboard_mouse/core.hpp"
#include "game/common/keyboard_mouse/direct.hpp"

namespace kbm3 {

// The match's ring, weapon page, slot 0 at the top going clockwise (as Horizon's libuya lists it):
// N60, Gravity Bomb, Rocket, Lava Gun, Blitz, Mine, Flux, Morph-o-Ray, by the game's gadget ids.
inline constexpr std::array<std::int32_t, kbm::kQuickSelectSlots> kMpRing =
    {1, 5, 4, 7, 2, 6, 3, 9};

// The base id of gadget `id`: an upgraded weapon (16 N60 to 22 Lava, 23 Morph) as its first form.
inline std::int32_t mp_base(std::int32_t id) {
    // Upgraded forms follow the first ones, all but the Morph-o-Ray's in the same order.
    if (id >= 16 && id <= 22) {
        return id - 15;
    }

    return id == 23 ? 9 : id;
}

// Whether `id` is a weapon of the match's ring.
inline bool in_mp_ring(std::int32_t id) {
    // One of the ring's eight.
    for (const std::int32_t w : kMpRing) {
        if (w == id) {
            return true;
        }
    }

    return false;
}

// The weapon keys pressed in tick `t` (at tick `tick`), with `held` in the player's hand (0 for
// none: with a flag, in a vehicle) and `last` the weapon held last, which the wheel goes back to
// from the wrench: asks `equip(id)` for the weapon they name, which returns whether the player has
// it and took it. The wheel goes on round the ring past weapons the player lacks. With nothing in
// hand the keys take nothing.
template <class Equip>
void mp_weapon_keys(
    kbm::WeaponKeys& keys,
    const kbm::Bindings& binds,
    const kbm::TickInput& t,
    std::int32_t held,
    std::int32_t last,
    std::uint32_t tick,
    Equip equip
) {
    const std::int32_t base = mp_base(held);

    // Nothing in hand: no weapon to change from.
    if (base == 0) {
        return;
    }

    std::int32_t item = keys.pick(binds, t, kMpRing, base, tick);

    // Last weapon can name the wrench or a gadget: only the ring's weapons are taken.
    if (item == 0 || !in_mp_ring(item)) {
        return;
    }

    const int step = kbm::pressed_now(binds, t, kbm::Action::WeaponNext)   ? 1
                     : kbm::pressed_now(binds, t, kbm::Action::WeaponPrev) ? -1
                                                                           : 0;
    bool number = false;

    // Whether a number key named the weapon (it is not stepped past).
    for (int n = 0; n < kbm::kQuickSelectSlots; ++n) {
        number = number
                 || kbm::pressed_now(
                     binds, t, static_cast<kbm::Action>(static_cast<int>(kbm::Action::Weapon1) + n)
                 );
    }

    // From the wrench the wheel first takes the last weapon out again.
    if (!number && step != 0 && !in_mp_ring(base) && in_mp_ring(mp_base(last))
        && !keys.asking(base, tick)) {
        item = mp_base(last);
    }

    // The wheel steps on past weapons the player lacks, once round the ring at most.
    for (int tries = 0; tries < kbm::kQuickSelectSlots; ++tries) {
        // The weapon taken: the keys note it.
        if (equip(item)) {
            keys.asked_for(item, tick);
            return;
        }

        // A number key or Last weapon names one weapon only.
        if (number || step == 0) {
            return;
        }

        item = kbm::cycle_item(kMpRing, item, step);

        // Round to the one in hand: nothing else to take, unless he is on his way to another.
        if (item == base && !keys.asking(base, tick)) {
            return;
        }
    }
}

}  // namespace kbm3
