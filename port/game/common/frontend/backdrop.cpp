// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Scenery for a menu that owns no world camera. The flat image remains valid until the first
// complete read, and the menu's own models stay in its 2D path with their own cameras.

#include "game/common/frontend/backdrop.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <exception>
#include <fstream>
#include <optional>
#include <utility>

#include "assets/version.h"
#include "frontend.h"
#include "game/common/frontend/state.h"
#include "game/common/settings.h"
#include "openrac/frame.h"
#include "openrac/game_host.h"

namespace openrac::frontend {

namespace {

// Validate the first sector of the original gameplay file before touching the current picture.
std::optional<assets::LevelSettings> backdrop_settings(const scene::LevelData& level) {
    assets::Game game{};

    // Do not borrow a similarly numbered map from another game.
    if (!openrac_game.game || !openrac_game.serial || level.game != openrac_game.game
        || !assets::game_of_serial(openrac_game.serial, game)
        || level.instances[static_cast<std::size_t>(scene::Layer::Terrain)].empty()) {
        return {};
    }

    // The settings are in the first sector. A short or older export keeps the flat image.
    std::ifstream file(level.dir / "bake-inputs/gameplay.bin", std::ios::binary);
    std::array<std::uint8_t, 2048> bytes{};

    if (!file.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) {
        return {};
    }

    try {
        const auto air = assets::read_level_settings({game, assets::ByteView(bytes)});

        // Bad depths would make the fog slope undefined.
        if (air.fog_far > air.fog_near && std::isfinite(air.fog_far) && std::isfinite(air.fog_near)
            && std::isfinite(air.fog_far_intensity) && std::isfinite(air.fog_near_intensity)) {
            return air;
        }
    } catch (const assets::AssetError&) {
        return {};
    }

    return {};
}

}  // namespace

BackdropRead read_backdrop(
    const std::filesystem::path& dir,
    const scene::LevelLoadOptions& options,
    host::GameProfile::LevelGeometryPreparer prepare
) {
    try {
        auto level = std::make_unique<scene::LevelData>();
        std::string error;

        // No exported map is an ordinary state for a newly installed game.
        if (!scene::load_level(dir, *level, error, options)) {
            return {};
        }

        const auto air = backdrop_settings(*level);

        // The menu cannot fill in missing settings from its own program.
        if (!air) {
            return {};
        }

        // The level's program is not running to supply its dynamic scenery.
        if (prepare) {
            prepare(*level);
        }

        return {std::move(level), *air};
    } catch (...) {
        // A broken export or a failed allocation should not end a lobby session.
        return {};
    }
}

MapRead Backdrop::poll(int number) {
    // Never replace an unfinished future. Its destructor would wait on the lobby thread.
    if (pending.valid()) {
        if (pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return MapRead::Waiting;
        }

        auto result = pending.get();

        // Discard a read that no longer matches the menu or the installed mods.
        if (reading == number && number >= 0) {
            // Check the level number in the manifest as well as the folder name.
            if (!result.level || result.level->level != number) {
                return MapRead::Missing;
            }

            next = std::move(result.level);
            next_air = result.air;
            return MapRead::Ready;
        }
    }

    // A negative request only collects a discarded read.
    if (number >= 0) {
        reading = number;

        try {
            pending = start_backdrop_read(number);
        } catch (const std::exception&) {
            // Refusing another worker under memory pressure leaves the flat picture available.
            return MapRead::Missing;
        }
    }

    return MapRead::Waiting;
}

host::GameState Backdrop::camera() const {
    host::GameState state;
    renderer::Vec3 target{};
    auto& eye = state.camera_position;

    openrac_game_front_end->backdrop_camera(
        cycle.level, cycle.elapsed / BackdropCycle::kSeconds, eye.data(), target.data()
    );
    state.forward =
        renderer::normalize({target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]});
    state.left = renderer::normalize(renderer::cross({0, 0, 1}, state.forward));
    state.up = renderer::cross(state.forward, state.left);
    // A square-pixel 4:3 lens. The window opens it horizontally on wider displays.
    state.tan_half_fov_y = 0.5f;
    state.tan_half_fov_x = state.tan_half_fov_y * 4 / 3;
    state.sky_tick =
        static_cast<std::uint32_t>(cycle.elapsed * static_cast<float>(openrac_game.tick_rate));
    state.background_colour.emplace();

    // Both colours are display bytes. The file already has the view's raw fog depths and F.
    for (std::size_t i = 0; i < state.fog_colour.size(); ++i) {
        state.fog_colour[i] = static_cast<float>(air.fog_rgb[i]) / 255;
        (*state.background_colour)[i] = static_cast<float>(air.background_rgb[i]) / 255;
    }

    state.fog_near = air.fog_near;
    state.fog_far = air.fog_far;
    state.fog_near_f = air.fog_near_intensity;
    state.fog_far_f = air.fog_far_intensity;

    return state;
}

void Backdrop::advance(int first, int last, int selected, float seconds) {
    // Never upload a mesh from a previous set of mods.
    if (generation != openrac_game_mods_generation) {
        next.reset();
        reading = -1;
        cycle = {};
        generation = openrac_game_mods_generation;
    }

    requested = true;
    drawing = false;
    bool wanted = false;

    const auto request = [&](int level) {
        wanted = true;

        // Hold a successful read through the fade, unless the choice changes again.
        if (next && next->level == level) {
            return MapRead::Ready;
        }

        next.reset();
        return poll(level);
    };
    const float dt = 1.0f / static_cast<float>(openrac_game.tick_rate);

    cycle.advance(first, last, selected, dt, request);

    // A player may return to the current map while another one is loading.
    if (!wanted) {
        next.reset();
        (void)poll(-1);
    }

    // A ready map becomes current only once the old one is dark.
    if (next && cycle.level == next->level) {
        air = next_air;
    }

    // A pinned photograph does not depend on the speed of the read.
    if (seconds >= 0 && selected == cycle.level && selected >= 0) {
        cycle.elapsed = std::min(seconds, BackdropCycle::kSeconds);
        cycle.light = BackdropCycle::kFade;
    }
}

void recorder::backdrop(int first, int last, int selected, float seconds) {
    // Missing data, low memory and replay all leave the original 2D path alone.
    if (!g || !drawing() || !settings::get().show_map_backdrop() || !openrac_game_front_end
        || !openrac_game_front_end->backdrop_camera || first < 0 || last < first
        || last - first >= 64 || (selected >= 0 && (selected < first || selected > last))
        || !g->render.profile->level_is_menus(openrac_game_loaded_overlay())) {
        return;
    }

    auto& menu = g->backdrop;

    // Several lists may belong to one presentation. Advance the camera just once.
    if (!menu.requested) {
        menu.advance(first, last, selected, seconds);
    }

    // No usable selection yet. The menu already has its normal picture.
    if (menu.cycle.level < 0) {
        return;
    }

    menu.drawing = true;
    const auto& rgb = menu.air.background_rgb;

    // Clear the flat image under uncovered sky before the menu starts drawing its panels.
    const auto channel = [&](std::size_t i) {
        return static_cast<std::uint32_t>(std::clamp(rgb[i], 0, 255));
    };

    clear(
        channel(0) | (channel(1) << 8u) | (channel(2) << 16u),
        static_cast<unsigned>(OPENRAC_CLEAR_COLOUR) | static_cast<unsigned>(OPENRAC_CLEAR_DEPTH)
    );
    openrac_frame_world(kLevelLayers);
    // Only the scenery fades and darkens: the panels are glass, and their text has to stay
    // readable over a bright sky. The native blend uses 128 for full opacity.
    constexpr float kVeil = 0.45f;
    const float shade = kVeil + (1.0f - kVeil) * menu.cycle.shade();
    const auto alpha = static_cast<std::uint32_t>(std::lround(128 * shade));
    fill(
        nullptr,
        alpha << 24u,
        static_cast<unsigned>(OPENRAC_BLEND_MIX) | static_cast<unsigned>(OPENRAC_PICTURE_WHOLE)
    );
}

void begin_backdrop_tick(int level) {
    auto& menu = g->backdrop;

    // Leave unrelated games and inactive menus alone.
    if (!menu.requested && !menu.drawing && !menu.pending.valid() && !menu.cycle.missing) {
        return;
    }

    // The menu must renew its request on every tick, even if the overlay stays loaded.
    if (!std::exchange(menu.requested, false) || !g->render.profile->level_is_menus(level)) {
        menu.drawing = false;
        menu.reading = -1;
        menu.next.reset();
        menu.cycle = {};
        (void)menu.poll(-1);
    }
}

}  // namespace openrac::frontend
