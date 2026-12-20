// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The scene shader slots that LevelScene and the shader recipes share.
#pragma once
#include <array>
#include <utility>

namespace openrac::scene {
// The slots with a form for the game's own light alone, each with that form's slot: the cheaper
// probe light, the batch, the three colour variants, the static blended pass, both probe fallbacks.
inline constexpr std::array<std::pair<unsigned, unsigned>, 8> kGameLightSlots = {
    {{3, 25}, {8, 26}, {10, 27}, {11, 28}, {12, 29}, {16, 30}, {23, 31}, {24, 32}}
};
// How many slots scene_shader_recipes fills at most.
inline constexpr unsigned kSceneShaderSlots = 33;
}  // namespace openrac::scene
