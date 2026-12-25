// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Interpolates owned camera, instance, joint and shadow values for one displayed frame.
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

#include "debug_overlay.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/scene_frame_internal.h"
#include "polaris/features/scene/moby_pose.h"

namespace openrac::frontend {
namespace {

// Photo mode is on and leaves the hero out of the picture.
bool hides_hero(const SceneFrame& frame) {
    const auto& photo = frame.output.camera_debug.photo;

    return photo && photo->hide_hero;
}

// Interpolates owned moby transforms and preserves stable game identities.
std::vector<scene::Instance> blend_instances(const Kept& scene, float alpha) {
    std::vector<scene::Instance> live = scene.live;

    // Game addresses provide stable live identities across grouping and interpolated display frames.
    for (std::size_t n = 0; n < live.size() && n < scene.addresses.size(); ++n) {
        live[n].temporal_id = scene.addresses[n];
    }

    // Tick frames retain their exact pose; intermediate displays blend between captured poses.
    if (alpha < 1.0f) {
        // Addresses align current instances with their previous transform.
        for (std::size_t n = 0; n < live.size() && n < scene.addresses.size(); ++n) {
            auto it = scene.prev_matrices.find(scene.addresses[n]);

            // Newly spawned mobys have no previous transform.
            if (it != scene.prev_matrices.end()) {
                live[n].matrix = blend_matrix(
                    it->second, live[n].matrix, alpha, moby_pace(scene, scene.addresses[n])
                );
                const auto sphere = scene.prev_spheres.find(scene.addresses[n]);

                live[n].world_sphere = sphere == scene.prev_spheres.end()
                                           ? std::array<float, 4>{}
                                           : moby_sphere_envelope(
                                                 sphere->second,
                                                 it->second,
                                                 scene.live[n].world_sphere,
                                                 scene.live[n].matrix,
                                                 live[n].matrix
                                             );
            }
        }
    }

    return live;
}

// Interpolates joints only for the same moby and skeleton: the same address drawn as the same model
// (pose_key), with as many joints.
std::vector<scene::LevelScene::JointColumns> blend_palette(
    const Kept& scene, const std::vector<scene::Instance>& live, float alpha
) {
    std::vector<scene::LevelScene::JointColumns> palette = scene.palette;

    // Palette ranges must still belong to the same captured moby.
    for (std::size_t n = 0;
         n < live.size() && n < scene.addresses.size() && n < scene.joints.size();
         ++n) {
        const auto pose = scene.prev_poses.find(pose_key(scene.addresses[n], live[n].model));
        const int first = live[n].palette;
        const int count = scene.joints[n];
        const auto last = scene.prev_matrices.find(scene.addresses[n]);

        // Reused moby slots and changed skeletons start a new pose without blending.
        if (pose == scene.prev_poses.end() || first < 0 || count <= 0
            || pose->second.second != count || last == scene.prev_matrices.end()
            || !same_moby(last->second, scene.live[n].matrix, moby_pace(scene, scene.addresses[n]))
            || static_cast<std::size_t>(first) + static_cast<std::size_t>(count) > palette.size()) {
            continue;
        }

        const scene::LevelScene::JointColumns* from =
            scene.prev_palette.data() + pose->second.first;

        // Joint columns interpolate independently inside the same skeleton.
        for (int component = 0; component < count; ++component) {
            scene::LevelScene::JointColumns& to =
                palette[static_cast<std::size_t>(first) + static_cast<std::size_t>(component)];

            // Matrix columns share the same display fraction as their object transform.
            for (std::size_t c = 0; c < to.size(); ++c) {
                to[c] = from[component][c] + (to[c] - from[component][c]) * alpha;
            }
        }
    }

    return palette;
}

// Interpolates both capsule endpoints and radii in the same display-time fraction as the moby.
void blend_capsules(const Kept& scene, float alpha, std::vector<renderer::ShadowCapsule>& shadows) {
    // Each capsule keeps its identity while the matching skeleton is unchanged.
    for (std::size_t n = 0; n < shadows.size(); ++n) {
        // Capsule endpoints use three world-space coordinates.
        for (std::size_t component = 0; component < shadows[n].a.size(); ++component) {
            shadows[n].a[component] =
                scene.prev_shadows[n].a[component]
                + (shadows[n].a[component] - scene.prev_shadows[n].a[component]) * alpha;
            shadows[n].b[component] =
                scene.prev_shadows[n].b[component]
                + (shadows[n].b[component] - scene.prev_shadows[n].b[component]) * alpha;
        }

        shadows[n].radius_a = scene.prev_shadows[n].radius_a
                              + (shadows[n].radius_a - scene.prev_shadows[n].radius_a) * alpha;
        shadows[n].radius_b = scene.prev_shadows[n].radius_b
                              + (shadows[n].radius_b - scene.prev_shadows[n].radius_b) * alpha;
    }
}

// Interpolates authored extrusion and vertical limits when both ticks contain valid shadow state.
void blend_shadow_state(const Kept& scene, float alpha, renderer::FrameInput& input) {
    // Missing shadow state cannot supply an interpolation endpoint.
    if (!scene.prev_shadow_state.enabled || !scene.shadow_state.enabled) {
        return;
    }

    // Extrusion has three world-space coordinates.
    for (std::size_t component = 0; component < input.shadow_extrusion.size(); ++component) {
        input.shadow_extrusion[component] = scene.prev_shadow_state.extrusion[component]
                                            + (scene.shadow_state.extrusion[component]
                                               - scene.prev_shadow_state.extrusion[component])
                                                  * alpha;
    }

    auto heights = scene.shadow_state.heights;

    // Both vertical limits follow the same display fraction as the shadow direction.
    for (std::size_t component = 0; component < heights.size(); ++component) {
        heights[component] =
            scene.prev_shadow_state.heights[component]
            + (scene.shadow_state.heights[component] - scene.prev_shadow_state.heights[component])
                  * alpha;
    }

    input.shadow_heights = heights;
}

// Photo mode's hidden mobys (Ratchet's, the enemies', the ship's): each it names, by address,
// drawn at no size.
void hide_photo_mobys(const SceneFrame& frame, std::vector<scene::Instance>& live) {
    const auto& photo = frame.output.camera_debug.photo;

    // Nothing hidden.
    if (!photo || photo->hidden_mobys.empty()) {
        return;
    }

    const std::vector<std::uint32_t>& hidden = photo->hidden_mobys;
    const auto& addresses = frame.scene.addresses;

    // Each instance with an address photo mode hides.
    for (std::size_t n = 0; n < live.size() && n < addresses.size(); ++n) {
        // A hidden one: no size.
        if (std::binary_search(hidden.begin(), hidden.end(), addresses[n])) {
            live[n].matrix = {};
        }
    }
}

// Draws photo mode's hidden hero at no size: his instances in `live` (and what he holds) get a
// zero matrix.
void hide_hero_instances(const SceneFrame& frame, std::vector<scene::Instance>& live) {
    // Photo mode's hidden hero: his instances drawn at no size, so nothing of him shows.
    if (hides_hero(frame)) {
        // Each instance is checked for the hero's flag.
        for (scene::Instance& instance : live) {
            // Only the hero and what he holds.
            if (instance.hero) {
                instance.matrix = {};
            }
        }
    }
}

// The transition's hero-light blend is drawn on the review copy of the hero and his attachments.
void light_review_hero(assets::EnvTransitionView transition, std::span<scene::Instance> live) {
    const auto [volume, blend] = transition;

    if (!volume || !volume->lerps_hero_light()) {
        return;
    }

    for (auto& instance : live) {
        if (!instance.hero || instance.moby_light[3] != 1.f) {
            continue;
        }

        // The upper part of channel zero selects the local point light and stays intact.
        const float point_light = std::floor(instance.moby_light[0] / 256.f) * 256.f;

        instance.moby_light[0] = point_light + float(std::clamp(volume->hero_light[0], 0, 15));
        instance.moby_light[1] = float(std::clamp(volume->hero_light[1], 0, 15));
        instance.moby_light[2] = std::floor(blend * 255.f) / 256.f;

        for (unsigned channel = 0; channel < 3; ++channel) {
            const unsigned shift = channel * 8;
            const float first = float((volume->hero_colour[0] >> shift) & 255);
            const float last = float((volume->hero_colour[1] >> shift) & 255);

            instance.moby_ambient[channel] = std::lerp(first, last, blend) / 128.f;
        }
    }
}

// Returns where the moved scenery instance `i` of pass `k` is drawn, `alpha` of the way from its
// matrix in `prev` (the last tick's, 3 by 4) to `now`: `now` at a tick, or with no last matrix.
renderer::Mat4 moved_scenery_matrix(
    const std::array<std::vector<std::array<float, 12>>, 2>& prev,
    float alpha,
    std::size_t k,
    std::size_t i,
    const renderer::Mat4& now
) {
    // At a tick, or for an instance the last tick did not move, the matrix is drawn as it is.
    if (alpha >= 1.0f || i >= prev[k].size()) {
        return now;
    }

    renderer::Mat4 from = now;

    // The last tick kept a 3 by 4 matrix: four columns of three rows each, into the 4 by 4 one.
    for (std::size_t c = 0; c < 4; ++c) {
        // Each of the column's three rows.
        for (std::size_t r = 0; r < 3; ++r) {
            from[c * 4 + r] = prev[k][i][c * 3 + r];
        }
    }

    bool zero = true;

    // A last matrix whose 3 by 3 part is all zero was never set, so there is nothing to blend from.
    for (std::size_t e = 0; e < 9; ++e) {
        zero = zero && prev[k][i][e] == 0.0f;
    }

    // An unset last matrix draws the instance where it is now.
    return zero ? now : blend_matrix(from, now, alpha);
}

// Moves the scenery the game moved this tick and returns the mobys `live` with the shrub effects
// and moved ties and shrubs added; none when there is neither.
std::optional<std::vector<scene::Instance>> scenery_with_mobys(
    SceneFrame& frame, const std::vector<scene::Instance>& live
) {
    // The ties and shrubs the game moved this tick (a moby's group) or removed, with the mobys:
    // only those of a pass the game ran this tick. The vendor's menu draws no tie or shrub pass
    // (its world is a picture kept from when it opened) but draws its item's moby, after its
    // panels: Maktar's moved ties (the arena's turning rings and lights) were drawn there, over
    // the panels and the kept picture, with the vendor's camera.
    // Whether the game ran the pass of `bucket` this tick: its bit in the tick's drawn layers.
    const auto ran = [&](renderer::Bucket bucket) {
        return (frame.scene.draws & (1u << static_cast<unsigned>(bucket))) != 0;
    };
    const std::array<bool, 2> scenery_ran{
        ran(renderer::Bucket::Ties), ran(renderer::Bucket::Shrubs)
    };
    const bool shrub_effects = frame.owner.scene.shrub_draws_usable() && scenery_ran[1];
    const bool more = shrub_effects || frame.owner.scene.has_moved_scenery();

    // Shrub effects or moved scenery are drawn with a copy of the mobys, so `live` stays the mobys
    // alone.
    if (!more) {
        return std::nullopt;
    }

    std::vector<scene::Instance> with_shrubs = live;

    // The shrubs the game faded or drew as billboards join the mobys.
    if (shrub_effects) {
        frame.owner.scene.add_shrub_effects(with_shrubs);
    }

    // Between ticks, a moved instance part way from where the last tick had it, as the mobys.
    const float alpha = frame.output.alpha;
    const auto& prev = frame.scene.prev_scenery;

    // add_moved_scenery calls this on this thread for each moved instance: pass `k`, instance
    // `i`, its matrix now.
    frame.owner.scene.add_moved_scenery(
        with_shrubs, scenery_ran, [&](std::size_t k, std::size_t i, const renderer::Mat4& now) {
            return moved_scenery_matrix(prev, alpha, k, i, now);
        }
    );

    return with_shrubs;
}

}  // namespace

host::GameState blend_camera(
    const host::GameState& from, const host::GameState& to, float t, const renderer::Vec3* pace
) {
    host::GameState c = to;

    const CameraPose pose = blend_pose(
        {from.camera_position, from.forward, from.left, from.up},
        {to.camera_position, to.forward, to.left, to.up},
        t,
        pace
    );
    c.camera_position = pose.position;

    // The point the camera looks at blends only while both ticks look at the same target.
    if (from.camera_target && to.camera_target && from.camera_target_id == to.camera_target_id) {
        // Its three coordinates (x, y, z) blend alike.
        for (std::size_t i = 0; i < 3; ++i) {
            (*c.camera_target)[i] =
                (*from.camera_target)[i] + ((*to.camera_target)[i] - (*from.camera_target)[i]) * t;
        }
    }

    c.forward = pose.forward;
    c.left = pose.left;
    c.up = pose.up;

    return c;
}

void upload_instances(SceneFrame& frame) {
    // Loading scenes without models have no live instance buffers.
    if (frame.owner.level.models.empty()) {
        return;
    }

    // A backdrop has no live world objects. Only a private HUD preview can need joint matrices.
    if (frame.scene.backdrop) {
        if (!frame.scene.target_mobys.empty()) {
            frame.owner.scene.set_palette(frame.scene.palette);
        }

        return;
    }

    auto live = blend_instances(frame.scene, frame.output.alpha);

    light_review_hero(frame.review_environment, live);
    hide_hero_instances(frame, live);
    hide_photo_mobys(frame, live);

    std::vector<scene::LevelScene::JointColumns> blended;
    const bool blend = frame.output.alpha < 1.0f && !frame.scene.prev_poses.empty();

    // Exact tick frames borrow the captured palette without allocating a redundant copy.
    if (blend) {
        blended = blend_palette(frame.scene, live, frame.output.alpha);
    }

    // A blended palette is used between ticks; at a tick the captured one is drawn as it is.
    const auto& palette = blend ? blended : frame.scene.palette;

    // Match the captured model's pose before replacing its geometry. Shared split-screen or
    // mod views can see a moby from another distance, so retain full geometry for those views.
    if (frame.has_camera && frame.scene.live_views.empty() && !views_wanted()) {
        frame.owner.scene.choose_moby_lods(
            live,
            frame.scene.live,
            frame.owner.level,
            frame.input.camera.position,
            frame.graphics.draw_distance_scale()
        );
    }

    // "Draw distance: Original": the shrubs ShrubProc fades or draws as billboards, with the
    // mobys; the ones it draws whole stay in their layer (choose_scenery).
    frame.owner.scene.set_shrub_draws(
        frame.graphics.original_draw_distance() ? frame.scene.shrubs
                                                : std::vector<scene::ShrubDraw>{}
    );
    frame.owner.scene.move_scenery(frame.scene.scenery);

    if (frame.has_camera && frame.scene.live_views.empty() && !views_wanted()) {
        frame.owner.scene.choose_shrub_lods(
            frame.input.camera, frame.graphics.draw_distance_scale(), frame.output.box.height
        );
    }

    const std::optional<std::vector<scene::Instance>> with_scenery =
        scenery_with_mobys(frame, live);

    // The drawn list is the copy with scenery when one was made.
    const auto& drawn = with_scenery ? *with_scenery : live;

    // Include moved ties and shrubs: motion history must match every pose drawn into depth.
    if (frame.temporal) {
        frame.owner.temporal->set_scene(drawn, palette);
    }

    frame.owner.scene.set_variants(frame.scene.texture_variants);
    frame.owner.scene.set_moby_instances(drawn, palette);

    // Views of the live mobys read the drawn list this frame.
    if (!frame.scene.live_views.empty()) {
        frame.mobys = drawn;
    }

    frame.output.picker_level = frame.scene.level;

    // The picker's snapshot is copied only while the picker wants it.
    if (debug_overlay::picker_snapshot_needed()) {
        frame.output.picker_live = live;
        frame.output.picker_palette = palette;
        frame.output.picker_layers = frame.scene.draws;
    }
}

namespace {

// Blends one further caster `set` `alpha` of the way from the last tick's `before`, which holds
// the same proxies: its capsules, the direction shadows are thrown in, and its vertical limits.
void blend_shadow_set(renderer::ShadowSet& set, const renderer::ShadowSet& before, float alpha) {
    const auto lerp = [alpha](float from, float to) {
        return from + (to - from) * alpha;
    };

    // Each capsule's ends and radii move by the display fraction.
    for (std::size_t n = 0; n < set.capsules.size(); ++n) {
        auto& c = set.capsules[n];
        const auto& p = before.capsules[n];

        // Both ends' coordinates blend alike.
        for (std::size_t component = 0; component < c.a.size(); ++component) {
            c.a[component] = lerp(p.a[component], c.a[component]);
            c.b[component] = lerp(p.b[component], c.b[component]);
        }

        c.radius_a = lerp(p.radius_a, c.radius_a);
        c.radius_b = lerp(p.radius_b, c.radius_b);
    }

    // The direction shadows are thrown in blends as the capsules.
    for (std::size_t component = 0; component < set.extrusion.size(); ++component) {
        set.extrusion[component] = lerp(before.extrusion[component], set.extrusion[component]);
    }

    // A caster with vertical limits blends them too; one without has none to blend.
    if (set.heights && before.heights) {
        auto& heights = *set.heights;
        const auto& from = *before.heights;

        // Both limits blend alike.
        for (std::size_t component = 0; component < heights.size(); ++component) {
            heights[component] = lerp(from[component], heights[component]);
        }
    }
}

// Interpolates each further caster that both ticks hold for the same moby with the same proxies.
void blend_shadow_sets(SceneFrame& frame, float alpha) {
    const Kept& scene = frame.scene;

    // Each further caster is checked against the last tick's sets of the same moby.
    for (auto& set : frame.shadow_sets) {
        const auto before = std::find_if(
            scene.prev_shadow_sets.begin(),
            scene.prev_shadow_sets.end(),
            [&](const renderer::ShadowSet& s) { return s.moby == set.moby; }
        );
        const auto previous = scene.prev_matrices.find(set.moby);
        const auto now = std::find(scene.addresses.begin(), scene.addresses.end(), set.moby);

        // A reused slot or a changed proxy list has no endpoint to blend from.
        if (before == scene.prev_shadow_sets.end() || before->capsules.size() != set.capsules.size()
            || before->heights.has_value() != set.heights.has_value()
            || previous == scene.prev_matrices.end() || now == scene.addresses.end()
            || !same_moby(
                previous->second,
                scene.live[static_cast<std::size_t>(now - scene.addresses.begin())].matrix,
                moby_pace(scene, set.moby)
            )) {
            continue;
        }

        blend_shadow_set(set, *before, alpha);
    }
}

}  // namespace

void blend_shadows(SceneFrame& frame) {
    const Kept& scene = frame.scene;

    frame.shadows = scene.shadows;

    // Photo mode's hidden hero casts no shadow either.
    if (hides_hero(frame)) {
        frame.shadows.clear();
    }

    frame.input.shadow_capsules = frame.shadows;
    const float alpha = frame.output.alpha;

    frame.shadow_sets = scene.shadow_sets;

    // Photo mode's hidden mobys cast none either.
    if (const auto& photo = frame.output.camera_debug.photo; photo) {
        const std::vector<std::uint32_t>& hidden = photo->hidden_mobys;

        std::erase_if(frame.shadow_sets, [&](const renderer::ShadowSet& set) {
            return std::binary_search(hidden.begin(), hidden.end(), set.moby);
        });
    }

    frame.input.shadow_sets = frame.shadow_sets;

    // Between ticks the further casters blend; at a tick they are drawn as captured.
    if (alpha < 1.0f) {
        blend_shadow_sets(frame, alpha);
    }

    // Replaced actors or capsule layouts must not interpolate through unrelated geometry.
    if (alpha >= 1.0f || scene.shadow_moby == 0 || scene.shadow_moby != scene.prev_shadow_moby
        || frame.shadows.size() != scene.prev_shadows.size()) {
        return;
    }

    const auto previous = scene.prev_matrices.find(scene.shadow_moby);
    const auto now = std::find(scene.addresses.begin(), scene.addresses.end(), scene.shadow_moby);

    // A matching address alone does not prove that a reused moby slot still holds the same actor.
    if (previous == scene.prev_matrices.end() || now == scene.addresses.end()
        || !same_moby(
            previous->second,
            scene.live[static_cast<std::size_t>(now - scene.addresses.begin())].matrix,
            moby_pace(scene, scene.shadow_moby)
        )) {
        return;
    }

    blend_capsules(scene, alpha, frame.shadows);
    blend_shadow_state(scene, alpha, frame.input);
}

}  // namespace openrac::frontend
