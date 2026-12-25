// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A special item's receiving motion, read from the player's disc: the actors of the scene where
// the hero receives it, each a model with a pose per frame. The frontend loads the clips and
// replays them at an Infobot pickup spot.

#pragma once
#include <cstdint>
#include <map>
#include <vector>

#include "polaris/core/math.h"

namespace openrac::scene {
// One actor's place and joint pose at one frame of the clip.
struct SpecialActorFrame {
    renderer::Vec3 position{};         // Where the actor stands, in game units.
    std::vector<renderer::Mat4> pose;  // One matrix per joint.
};

// One actor of the clip: the model drawn and its frames.
struct SpecialActor {
    std::uint32_t model = 0;                // The model's index in the loaded level.
    float scale = 1;                        // The size the model is drawn at.
    std::vector<SpecialActorFrame> frames;  // One per frame of the clip.
};

// One item's receiving motion, with what is needed to turn and place it at a pickup spot.
struct SpecialClip {
    float fps = 25, duration = 0, yaw = 0;  // Frames a second, length in seconds, hero's yaw.
    renderer::Mat4 upright = renderer::identity();  // Undoes the hero's first-frame turn.
    renderer::Vec3 origin{};                        // The hero's first position.
    std::vector<SpecialActor> actors;               // The hero first, then the others.
};
}  // namespace openrac::scene
