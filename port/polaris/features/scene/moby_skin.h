// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Skins: a moby of the level drawn as another model (from another level or game) while the game
// runs its own class's logic. The editor's pack writes them beside the level's placements
// (OpenRAC Editor's openrac/tools/skins.py): skins.json names each moby by its spawn id and class, the model
// (a skinned .glb with its own animations, read as a prop's is: load_model and load_prop_rig), the
// scale its own is multiplied by, and which of the model's animations plays for each of the
// class's sequences. Only what is drawn changes: the game, its collision and its logic never see a
// skin.

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include "polaris/features/scene/level.h"
#include "polaris/features/scene/prop_rig.h"

namespace openrac::scene {

// One moby's skin: the model drawn in its place and how it is animated.
struct MobySkin {
    std::uint32_t model = 0;  // in the level's models
    // The model's skeleton and animations.
    PropRig rig;
    // What the model's own scale is multiplied by.
    float scale = 1.0f;
    // The rig's animation for each of the class's sequences; -1 (or none): the same number when
    // the rig has it, else its first.
    std::vector<int> animations;
    // The class of the moby it is for, -1 for any: a moby the game makes while it runs has spawn id
    // 0 in Up Your Arsenal, as a placed one may.
    int class_id = -1;
};

// A level's skins and the clocks of the mobys drawn with them.
struct MobySkins {
    // Each skinned moby's skin, by its spawn id.
    std::unordered_map<int, MobySkin> by_spawn_id;

    // How long each drawn moby has been in its sequence, by its address: the skin's animation
    // plays from the start when the class's sequence changes.
    struct Clock {
        int sequence = -1;        // The class's sequence the clock is timing, -1 before the first.
        std::uint32_t ticks = 0;  // Ticks since that sequence began.
    };

    // Each drawn moby's clock, by its address.
    std::unordered_map<std::uint32_t, Clock> clocks;

    // Returns true when the level has no skins.
    bool empty() const { return by_spawn_id.empty(); }
};

// Reads `file` (skins.json; its models by paths relative to its folder, inside it) into `out`,
// the models into `level`. False with the reason in `error` when the file is broken; a model that
// cannot be read or has no skeleton leaves its moby drawn as its class, with the reason in
// `warnings`.
bool load_moby_skins(
    const std::filesystem::path& file,
    LevelData& level,
    MobySkins& out,
    std::string& error,
    std::vector<std::string>& warnings
);

// Returns the skin of the moby with spawn id `spawn_id` (-1 for none) and class `class_id`, or null.
const MobySkin* moby_skin(const MobySkins& skins, int spawn_id, int class_id);

// The rig's animation that plays while the class plays `sequence`.
int moby_skin_animation(const MobySkin& skin, int sequence);

// Seconds into that animation for the moby at `address`, at the game's 60 ticks a second: one tick
// later than the last call for the same moby, or 0 when its sequence changed. Called once a tick.
float moby_skin_seconds(MobySkins& skins, std::uint32_t address, int sequence);

}  // namespace openrac::scene
