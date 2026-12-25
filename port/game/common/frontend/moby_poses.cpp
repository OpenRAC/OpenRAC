// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Which mobys of a tick are drawn, and in what pose (moby_reader.h).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/env.h"
#include "common/log.h"
#include "common/parallel.h"
#include "common/profiler.h"
#include "debug_overlay.h"
#include "frontend.h"
#include "game/common/frontend/menu_layers.h"
#include "game/common/frontend/moby_reader.h"
#include "game/common/frontend/view_mobys.h"
#include "game/common/moby_proc.h"
#include "polaris/features/scene/moby_pose.h"
#include "polaris/features/scene/visual_frame.h"

namespace openrac::frontend {

namespace {

// Returns the mods' materials (interface 1.23) on this frame's live mobys, by address: the level's
// whole list of them (`listed` of `mobys`, not the extra ones), so that one the game removed drops
// its material (mods::moby_materials).
std::unordered_map<std::uint32_t, mods::MobyMaterial> mod_materials(
    const std::vector<host::LiveMoby>& mobys, std::size_t listed
) {
    std::vector<mods::LiveMobyId> live;

    live.reserve(listed);

    // Each listed moby by address and class, as the mods' list checks them.
    for (std::size_t i = 0; i < listed && i < mobys.size(); ++i) {
        live.push_back({mobys[i].address, mobys[i].class_id});
    }

    std::unordered_map<std::uint32_t, mods::MobyMaterial> out;

    // One material a moby, for the lookup in add_material.
    for (const mods::MobyMaterial& material : mods::moby_materials(live)) {
        out.insert_or_assign(material.moby, material);
    }

    return out;
}

}  // namespace

MobyReader::MobyReader(
    std::span<const std::uint8_t> ram,
    host::GameState& state,
    std::span<const MarkedMobys> texture_mobys,
    const MobyPass& pass
)
    : m_ram(ram),
      m_state(state),
      m_texture_mobys(texture_mobys),
      m_pass(pass),
      m_animate_sleeping(!settings::get().original_active_distance),
      m_replacements(mods::moby_visuals()),
      m_view_states(g->view_states),
      m_free_camera(debug_overlay::free_camera_drawn()),
      m_hero_in_sets(g->render.profile->hero_shadow_in_sets()),
      m_inspect_bones(debug_overlay::picker_snapshot_needed()),
      m_model_draws(mods::moby_models_drawn()),
      m_point_rules(g->render.profile->point_light_rules()) {
    // OPENRAC_ANIM=0 draws every moby in its bind pose.
    static const bool animate = env::flag(env::Var::Anim);

    m_animate = animate;
    m_point_bank = m_point_rules != scene::PointLightRules::None ? light_bank_in_ram() : 0;
#ifdef OPENRAC_LIGHT_AUTHORING
    m_attached_catalog = enhanced_graphics_available()
                             ? enhanced::current_object_lights(g->render.level.game)
                             : nullptr;

    // A catalogue with no objects has no lights to attach.
    if (m_attached_catalog && m_attached_catalog->objects.empty()) {
        m_attached_catalog.reset();
    }
#endif
}

TickMobys MobyReader::read() {
    // Draw distance (settings.h) for MobyProc's distance test (host::moby_proc_distance_fade).
    if (m_state.moby_view) {
        m_state.moby_view->scale = settings::get().draw_distance_scale();
    }

    read_views();
    follow_sleeping_mobys();
    m_listed = m_state.mobys.size();
    m_materials = mod_materials(m_state.mobys, m_listed);
    find_gold_cases();
    sort_own_cameras();
    sort_mod_draws();
    read_shadow_owners();

    // Each live moby the game holds this tick, the listed ones first and the added ones after.
    for (std::size_t index = 0; index < m_state.mobys.size(); ++index) {
        read_moby(m_state.mobys[index], index >= m_listed);
    }

    // What the port adds goes in the world alone.
    if (!m_pass.only_own_camera && !m_pass.under_menu) {
        add_special_pickup();
        add_infobot();
        add_props();
    }

    pose_queued();

    // Mobys drawn in every view when the views are drawn one by one.
    if (m_per_view) {
        m_live_views.resize(m_live.size(), kEveryView);
    }

    choose_ship_shadow();
    const bool world = m_pass.world_ran && !m_pass.under_menu;

    return {
        std::move(m_live),
        std::move(m_addresses),
        std::move(m_joints),
        std::move(m_palette),
        std::move(m_shadows),
        m_shadow_moby,
        m_shadow_state,
        std::move(m_shadow_sets),
        std::move(m_target_mobys),
        m_water_hands,
        std::move(m_point_lit),
        shrub_draws(m_ram, world),
        scenery_matrices(m_ram, world, m_state),
        std::move(m_live_views)
    };
}

void MobyReader::read_views() {
    int views_drawn = 0;

    // Each view of a split screen drawn since the last capture.
    for (std::uint32_t n = 0; n < renderer::kFrameViews; ++n) {
        // A view not drawn this capture is left out.
        if (m_view_states[n]) {
            m_tested_views = static_cast<std::uint8_t>(m_tested_views | (1u << n));
            ++views_drawn;

            // A view with a moby view is tested at the same draw distance.
            if (m_view_states[n]->moby_view) {
                m_view_states[n]->moby_view->scale = settings::get().draw_distance_scale();
            }
        }
    }

    m_per_view = m_pass.world_ran && !m_free_camera && views_drawn >= 2;
}

void MobyReader::follow_sleeping_mobys() {
    // A new level, or the setting turned off, forgets the sleeping mobys.
    if (g->sleeping_level != g->loaded || !m_animate_sleeping) {
        g->sleeping_mobys.reset();
        g->sleeping_level = g->loaded;
    }

    // The sleeping mobys are followed only while the setting asks for it.
    if (!m_animate_sleeping) {
        return;
    }

    std::vector<std::uint32_t> addresses;

    addresses.reserve(m_state.mobys.size());

    // The addresses of the live mobys.
    for (const host::LiveMoby& m : m_state.mobys) {
        addresses.push_back(m.address);
    }

    g->sleeping_mobys.tick(
        m_ram,
        addresses,
        {m_state.camera_position[0], m_state.camera_position[1], m_state.camera_position[2]},
        g->render.profile->moby_anim_fields(),
        m_pass.world_ran && !m_pass.under_menu,
        g->render.profile->moby_update()
    );
}

bool MobyReader::marked(std::uint32_t address, bool narrow) const {
    return std::ranges::any_of(m_texture_mobys, [&](const MarkedMobys& m) {
        return (m.narrow || !narrow) && address >= m.first && address < m.first + m.count * 0x100u;
    });
}

FrameZoom MobyReader::find_frame_zoom() {
    // A level's world under a menu is not the frame's camera: the menu's own cameras are
    // (frontend/menu_layers.h).
    std::vector<float> own_tans;
    own_tans.reserve(g->moby_cameras.size());

    // The tangent of each own camera's view.
    for (const auto& [address, camera] : g->moby_cameras) {
        own_tans.push_back(camera.tan_half_fov_x);
    }

    const FrameZoom zoom =
        frame_zoom(m_pass.world_ran && !m_pass.under_menu, m_state.tan_half_fov_x, own_tans);

    // The world's camera gives the frame's focal lengths.
    if (zoom.camera == FrameZoom::kWorld) {
        m_frame_focal = {m_state.focal_x, m_state.focal_y};
    } else if (zoom.camera >= 0) {
        // Else the narrowest own camera does, when there is one.
        const host::GameState& narrowest =
            g->moby_cameras[static_cast<std::size_t>(zoom.camera)].second;
        m_frame_focal = {narrowest.focal_x, narrowest.focal_y};
    }

    return zoom;
}

void MobyReader::sort_own_cameras() {
    const auto listed = [&](std::uint32_t address) {
        return std::ranges::any_of(m_state.mobys, [&](const host::LiveMoby& m) {
            return m.address == address;
        });
    };
    const FrameZoom zoom = find_frame_zoom();
    const bool narrow_buffers = g->render.profile->own_mobys_into_narrow_buffers();

    // Each own camera's moby goes into a texture, on the screen, or into the world.
    for (const auto& [address, camera] : g->moby_cameras) {
        OwnCameraLayer layer =
            narrow_buffers && marked(address, true) && m_frame_focal[0] > 0.0f
                ? OwnCameraLayer::Texture
                : own_camera_layer(
                      camera.tan_half_fov_x, zoom, m_frame_focal[0] > 0.0f, m_pass.under_menu
                  );

        // A moby first drawn this tick, which the list (a tick behind) does not show yet: not
        // in the world this frame. Its layer is known from the next list. Placed in the world,
        // Fizzwidget showed for a frame as a head over the ship's canopy where level 0's closing
        // scene cuts to the cockpit; retail draws him only into the screen's buffer. Into the
        // texture it is drawn only at a marker, so it waits a frame.
        if (narrow_buffers && layer == OwnCameraLayer::World && !marked(address, false)) {
            layer = OwnCameraLayer::Texture;
        }

        // The layer decides which map the moby goes in.
        switch (layer) {
            // Drawn into the target at its marker.
            case OwnCameraLayer::Texture:
                m_into_texture.emplace(address, &camera);
                break;
            // Drawn on the screen with its own camera.
            case OwnCameraLayer::Screen:
                m_on_screen.emplace(address, &camera);
                break;
            // Placed in the world's view below.
            case OwnCameraLayer::World:
                break;
        }

        // A moby the list did not draw is added by the profile.
        if (!listed(address)) {
            g->render.profile->add_moby(m_ram, address, m_state.mobys);
        }
    }
}

void MobyReader::sort_mod_draws() {
    // Each class material a mod set, by class and scope.
    for (const mods::ClassMaterialDraw& draw : mods::class_materials()) {
        m_class_materials.emplace(std::make_pair(draw.oclass, draw.scope), draw.material);
    }

    // Each mesh a mod set: on one moby (scope 0) or on a whole class.
    for (const mods::MobyModelDraw& draw : m_model_draws) {
        // Scope 0 names one moby by its address.
        if (draw.scope == 0) {
            m_model_overrides.emplace(draw.address, &draw);
        } else {
            m_class_overrides.emplace(std::make_pair(draw.oclass, draw.scope), &draw);
        }
    }
}

void MobyReader::read_shadow_owners() {
    m_presenting_infobot = openrac_game_play_host && openrac_game_play_host->infobot_presentation
                           && openrac_game_play_host->infobot_presentation(&m_infobot);

    // The ship's parts, in a level whose profile gives them.
    if (g->render.level.ship_shadows) {
        m_ship_parts = g->render.profile->space_shadow_parts(m_ram, m_state);
    }

    m_hero_rig = read_hero_shadow_rig(
        openrac_game_front_end,
        g->loaded,
        g->render.scene.hero_shadow_enabled() || m_presenting_infobot,
        g->render.profile->shadow_directions() != 0
    );
}

bool MobyReader::seen(DrawnMoby& d) {
    // The game, or a mod, keeps it out of the picture.
    if (hidden(d)) {
        return false;
    }

    fade_by_distance(d);

    // A moby the distance test drops is not drawn, unless a light on it still reaches the picture.
    if (!d.distance_fade) {
#ifdef OPENRAC_LIGHT_AUTHORING
        // No light on it either.
        if (!carries_light(d)) {
            return false;
        }

        d.light_only = true;
        d.drawn_views = kEveryView;
#else
        return false;
#endif
    }

    // A tick of own-camera mobys alone draws only those.
    return !m_pass.only_own_camera || d.own_camera;
}

bool MobyReader::find_model(DrawnMoby& d) const {
    // A mod hides it with a hidden mesh.
    if (!choose_mod_model(d)) {
        return false;
    }

    choose_replacement(d);

    // A class with no model and no mod mesh is not drawn.
    return choose_model(d);
}

void MobyReader::read_moby(const host::LiveMoby& moby, bool extra) {
    DrawnMoby d{.moby = moby, .extra = extra};

    d.own_camera = std::ranges::any_of(g->moby_cameras, [&](const auto& own) {
        return own.first == moby.address;
    });

    // Not in the picture, or with nothing to draw.
    if (!seen(d) || !find_model(d)) {
        return;
    }

    choose_pose(d);
    place(d);
    choose_skin(d);
    blend(d);
    light(d);
    turn_vendor_preview(d);
    place_by_own_camera(d);
    add_material(d);
    count_joints(d);
    pose_replacement(d);

    // Each 100 ticks, the hero (class 0) is logged.
    if (m_pass.debug && g->index % 100 == 0 && moby.class_id == 0) {
        log_hero(d);
    }

    queue_pose(d);

    // Only world instances attach to water; menu and render-to-texture previews keep their poses.
    d.instance.floats_on_water = g->render.profile->floats_on_water(moby.class_id)
                                 && d.instance.moby_light[3] < 1.5f
                                 && !m_into_texture.contains(moby.address);

    // One drawn with a camera of its own goes with that camera, not into the world.
    if (send_to_target(d)) {
        return;
    }

    mark_casters(d);
    shift_vendor_preview(d);
    cast_shadow(d);
    cast_hero_shadow(d);
    find_water_hands(d);

    // Per-view drawing gives each moby the views it is drawn in.
    if (m_per_view) {
        m_live_views.resize(m_live.size(), kEveryView);
        m_live_views.push_back(d.drawn_views);
    }

    add_live(d.instance, moby.address, d.instance.palette >= 0 ? d.joints : 0);
}

bool MobyReader::hidden(const DrawnMoby& d) const {
    // The Infobot presentation hides the hero and what he owns.
    if (m_presenting_infobot && (m_hero_rig.owns(d.moby.address) || d.moby.class_id == 0)) {
        return true;
    }

    // A replacement with class -1 hides the moby.
    if (std::any_of(m_replacements.begin(), m_replacements.end(), [&](const auto& v) {
            return v.moby == d.moby.address && v.oclass == -1;
        })) {
        return true;
    }

    // Hidden (mode bits 0x81): MobyProc does not draw it (the parked ship while the landing one
    // comes down, Clank's spare parts, Umbris's water plates, whose wave grid is drawn instead).
    if (d.moby.address + 0x36 <= m_ram.size() && (m_ram[d.moby.address + 0x34] & 0x81) != 0) {
        return true;
    }

    // A draw distance (+0x32) of 0: MobyProc's distance test never passes, so the game never draws
    // it. Volumes and blockers the levels place as mobys (Veldin's grey box behind the start, the
    // walls of Kalebo III's landing) are such: untextured, they showed as solid grey walls.
    if (!d.extra && d.moby.address + 0x34 <= m_ram.size()
        && (m_ram[d.moby.address + 0x32] | m_ram[d.moby.address + 0x33]) == 0) {
        return true;
    }

    // Hidden when the world's moby pass ran, though shown again by the frame's end: MobyProc
    // did not draw it (Up Your Arsenal's Aquatos hides the Hacker Skidd holds around that pass
    // alone, so it does not show behind his double in his scenes).
    if (!d.extra && !d.own_camera
        && std::binary_search(g->world_hidden.begin(), g->world_hidden.end(), d.moby.address)) {
        return true;
    }

    return false;
}

// How far a moby is drawn: beyond its draw distance, or wholly behind the near plane, MobyProc does
// not draw it (GameProfile::moby_distance_fade, which gives the fade of the ones it draws).
// Pokitaru places two mobys of class 1161 with a turn of -5 pi, past the reach of the game's sine;
// their rows come out thousands long and their spheres thousands of units away, so the game never
// draws them, while drawn here they covered the sky in cyan. A moby the game draws with a camera of
// its own (the menus', the vendor's) is not the world camera's to cull or fade.
void MobyReader::fade_by_distance(DrawnMoby& d) {
    // Only a listed moby of the world has a distance to be tested.
    if (d.extra || !m_pass.world_ran || d.moby.address + 0x34 > m_ram.size() || d.own_camera) {
        return;
    }

    // Split screen drawn in one capture: in the views whose own camera's test it passes, at the
    // strongest of their fades (view_mobys.h).
    if (m_per_view) {
        const ViewFade seen = fade_in_views(m_tested_views, [&](std::uint32_t n) {
            return fade_from(d, *m_view_states[n], m_view_distance_views[n]);
        });

        d.distance_fade = seen.fade;
        d.drawn_views = seen.views;
    } else {
        d.distance_fade = fade_from(d, m_state, m_game_distance_view);
    }
}

// The freecam flies away from the game's camera, whose depth and sides it is not: a moby behind
// Ratchet is in its view. Kept by its draw distance from the game's camera in any direction, the
// window's own view of the freecam culls the rest. A class in the game's draw distance exceptions
// (port/game/<game>/draw_distance.tsv) keeps the game's own draw distance at every Draw distance.
std::optional<std::uint8_t> MobyReader::fade_from(
    const DrawnMoby& d, const host::GameState& seen, std::optional<host::GameState>& kept
) const {
    const host::GameState* view = &seen;

    // A class that keeps the game's draw distance is tested at scale 1.
    if (seen.moby_view && g->render.profile->keeps_game_draw_distance(d.moby.class_id)) {
        // The copy at the game's draw distance is made once a tick.
        if (!kept) {
            kept = seen;
            kept->moby_view->scale = 1.0f;
        }

        view = &*kept;
    }

    const std::uint8_t* record = m_ram.data() + d.moby.address;

    return m_free_camera ? host::moby_free_camera_reach(record, *view)
                         : g->render.profile->moby_distance_fade(record, *view);
}

#ifdef OPENRAC_LIGHT_AUTHORING
bool MobyReader::carries_light(const DrawnMoby& d) const {
    const auto model = g->render.level.moby_classes.find(d.moby.class_id);

    // A moby whose class has no model, or no catalogue, has no light to keep.
    if (!m_attached_catalog || model == g->render.level.moby_classes.end()) {
        return false;
    }

    const auto lights = m_attached_catalog->objects.find(
        enhanced::object_light_key(g->render.level, scene::Layer::Mobys, model->second.first)
    );

    return lights != m_attached_catalog->objects.end()
           && std::ranges::any_of(lights->second, [](const auto& light) { return light.enabled; });
}
#endif

void MobyReader::count_joints(DrawnMoby& d) const {
    // NOLINTNEXTLINE(misc-const-correctness): set under OPENRAC_LIGHT_AUTHORING
    bool attached_bones = false;
#ifdef OPENRAC_LIGHT_AUTHORING
    // A moby whose model has lights fixed to its bones needs those joints posed.
    if (m_attached_catalog && !m_attached_catalog->objects.empty()) {
        const auto lights = m_attached_catalog->objects.find(
            enhanced::object_light_key(g->render.level, scene::Layer::Mobys, d.instance.model)
        );
        attached_bones =
            lights != m_attached_catalog->objects.end()
            && std::any_of(lights->second.begin(), lights->second.end(), [](const auto& light) {
                   return light.enabled && !light.bone.empty();
               });
    }
#endif

    // Unweighted joints are needed only by bone attachments or explicit developer inspection.
    const auto& model = g->render.level.models[d.instance.model];

    // A preview's pose numbers the model's bones when it has any; else the model's joints, or
    // all its bones when they are needed.
    if (d.replacement_pose) {
        d.joints = model.preview_poses.empty() ? 0 : int(model.bones.size());
    } else {
        d.joints = std::max(
            model.joints, (m_inspect_bones || attached_bones) ? int(model.bones.size()) : 0
        );
    }

    // A mod's mesh is rigid: the game's palette would number another mesh's joints wrongly.
    if (d.mod_model != nullptr) {
        d.joints = 0;
    }
}

void MobyReader::pose_replacement(DrawnMoby& d) {
    const auto& model = g->render.level.models[d.instance.model];

    // A skinned moby takes the skin's pose, not the game's.
    if (d.skin != nullptr) {
        // The skin's animation for the class's sequence, from when the sequence began.
        const int sequence = m_ram[d.moby.address + g->render.profile->moby_anim_fields() + 2];

        const auto pose =
            m_animate ? scene::prop_rig_palette(
                            d.skin->rig,
                            scene::moby_skin_animation(*d.skin, sequence),
                            scene::moby_skin_seconds(g->moby_skins, d.moby.address, sequence),
                            true
                        )
                      : std::vector<std::array<float, 16>>{};
        d.joints = 0;

        // An animation with no pose at this time leaves the moby unposed.
        if (!pose.empty()) {
            add_palette(d.instance, pose);
            d.joints = static_cast<int>(pose.size());
        }
    } else if (m_animate && d.replacement_pose && !model.preview_poses.empty()) {
        // A replaced moby with preview poses cycles them one a tick.
        const auto& pose = model.preview_poses[g->index % model.preview_poses.size()];

        add_palette(d.instance, pose);
    }
}

void MobyReader::log_hero(const DrawnMoby& d) const {
    // The hero, for bring-up: where he is and what his animation fields and pose say.
    const auto pose = scene::moby_palette(m_ram, d.moby.address);
    const std::uint8_t* b = m_ram.data() + d.moby.address;
    const std::uint32_t anim = g->render.profile->moby_anim_fields();
    float t = 0.0f;

    std::memcpy(&t, b + anim + 4, 4);
    bool finite = !pose.empty();

    // A pose is finite when every number in it is, and under 1e6.
    for (const auto& f : pose) {
        // Each row of the joint's matrix.
        for (const auto& row : f) {
            // Each number of the row.
            for (const float x : row) {
                finite = finite && std::isfinite(x) && std::fabs(x) < 1.0e6f;
            }
        }
    }

    log::info(
        "  hero at {:#x}: position {:.2f} {:.2f} {:.2f}, scale {:.3f}, "
        "keys {}:{} -> {}:{} t {:.3f}, {} joints posed ({} in the mesh), {}, mode {:#x}",
        d.moby.address,
        d.moby.matrix[12],
        d.moby.matrix[13],
        d.moby.matrix[14],
        d.moby.matrix[0],
        b[anim + 2],
        b[anim],
        b[anim + 3],
        b[anim + 1],
        t,
        pose.size(),
        d.joints,
        finite ? "finite" : "NOT finite",
        static_cast<unsigned>(b[0x34] | b[0x35] << 8)
    );
}

void MobyReader::queue_pose(const DrawnMoby& d) {
    // Its pose, evaluated after the loop with the others' on several threads.
    if (m_animate && d.joints > 0 && d.skin == nullptr && !d.replacement_pose) {
        const bool target =
            m_into_texture.contains(d.moby.address) || m_on_screen.contains(d.moby.address);

        m_pose_jobs.push_back(
            {d.moby.address, d.joints, target, target ? m_target_mobys.size() : m_live.size()}
        );
    }
}

bool MobyReader::send_to_target(const DrawnMoby& d) {
    // A moby the list draws into a texture goes with that target, not into the world.
    if (const auto t = m_into_texture.find(d.moby.address); t != m_into_texture.end()) {
        m_target_mobys.push_back({d.moby.address, d.instance, *t->second});

        // A rac1 vendor preview (no height) keeps the item class its picture shows.
        if (g->render.level.game == "rac1" && d.replacement != nullptr
            && d.replacement->height == 0) {
            const auto* frame = definition_frame(d.definition.get(), OPENRAC_VISUAL_INSET);

            m_target_mobys.back().preview_item_class =
                frame != nullptr ? d.replacement->oclass : d.preview_class;

            if (frame != nullptr) {
                m_target_mobys.back().visual_frame = *frame;
            }
        }

        m_target_mobys.back().camera.focal_x = m_frame_focal[0];
        m_target_mobys.back().camera.focal_y = m_frame_focal[1];
        return true;
    }

    // A moby drawn on the screen with a camera of its own goes with that camera.
    if (const auto t = m_on_screen.find(d.moby.address); t != m_on_screen.end()) {
        m_target_mobys.push_back({d.moby.address, d.instance, *t->second, true});
        return true;
    }

    return false;
}

// The poses: each a pure function of the game's memory, evaluated in parallel (the costliest
// part of reading the scene, about 1.5 ms a tick for 180 mobys on a phone's fast core), then
// given palette slots in the loop's order, as one thread gave them.
void MobyReader::pose_queued() {
    std::vector<std::optional<scene::AnimKeys>> sleeping_keys(m_pose_jobs.size());

    // Sleeping mobys take their resting keys first, on this thread, as the pose jobs read them.
    if (m_animate_sleeping) {
        // One set of keys for each pose job.
        for (std::size_t i = 0; i < m_pose_jobs.size(); ++i) {
            sleeping_keys[i] = g->sleeping_mobys.keys(m_ram, m_pose_jobs[i].address);
        }
    }

    std::vector<std::vector<assets::rac1::JointMatrix>> poses(m_pose_jobs.size());

    parallel::for_each(m_pose_jobs.size(), [&](std::size_t i) {
        poses[i] = sleeping_keys[i]
                       ? scene::moby_palette(m_ram, m_pose_jobs[i].address, *sleeping_keys[i])
                       : scene::moby_palette(m_ram, m_pose_jobs[i].address);
    });

    // The poses take their palette slots in the loop's order.
    for (std::size_t k = 0; k < m_pose_jobs.size(); ++k) {
        // A moby with no pose keeps no palette.
        if (!poses[k].empty()) {
            add_pose(m_pose_jobs[k], poses[k]);
        }
    }
}

void MobyReader::add_pose(const PoseJob& job, const std::vector<assets::rac1::JointMatrix>& pose) {
    scene::Instance& instance = job.target ? m_target_mobys[job.index].instance : m_live[job.index];

    instance.palette = static_cast<int>(m_palette.size());

    // A moby the list draws into a texture keeps its joint count with its target.
    if (!job.target) {
        m_joints[job.index] = job.joints;
    }

    // One column set for each of the moby's joints, identity past the pose's end.
    for (int j = 0; j < job.joints; ++j) {
        // Columns: the images of the axes, then the translation, which the palette has in
        // packed units (the mesh is in packed units / 1024).
        scene::LevelScene::JointColumns c{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

        // A joint past the pose's end stays identity.
        if (static_cast<std::size_t>(j) < pose.size()) {
            const auto& f = pose[static_cast<std::size_t>(j)];

            // The three axis columns.
            for (int i = 0; i < 3; ++i) {
                c[4 * i + 0] = f[i][0];
                c[4 * i + 1] = f[i][1];
                c[4 * i + 2] = f[i][2];
                c[4 * i + 3] = 0.0f;
            }

            c[12] = f[3][0] / 1024.0f;
            c[13] = f[3][1] / 1024.0f;
            c[14] = f[3][2] / 1024.0f;
            c[15] = 1.0f;
        }

        m_palette.push_back(c);
    }
}

// During flight the local maps belong to the visible hull. The challenge menu can leave the hull
// hidden and Ratchet's regular shadow rig visible.
void MobyReader::choose_ship_shadow() {
    // No ship in the level.
    if (m_ship_parts.front() == 0) {
        return;
    }

    const bool flying = std::ranges::any_of(m_live, [](const scene::Instance& instance) {
        return instance.ship_shadow_anchor && instance.hero_shadow_caster;
    });

    // A part casts only while it matches whether the ship flies.
    for (scene::Instance& instance : m_live) {
        instance.hero_shadow_caster &= instance.ship_shadow_part == flying;
    }
}

TickMobys pose_mobys(
    std::span<const std::uint8_t> ram,
    host::GameState& state,
    std::span<const MarkedMobys> texture_mobys,
    const MobyPass& pass
) {
    const profiling::Zone trace("Pose mobys");

    // The lobby may draw a private list (a skin preview), never the map's live objects.
    if (g->backdrop.drawing) {
        // No list: nothing to pose.
        if (g->moby_cameras.empty()) {
            return {};
        }

        MobyPass lobby = pass;

        lobby.under_menu = true;
        lobby.only_own_camera = true;

        return MobyReader(ram, state, texture_mobys, lobby).read();
    }

    return MobyReader(ram, state, texture_mobys, pass).read();
}

}  // namespace openrac::frontend
