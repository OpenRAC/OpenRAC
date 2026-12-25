// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What a tick keeps for the frames shown after it: its lights, its scene and its modes.

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "common/log.h"
#include "common/profiler.h"
#include "game/common/frontend/frame_internal.h"
#include "game/common/frontend/state.h"
#include "game/common/frontend/water_interactions.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "platform/performance_hint.h"
#include "polaris/core/renderer.h"
#include "polaris/features/scene/hero_shadow.h"
#include "polaris/features/scene/level_renderer.h"

namespace openrac::frontend {

namespace {

// Gives the scene this tick's fog (`state`'s), with a mod's scene air mixed over it.
void give_scene_fog(const host::GameState& state) {
    // A mod's scene air (openrac_api.scene_air) over the game's fog: in the picture only.
    std::array<float, 3> fog_colour = state.fog_colour;
    float fog_near = state.fog_near;
    float fog_far = state.fog_far;
    float fog_near_f = state.fog_near_f;
    float fog_far_f = state.fog_far_f;

    // A mod's scene air with fog mixes its fog over the game's by its weight.
    if (const auto air = mods::scene_air(); air && (air->flags & OPENRAC_AIR_FOG) != 0) {
        const float w = air->weight;

        const auto mix = [w](float a, float b) {
            return a + (b - a) * w;
        };

        // The three colour channels.
        for (int i = 0; i < 3; ++i) {
            fog_colour[i] = mix(fog_colour[i], air->fog_colour[i]);
        }

        // The game's depths are its units x 1024; F is 255 for none, 0 for all fog.
        fog_near = mix(fog_near, air->fog_near * 1024.0f);
        fog_far = mix(fog_far, air->fog_far * 1024.0f);
        fog_near_f = mix(fog_near_f, 255.0f);
        fog_far_f = mix(fog_far_f, 255.0f * (1.0f - air->fog_thickness));
    }

    g->render.scene.set_fog(fog_colour, fog_near, fog_far, fog_near_f, fog_far_f);
}

// Gives the scene the light sets and point lights of the light bank in `ram`.
void give_light_bank(std::span<const std::uint8_t> ram) {
    // The light bank as the game holds it now (16 sets of 0x40 bytes; the executable's, each
    // level's copy elsewhere): the level loader fills it from the gameplay file, and the game changes
    // sets at run time (the page menus write set 14 for their frame mobys, fog zones the hero's).
    if (const gaddr bank = light_bank_in_ram(); bank != 0) {
        // The 16 light sets of 0x40 bytes each fit in the game's memory (assumed: the bank's
        // layout).
        if (bank + 16 * 0x40 <= ram.size()) {
            std::vector<float> sets(std::size_t{16} * 16);

            std::memcpy(sets.data(), ram.data() + bank, sets.size() * sizeof(float));
            g->render.scene.set_light_sets(sets);

            // The 8 point lights of 0x20 bytes each follow the sets, when they fit (assumed).
            if (bank + 16 * 0x40 + 8 * 0x20 <= ram.size()) {
                std::array<float, 64> points{};

                std::memcpy(
                    points.data(), ram.data() + bank + std::size_t{16} * 0x40, sizeof(points)
                );
                g->render.scene.set_point_lights(points);
            }
        }
    }
}

}  // namespace

void light_scene(std::span<const std::uint8_t> ram, const host::GameState& state) {
    give_scene_fog(state);

    // The scene has its own baked light sets. No lobby lights or occlusion mask apply.
    if (g->backdrop.drawing) {
        return;
    }

    give_light_bank(ram);

    // The game's occlusion mask, which picks retail's fallback outside the baked grid.
    std::optional<scene::Pvs::Mask> occlusion;

    // A game whose profile names an occlusion mask gives it to the scene.
    if (occlusion_address() != 0) {
        const gaddr mask = occlusion_in_ram();

        // A mask past the end of the game's memory is not read.
        if (mask + sizeof(scene::Pvs::Mask) <= ram.size()) {
            occlusion.emplace();
            std::memcpy(occlusion->data(), ram.data() + mask, occlusion->size());
        }
    }

    g->render.scene.set_game_pvs(occlusion);
}

namespace {

// Drops everything the last level's ticks kept in `k`, for a new level.
void drop_level(Kept& k) {
    k.has_state = false;
    k.live.clear();
    k.live_views.clear();
    k.addresses.clear();
    k.joints.clear();
    k.shadows.clear();
    k.shadow_moby = 0;
    k.shadow_sets.clear();
    k.shrubs.clear();
    k.scenery = {};
    k.prev_scenery = {};
    k.level = g->loaded;
    // A new level's frames cost what they cost: the system forgets the last level's
    // (performance_hint.h).
    platform::workload_reset();
    g->water_impulses.clear();
}

// Keeps in `k` the paces into the tick about to become the last one and that tick's matrices,
// spheres and poses; `adjacent`: this tick came right after it.
void keep_paces(Kept& k, bool adjacent) {
    // The moves into the tick about to become the last one, from the one before it: the pace each
    // moby and the eye kept (geometry.h kept_pace).
    k.camera_pace.reset();

    // The eye's pace is known only from two ticks in a row.
    if (adjacent && k.has_state && k.has_prev_state) {
        const auto& p0 = k.prev_state.camera_position;
        const auto& p1 = k.state.camera_position;

        k.camera_pace = renderer::Vec3{p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
    }

    k.prev_paces.clear();

    // Each moby kept last tick, and the tick before, gives its pace.
    for (std::size_t i = 0; adjacent && i < k.live.size() && i < k.addresses.size(); ++i) {
        const auto before = k.prev_matrices.find(k.addresses[i]);

        // A moby new this tick has no pace.
        if (before != k.prev_matrices.end()) {
            const auto& m0 = before->second;
            const auto& m1 = k.live[i].matrix;

            k.prev_paces[k.addresses[i]] = {m1[12] - m0[12], m1[13] - m0[13], m1[14] - m0[14]};
        }
    }

    k.prev_state = k.state;
    k.has_prev_state = k.has_state && adjacent;
    k.prev_matrices.clear();
    k.prev_spheres.clear();
    k.prev_poses.clear();

    // Each moby of the last tick, when it came right before this one, keeps its matrix, sphere and
    // pose.
    for (std::size_t i = 0; adjacent && i < k.live.size() && i < k.addresses.size(); ++i) {
        k.prev_matrices[k.addresses[i]] = k.live[i].matrix;
        k.prev_spheres[k.addresses[i]] = k.live[i].world_sphere;

        // A posed moby keeps its palette slot and joint count by address and model.
        if (i < k.joints.size() && k.joints[i] > 0 && k.live[i].palette >= 0) {
            k.prev_poses[pose_key(k.addresses[i], k.live[i].model)] =
                {k.live[i].palette, k.joints[i]};
        }
    }
}

// Keeps the level's background layers in `k` under the Infobot's pickup screen, whose tick may
// not have drawn them (`draws`).
void keep_pickup_background(Kept& k, std::uint32_t draws) {
    // Movie transitions can leave a tick without world layers. The portable
    // Infobot presentation keeps its current level visible on both sides.
    if (openrac_game_play_host && openrac_game_play_host->pickup_background
        && openrac_game_play_host->pickup_background()) {
        constexpr std::uint32_t kBackground =
            (1u << static_cast<unsigned>(renderer::Bucket::Sky))
            | (1u << static_cast<unsigned>(renderer::Bucket::Terrain))
            | (1u << static_cast<unsigned>(renderer::Bucket::Ties))
            | (1u << static_cast<unsigned>(renderer::Bucket::Shrubs));

        // A pickup screen whose world layers did not all run keeps them anyway; said once a run.
        if ((draws & kBackground) != kBackground) {
            static bool noted = false;

            // Said once a run.
            if (!noted) {
                log::info("infobot pickup: keeping level background (native layers {:#x})", draws);
                noted = true;
            }
        }

        k.draws |= kBackground;
    }
}

// Keeps this tick's shadows and palette in `k` (from `mobys`), the last tick's as where they move
// from when it came right before (`adjacent`).
void keep_shadows(Kept& k, TickMobys& mobys, bool adjacent) {
    k.prev_palette = std::move(k.palette);
    k.prev_shadows = std::move(k.shadows);
    k.prev_shadow_moby = k.shadow_moby;
    k.prev_shadow_sets = std::move(k.shadow_sets);

    // A captured-pose gap has no valid one-tick interpolation endpoint.
    if (!adjacent) {
        k.prev_palette.clear();
        k.prev_shadows.clear();
        k.prev_shadow_moby = 0;
        k.prev_shadow_sets.clear();
    }

    k.shadows = std::move(mobys.shadows);
    k.shadow_moby = mobys.shadow_moby;
    k.prev_shadow_state = k.shadow_state;
    k.shadow_state = mobys.shadow_state;
    k.shadow_sets = std::move(mobys.shadow_sets);
    k.water_hands = mobys.water_hands;
}

// Keeps in `k` whether the hero is in the air and whether the game's mode is a cutscene's or
// normal play's, read from `ram` and the game.
void keep_modes(Kept& k, std::span<const std::uint8_t> ram) {
    k.hero_airborne = g->render.profile->hero_state() != 0
                          ? scene::hero_airborne(
                                ram,
                                OPENRAC_DATA(g->render.profile->hero_state()),
                                g->render.profile->hero_air_frames()
                            )
                          : std::nullopt;
    std::uint32_t mode = 0;
    // The level's mode while a real-time cutscene plays (the profile's). Movies bypass world
    // reconstruction.
    const auto cutscene_mode = g->render.profile->cutscene_mode();
    const bool has_mode = openrac_game_mode != nullptr && openrac_game_mode(&mode) != 0;

    k.cutscene = has_mode && cutscene_mode && mode == *cutscene_mode;
    // Both games report mode zero for normal play; the quick select's mode plays on under the
    // wheel (profile.h quick_select_mode). Unknown modes retain the native lens.
    const auto quick_select_mode = g->render.profile->quick_select_mode();

    k.gameplay_camera =
        has_mode && (mode == 0 || (quick_select_mode && mode == *quick_select_mode));
}

// Keeps in `k` the shrubs and scenery the tick read (`mobys`'s), the last tick's scenery matrices
// when it came right before (`adjacent`), and the ties the mods hide.
void keep_scenery(Kept& k, TickMobys& mobys, bool adjacent) {
    // A tick that read the shrubs keeps them.
    if (mobys.shrubs) {
        k.shrubs = std::move(*mobys.shrubs);
    }

    // A tick that read the scenery keeps it, and the last tick's matrices when that tick came right
    // before.
    if (mobys.scenery) {
        k.prev_scenery = adjacent ? std::move(k.scenery.matrices)
                                  : std::array<std::vector<std::array<float, 12>>, 2>{};
        k.scenery = std::move(*mobys.scenery);
    }

    k.scenery.mod_hidden_ties = mods::hidden_ties();
}

// Keeps in `k` the mods' haze patches drawn this tick.
void keep_mod_haze(Kept& k) {
    k.haze.clear();

    // The mods' haze patches drawn this tick, as position, radius and strength.
    for (const mods::HazeDraw& h : mods::haze_drawn()) {
        k.haze.push_back({h.position[0], h.position[1], h.position[2], h.radius, h.strength});
    }
}

}  // namespace

void keep_tick(
    std::span<const std::uint8_t> ram,
    const host::GameState& state,
    std::uint32_t draws,
    TickMobys&& mobys
) {
    const profiling::Zone trace("Capture world");

    // What this tick drew, kept for the frames drawn until the next one (between): the scene
    // then moves from the last tick's camera and mobys to this one's.
    Kept& k = *g->kept;

    // A new level drops everything the last level's ticks kept.
    if (k.level != g->loaded || k.backdrop != g->backdrop.drawing) {
        drop_level(k);
    }

    const bool adjacent = g->index == k.frame + 1;

    keep_paces(k, adjacent);

    k.water_impulses.swap(g->water_impulses);
    g->water_impulses.clear();

    // Water reacts to projectiles that moved between two ticks in a row.
    if (adjacent && k.has_state) {
        water_projectile_impulses(*g->render.profile, state.mobys, k.state.mobys, k.water_impulses);
    }

    keep_shadows(k, mobys, adjacent);

    keep_scenery(k, mobys, adjacent);
    k.backdrop = g->backdrop.drawing;

    // The level program's camera mode has no bearing on a menu flight.
    if (k.backdrop) {
        k.gameplay_camera = k.cutscene = false;
        k.hero_airborne.reset();
    } else {
        keep_modes(k, ram);
    }

    k.state = state;
    k.has_state = true;
    k.live = std::move(mobys.live);
    k.live_views = std::move(mobys.live_views);
    k.target_mobys = std::move(mobys.target_mobys);
    k.texture_variants = g->render.profile->texture_variants(ram);
    k.addresses = std::move(mobys.addresses);
    k.joints = std::move(mobys.joints);
    k.palette = std::move(mobys.palette);
    k.draws = draws;

    keep_pickup_background(k, draws);

    keep_mod_haze(k);

    k.has_camera = state.forward[0] != 0.0f || state.forward[1] != 0.0f || state.forward[2] != 0.0f;
    // Such a long 2D path holds a page menu's read-back picture.
    g->render.last_tick_menu =
        k.before_world >= kMenuSnapshotBytes;  // the last tick's, read before this one's is kept
    k.frame = g->index++;
}

}  // namespace openrac::frontend
