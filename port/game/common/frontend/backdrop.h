// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// One optional menu world. Only the game thread handles its pending read and camera.

#pragma once

#include <filesystem>
#include <future>
#include <memory>

#include "assets/world/gameplay.h"
#include "game/common/frontend/backdrop_cycle.h"
#include "game/common/profile.h"
#include "polaris/features/scene/level.h"

namespace openrac::frontend {

// One completed menu read. An empty scene leaves the menu's own picture in place.
struct BackdropRead {
    std::unique_ptr<scene::LevelData> level;  // Valid scenery, or none.
    assets::LevelSettings air{};              // The map's own fog and background.
};

// Starts a menu read using the same sources as a flight between levels. Its future is separate
// so a match starting during a menu read never waits on the abandoned read.
[[nodiscard]] std::future<BackdropRead> start_backdrop_read(int number);

// Reads scenery and its atmosphere on a worker, without access to the menu's state.
[[nodiscard]] BackdropRead read_backdrop(
    const std::filesystem::path& dir,
    const scene::LevelLoadOptions& options,
    host::GameProfile::LevelGeometryPreparer prepare
);

// A second scene lives only from the start of a read to the end of the fade.
struct Backdrop {
    BackdropCycle cycle;                     // Path clock and missing levels this visit.
    std::unique_ptr<scene::LevelData> next;  // Read successfully, still to be uploaded.
    std::future<BackdropRead> pending;       // At most one outstanding disk read.
    int reading = -1;                        // Invalidated on a change of mods.
    assets::LevelSettings next_air{};        // Fog and background accompanying that read.
    assets::LevelSettings air{};             // The current level's settings.
    bool requested = false;                  // The menu asked for a backdrop this tick.
    bool drawing = false;                    // The menu submitted a world this tick.
    unsigned generation = 0;                 // Mods the levels were read with.

    // Takes a completed read only for the current choice. Never waits on the disk.
    [[nodiscard]] MapRead poll(int number);

    // Handles selection changes and read-ahead once per tick, even for several display lists.
    void advance(int first, int last, int selected, float seconds);

    // Captures the drawn map's view without reading the menu program's view context.
    [[nodiscard]] host::GameState camera() const;
};

// Ends a menu request at the tick boundary. No request restores the game's world.
void begin_backdrop_tick(int level);

}  // namespace openrac::frontend
