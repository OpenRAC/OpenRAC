// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The scenery of a tick: what the game leaves out, where it moved it, and the log of both.

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/log.h"
#include "common/profiler.h"
#include "common/stats.h"
#include "game/common/frontend/frame_internal.h"
#include "game/common/frontend/scenery_capture.h"
#include "game/common/frontend/state.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "polaris/features/scene/level_renderer.h"

#ifdef OPENRAC_LIGHT_AUTHORING
#include "polaris/enhanced/lighting/object_lights.h"
#endif

namespace openrac::frontend {

std::optional<std::vector<host::ShrubDraw>> shrub_draws(
    std::span<const std::uint8_t> ram, bool world_ran
) {
    // At any other draw distance setting the shrubs take their own distances: an empty choice.
    if (!settings::get().original_draw_distance()) {
        return std::vector<host::ShrubDraw>{};
    }

    // A tick whose world did not run keeps the last tick's choice.
    if (!world_ran) {
        return std::nullopt;
    }

    // The choice read while the world renderers ran is the one used.
    if (g->world_shrubs) {
        return g->world_shrubs;
    }

    const profiling::Zone trace("Shrub draws");

    return g->render.profile->shrub_draws(ram, openrac_game_loaded_overlay());
}

namespace {

// Logs, once a level, which visibility the scenery culls of `result` use (`mask_read`: the
// occlusion mask) and the caps they read, for a player's log.
void log_scenery_culls(
    const scene::GameScenery& result, bool mask_read, std::uint32_t tie_cap, float shrub_cap
) {
    // Once a level: which visibility the culls use and the caps they read, for a player's log.
    static int logged_level = -100;

    // Logged once each level.
    if (logged_level != g->loaded) {
        logged_level = g->loaded;
        log::info(
            "level {}: scenery culls from the game's records: occlusion mask {}, {} ties, {} "
            "shrubs, {} terrain fragments; caps {} (ties) and {:.0f} (shrubs); draw distance {}",
            g->loaded,
            mask_read ? "read" : "unavailable",
            result.tie_hidden.size(),
            result.shrub_hidden.size(),
            result.terrain_occlusion.size(),
            tie_cap,
            shrub_cap,
            settings::get().draw_distance == 0 ? std::string("Unlimited")
                                               : std::format("{}%", settings::get().draw_distance)
        );
    }
}

// Logs what the scenery culls of `result` leave out, every 100 ticks while OPENRAC_SCENERY_LOG is
// on; `mask`: the occlusion mask read, if any.
void log_scenery_left_out(
    const scene::GameScenery& result,
    const std::optional<scene::Pvs::Mask>& mask,
    std::uint32_t tie_cap,
    float shrub_cap
) {
    // OPENRAC_SCENERY_LOG: what the culls above leave out, every 100 ticks.
    static const bool& scenery_log = stats::probe(
        "OPENRAC_SCENERY_LOG", "the ties, shrubs and terrain the game's culls leave out"
    );

    // Each 100 ticks, while the switch is on.
    if (scenery_log && g->index % 100 == 0) {
        const auto out = [](const std::vector<std::uint8_t>& v) {
            return std::count_if(v.begin(), v.end(), [](std::uint8_t b) { return b != 0; });
        };
        std::size_t seen_bits = 0;
        std::size_t terrain_seen = 0;

        // The bits the mask leaves visible.
        if (mask) {
            // Each byte's set bits.
            for (const std::uint8_t b : *mask) {
                seen_bits += static_cast<std::size_t>(std::popcount(b));
            }
        }

        // A terrain fragment is drawn when the mask shows it and it is not too far.
        for (std::size_t i = 0; i < result.terrain_occlusion.size(); ++i) {
            terrain_seen += (!mask || scene::Pvs::visible(*mask, result.terrain_occlusion[i]))
                                    && !(i < result.terrain_far.size() && result.terrain_far[i])
                                ? 1
                                : 0;
        }

        log::info(
            "scenery {}: mask {} of 1024 bits; ties {} of {} left out; shrubs {} of {} left out; "
            "terrain {} of {} fragments drawn; caps {} and {:.0f}; draw distance {}%",
            g->index,
            seen_bits,
            out(result.tie_hidden),
            result.tie_hidden.size(),
            out(result.shrub_hidden),
            result.shrub_hidden.size(),
            terrain_seen,
            result.terrain_occlusion.size(),
            tie_cap,
            shrub_cap,
            settings::get().draw_distance
        );
    }
}

}  // namespace

std::optional<scene::GameScenery> scenery_matrices(
    std::span<const std::uint8_t> ram, bool world_ran, const host::GameState& state
) {
    const auto words = g->render.profile->scenery_matrices();

    // The world did not run: the last tick's scenery stays.
    if (!world_ran) {
        return std::nullopt;
    }

    auto sway = g->render.profile->scenery_sway(ram, openrac_game_loaded_overlay());

    // A game that never moves its scenery gives the wind alone, when anything sways.
    if (words[0] == 0 && words[1] == 0) {
        // No sway and no moves: nothing to give.
        if (sway[0].empty() && sway[1].empty()) {
            return std::nullopt;
        }

        scene::GameScenery swaying;

        swaying.sway = std::move(sway);
        return swaying;
    }

    auto captured = capture_scenery(
        ram,
        words,
        state,
        settings::get().draw_distance_scale(),
        {g->render.level.instances[static_cast<std::size_t>(scene::Layer::Ties)].size(),
         g->render.level.instances[static_cast<std::size_t>(scene::Layer::Shrubs)].size()},
        g->render.profile->scenery_matrices_level(),
        g->render.profile->tie_cap_after_records(),
        {g->render.level.tie_classes, g->render.profile->game_distance_ties()}
    );

    hide_near_terrain(
        captured.scenery, g->render.profile->near_terrain(), g->loaded, state.camera_position
    );

    const auto& result = captured.scenery;
    const std::uint32_t tie_cap = captured.tie_cap;
    const float shrub_cap = captured.shrub_cap;
    std::optional<scene::Pvs::Mask> mask;

    // A game whose profile names an occlusion mask culls by it.
    if (occlusion_address() != 0) {
        // A mask past the end of the game's memory is not read.
        if (const gaddr m = occlusion_in_ram(); m + sizeof(scene::Pvs::Mask) <= ram.size()) {
            mask.emplace();
            std::memcpy(mask->data(), ram.data() + m, mask->size());
        }
    }

    log_scenery_culls(result, mask.has_value(), tie_cap, shrub_cap);
    log_scenery_left_out(result, mask, tie_cap, shrub_cap);
    captured.scenery.sway = std::move(sway);

    return std::move(captured.scenery);
}

}  // namespace openrac::frontend
