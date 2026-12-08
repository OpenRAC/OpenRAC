// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game versions' world profiles (profile.h): RAC1 PAL and NTSC-U, which differ in frame height
// and Y ratio and share RAC1's constants. Any other game, and RAC1 NTSC-J, has none yet.

#include "renderer/world/profile.h"

namespace openrac::renderer::world {

std::optional<WorldProfile> world_profile(assets::Game game, assets::Region region) {
    // Only RAC1's world constants are known so far.
    if (game != assets::Game::Rac1) {
        return std::nullopt;  // not known yet
    }

    // The frame size and Y ratio differ by region; NTSC-J has no measured profile yet.
    switch (region) {
        case assets::Region::Pal:
            return WorldProfile{kRac1Constants, 512.0f, 448.0f, 0.756f};
        case assets::Region::NtscU:
            return WorldProfile{kRac1Constants, 512.0f, 416.0f, 0.775f};
        case assets::Region::NtscJ:
            return std::nullopt;
    }

    return std::nullopt;
}

std::optional<WorldProfile> world_profile(const assets::GameVersion& version) {
    return world_profile(version.game, version.region);
}

}  // namespace openrac::renderer::world
