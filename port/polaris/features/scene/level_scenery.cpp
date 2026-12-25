// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The level's scenery while it runs (LevelScene): which of it is shown, moved, swayed and lit again,
// and the shrubs the game draws itself.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

#include "assets/geometry/shrub_lighting.h"
#include "common/log.h"
#include "common/stats.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"
#include "polaris/features/scene/terrain_chunk.h"

namespace openrac::scene {

using namespace render_detail;

void LevelScene::find_ship_hull(const std::vector<Instance>& instances) {
    m_ship_shadow_sphere.reset();
    bool has_hull = false;
    renderer::Vec3 ship_low{3e38f, 3e38f, 3e38f};
    renderer::Vec3 ship_high{-3e38f, -3e38f, -3e38f};

    // The ship's shadow parts that cast the hero's shadow make up its hull box.
    for (const auto& instance : instances) {
        // Only ship parts of the hero's shadow with a model are in the hull.
        if (!instance.ship_shadow_part || !instance.hero_shadow_caster
            || instance.model >= m_models.size()) {
            continue;
        }

        auto data = instance_data(instance);

        data.palette = -1;  // The hull parts require their own transformed model bounds.
        const auto bounds = instance_bounds(m_models[instance.model], data, {}, true, false);

        // A part with no trusted box is left out of the hull.
        if (!bounds.valid) {
            continue;
        }

        has_hull |= instance.ship_shadow_anchor;

        // Grow the hull box by this part.
        for (unsigned axis = 0; axis < 3; ++axis) {
            ship_low[axis] = std::min(ship_low[axis], bounds.low[axis]);
            ship_high[axis] = std::max(ship_high[axis], bounds.high[axis]);
        }
    }

    // With the anchor part among them, the hull becomes a sphere around its box.
    if (has_hull) {
        renderer::Vec3 centre;
        renderer::Vec3 half;

        // The box's centre and half size on each axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            centre[axis] = (ship_low[axis] + ship_high[axis]) * .5f;
            half[axis] = (ship_high[axis] - ship_low[axis]) * .5f;
        }

        m_ship_shadow_sphere =
            std::array{centre[0], centre[1], centre[2], std::sqrt(renderer::dot(half, half))};
    }
}

void LevelScene::find_uv_scrolls(const std::vector<Instance>& instances) {
    std::fill(m_uv_scroll.begin(), m_uv_scroll.end(), std::array<float, 2>{});

    // Each scrolled instance gives its model's scroll; a class's instances all share one.
    for (const auto& instance : instances) {
        // An instance with no scroll leaves its model as it is.
        if (instance.uv_scroll[0] == 0.0f && instance.uv_scroll[1] == 0.0f) {
            continue;
        }

        // The table grows to the highest model scrolled.
        if (instance.model >= m_uv_scroll.size()) {
            m_uv_scroll.resize(instance.model + 1);
        }

        m_uv_scroll[instance.model] = instance.uv_scroll;
    }
}

void LevelScene::find_hero(const std::vector<Instance>& instances) {
    m_wetness_hero.reset();

    // The hero's anchor instance is what the wetness follows.
    for (const auto& instance : instances) {
        // The first anchor found is the hero.
        if (instance.hero_shadow_anchor) {
            m_wetness_hero = instance;
            break;
        }
    }

    m_hero_centre.reset();

    // Failing an anchor, the first visible, non-UI hero shadow caster gives the hero's centre.
    for (const auto& instance : instances) {
        // A ship part, a UI instance or an invisible one is not the hero.
        if (instance.hero_shadow_caster && !instance.ship_shadow_part
            && instance.moby_light[3] < 1.5f && instance.tint[3] > 0) {
            m_hero_centre =
                renderer::Vec3{instance.matrix[12], instance.matrix[13], instance.matrix[14]};
            break;
        }
    }

    // The body remains the projection anchor even when equipment is submitted first.
    for (const auto& instance : instances) {
        // The anchor instance itself, when it casts the hero's shadow.
        if (instance.hero_shadow_anchor && instance.hero_shadow_caster) {
            m_hero_centre =
                renderer::Vec3{instance.matrix[12], instance.matrix[13], instance.matrix[14]};
            break;
        }
    }
}

void LevelScene::regroup_layer(Layer layer, const std::vector<Instance>& instances) {
    auto& groups = m_groups[static_cast<std::size_t>(layer)];
    auto& idle = m_idle[static_cast<std::size_t>(layer)];

    idle.insert(
        idle.end(), std::make_move_iterator(groups.begin()), std::make_move_iterator(groups.end())
    );
    groups.clear();
    // A static layer set again (choose_scenery) keeps its bounds and resident instances.
    build_groups(layer, instances, layer == Layer::Mobys);

    // The moby groups as build_groups made them: where each instance went, for the next call.
    if (layer == Layer::Mobys) {
        remember_mobys(instances);
    }
}

bool LevelScene::choose_replayed_shrubs(Scenery& scenery) const {
    bool changed = false;

    // With ShrubProc replayed, a shrub is drawn whole when its mesh alpha is 0x80 (opaque).
    for (std::size_t i = 0; i < scenery.source.size(); ++i) {
        const std::uint8_t drawn = m_shrub_draws[i].mesh == 0x80 ? 1 : 0;

        changed = changed || scenery.drawn[i] != drawn;
        scenery.drawn[i] = drawn;
    }

    return changed;
}

bool LevelScene::choose_by_distance(
    Scenery& scenery, bool first, const renderer::Vec3& eye, float scale, float reach
) {
    constexpr float kLeaveMargin = 8.0f;  // game units past its distance before one is left out
    bool changed = false;

    // Each instance is kept by its distance from the eye, with a margin to leave.
    for (std::size_t i = 0; i < scenery.source.size(); ++i) {
        const Vec3& centre = scenery.centres[i];
        const Vec3 to{centre[0] - eye[0], centre[1] - eye[1], centre[2] - eye[2]};
        const bool was = !first && scenery.drawn[i] != 0;
        // Squared, so that the test needs no root: limit and limit + margin, both positive.
        const float limit = scenery.distances[i] * scale * reach;
        const float reach_to = was ? limit + kLeaveMargin : limit;
        const float away = to[0] * to[0] + to[1] * to[1] + to[2] * to[2];

        const bool shown =
            limit > 0.0f && (was ? away <= reach_to * reach_to : away < reach_to * reach_to);
        const std::uint8_t drawn = shown ? 1 : 0;

        changed = changed || scenery.drawn[i] != drawn;
        scenery.drawn[i] = drawn;
    }

    return changed;
}

void LevelScene::choose_scenery(
    float scale,
    const renderer::Vec3& eye,
    const renderer::Mat4& projection,
    const renderer::Mat4& view
) {
    // How much farther than its depth a point in the view can be: 1 / the cosine of the view's
    // corner, from the projection's tangents. Within it, a straight-line distance below this times
    // the draw distance holds every instance the game draws.
    const float tx = projection[0] != 0.0f ? 1.0f / projection[0] : 0.0f;
    const float ty = projection[5] != 0.0f ? 1.0f / projection[5] : 0.0f;
    const float reach = std::sqrt(1.0f + tx * tx + ty * ty);

    choose_terrain_lods(eye, scale, reach, view);
    bool rebuilt = false;

    // The ties and the shrubs each choose which of their instances to draw.
    for (std::size_t k = 0; k < m_scenery.size(); ++k) {
        Scenery& scenery = m_scenery[k];
        const Layer layer = kSceneryLayers[k];

        if (scenery.source.empty()) {
            continue;
        }

        if (layer == Layer::Shrubs && shrub_draws_usable()) {
            const bool first = scenery.drawn.empty();

            scenery.drawn.resize(scenery.source.size(), 1);

            if (choose_replayed_shrubs(scenery) || first) {
                set_instances(layer, resident_scenery(k));
                rebuilt = true;
            }

            continue;
        }

        // Unlimited draw distance, or a game whose distance caps have not been decoded yet.
        // The authored mesh LODs can still be selected independently of those caps.
        if (!(scale > 0.0f) || scenery.distances.empty()) {
            if (layer == Layer::Ties && !m_tie_lods.empty()) {
                const bool all = scenery.drawn.size() == scenery.source.size()
                                 && std::ranges::all_of(scenery.drawn, [](std::uint8_t drawn) {
                                        return drawn != 0;
                                    });
                scenery.drawn.assign(scenery.source.size(), 1);

                if (choose_tie_lods(scenery, eye, scale) || !all) {
                    set_instances(layer, resident_scenery(k));
                    rebuilt = true;
                }

                continue;
            }

            // Only a layer a distance was in use for needs setting back.
            if (!scenery.drawn.empty()) {
                scenery.drawn.clear();
                scenery.render_models.clear();
                set_instances(layer, resident_scenery(k));
                rebuilt = true;
            }

            continue;
        }

        const bool first = scenery.drawn.empty();

        scenery.drawn.resize(scenery.source.size(), 1);
        bool changed = first;

        changed = choose_by_distance(scenery, first, eye, scale, reach) || changed;

        if (layer == Layer::Ties) {
            changed = choose_tie_lods(scenery, eye, scale) || changed;
        }

        // A layer whose drawn set did not change keeps its groups.
        if (!changed) {
            continue;
        }

        set_instances(layer, resident_scenery(k));
        rebuilt = true;
    }

    // How often the layers are grouped again (a frame's average: the share of frames).
    if (stats::enabled()) {
        stats::gauge("scenery regroups", rebuilt ? 1 : 0);
    }
}

std::vector<Instance> LevelScene::resident_scenery(std::size_t k) const {
    const Scenery& scenery = m_scenery[k];
    const MovedScenery& moved = m_moved[k];
    std::vector<Instance> resident;

    resident.reserve(scenery.source.size());

    // Keep each instance that is drawn, not moved by the game and not hidden by a mod.
    for (std::size_t i = 0; i < scenery.source.size(); ++i) {
        // An instance left out by distance, moved or swayed with the mobys, or hidden by a mod is
        // not resident.
        if ((!scenery.drawn.empty() && scenery.drawn[i] == 0)
            || (i < moved.state.size() && moved.state[i] != 0) || mod_hidden(k, i)
            || swaying(k, i)) {
            continue;
        }

        resident.push_back(scenery.source[i]);

        if (i < scenery.render_models.size()) {
            resident.back().model = scenery.render_models[i];
        }
    }

    return resident;
}

bool LevelScene::mod_hidden(std::size_t k, std::size_t i) const {
    return kSceneryLayers[k] == Layer::Ties
           && std::binary_search(
               m_mod_hidden_ties.begin(), m_mod_hidden_ties.end(), static_cast<int>(i)
           );
}

void LevelScene::move_scenery(const GameScenery& game) {
    // The ties a mod hides: the layer is grouped again when they change.
    if (game.mod_hidden_ties != m_mod_hidden_ties) {
        m_mod_hidden_ties = game.mod_hidden_ties;

        // Only the ties take mod hiding, so only they are set again.
        for (std::size_t k = 0; k < m_scenery.size(); ++k) {
            // The tie layer is set again with the new hidden list.
            if (kSceneryLayers[k] == Layer::Ties) {
                set_instances(Layer::Ties, resident_scenery(k));
            }
        }
    }

    // The terrain's occlusion words from the game's records (GameScenery::terrain_occlusion), once
    // they differ from the primitives': the cached visible lists are made again.
    if (!game.terrain_occlusion.empty()) {
        apply_terrain_occlusion(game);
    }

    m_moved_count = 0;

    // Compare each scenery layer's game matrices with the loaded ones; a layer whose states
    // changed is set again without the moved and hidden ones.
    for (std::size_t k = 0; k < m_scenery.size(); ++k) {
        // The layer's states changed.
        if (move_layer(k, game)) {
            set_instances(kSceneryLayers[k], resident_scenery(k));
        }
    }

    m_swaying = 0;

    // A layer is grouped again when the set of its swaying instances changes.
    for (std::size_t k = 0; k < m_scenery.size(); ++k) {
        // Only a change of who sways regroups the layer.
        if (sway_layer(k, game.sway[k])) {
            set_instances(kSceneryLayers[k], resident_scenery(k));
        }
    }

    flush_light_colours();
}

bool LevelScene::sway_layer(std::size_t k, const std::vector<std::array<float, 2>>& sway) {
    constexpr std::array<float, 2> kStill{};
    const std::size_t count = m_scenery[k].source.size();

    // A lean for another number of instances (an edited level) sways none.
    std::vector<std::array<float, 2>> next =
        sway.size() == count ? sway : std::vector<std::array<float, 2>>{};
    std::size_t swaying_now = 0;
    bool changed = false;

    // Count the swaying instances and see whether any started or stopped.
    for (std::size_t i = 0; i < count; ++i) {
        const bool now = i < next.size() && next[i] != kStill;

        swaying_now += now ? 1 : 0;
        changed = changed || now != swaying(k, i);
    }

    m_sway[k] = std::move(next);
    m_swaying += swaying_now;

    return changed;
}

bool LevelScene::swaying(std::size_t k, std::size_t i) const {
    return i < m_sway[k].size() && m_sway[k][i] != std::array<float, 2>{};
}

Mat4 LevelScene::swayed(std::size_t k, std::size_t i, Mat4 matrix) const {
    // An instance that does not sway keeps its matrix.
    if (!swaying(k, i)) {
        return matrix;
    }

    const auto [sx, sy] = m_sway[k][i];

    // TieProc's and ShrubProc's shear: each of the three columns' x and y move by its z times the lean.
    for (std::size_t c = 0; c < 3; ++c) {
        matrix[(c * 4) + 0] += sx * matrix[(c * 4) + 2];
        matrix[(c * 4) + 1] += sy * matrix[(c * 4) + 2];
    }

    return matrix;
}

void LevelScene::apply_terrain_occlusion(const GameScenery& game) {
    // Only the streamed chunk the game's records are is drawn (Going Commando: the level's own
    // terrain, or a chunk it loaded in its place).
    const int chunk =
        loaded_terrain_chunk(m_models, game.terrain_occlusion.size(), game.terrain_spheres);
    bool changed = chunk != m_terrain_chunk;

    m_terrain_chunk = chunk;

    // Give each primitive of that chunk its fragment's word from the game.
    for (Model& model : m_models) {
        // Every primitive of the model.
        for (Primitive& p : model.primitives) {
            // A primitive of the drawn chunk whose fragment the game lists takes its word.
            if (p.terrain_fragment >= 0 && p.terrain_chunk == chunk
                && static_cast<std::size_t>(p.terrain_fragment) < game.terrain_occlusion.size()) {
                const std::uint16_t word =
                    game.terrain_occlusion[static_cast<std::size_t>(p.terrain_fragment)];
                changed = changed || p.occlusion != word;
                p.occlusion = word;
            }
        }
    }

    // New words or a new far cull make the cached visible lists stale.
    if (changed || game.terrain_far != m_terrain_far) {
        m_terrain_far = game.terrain_far;

        // Each model's cached list is made again on its next use.
        for (auto& cached : m_pvs_models) {
            cached.valid = false;
        }
    }
}

void LevelScene::check_scenery_order(std::size_t k, const std::vector<std::array<float, 12>>& now) {
    const Scenery& scenery = m_scenery[k];
    MovedScenery& moved = m_moved[k];
    const std::size_t count = scenery.source.size();
    std::size_t same = 0;

    // Count the instances whose game translation is the loaded one (within 0.01).
    for (std::size_t i = 0; i < count; ++i) {
        const Mat4& m = scenery.source[i].matrix;

        same += std::abs(now[i][9] - m[12]) < 0.01f && std::abs(now[i][10] - m[13]) < 0.01f
                && std::abs(now[i][11] - m[14]) < 0.01f;
    }

    moved.checked = same * 10 >= count * 9 ? 1 : 0;

    // Fewer than nine in ten matching means the game's order is not the export's.
    if (moved.checked == 0) {
        log::warn(
            "{}: {} of {} game matrices are the loaded instances'; drawn as loaded",
            layer_name(kSceneryLayers[k]),
            same,
            count
        );
    }

    moved.state.assign(count, 0);
    moved.matrix.assign(count, renderer::identity());
    moved.lit.assign(count, renderer::identity());
    moved.lit_set.assign(count, 0xFF);
    moved.lit_points.assign(count, {});
}

std::uint8_t LevelScene::moved_state(
    const Mat4& m, const std::array<float, 12>& g, bool gone, Mat4& w
) {
    // How far a matrix entry may be from the loaded one and still be taken for it: the export
    // writes the game's floats, so only a move changes them.
    constexpr float kSame = 1.0e-3f;
    bool zero = true;
    bool same = true;

    // The game's matrix is three rows of four columns; the scene's is 4 by 4.
    for (std::size_t c = 0; c < 4; ++c) {
        // Zero unless a column other than the translation has a nonzero entry.
        for (std::size_t r = 0; r < 3; ++r) {
            const float v = g[(c * 3) + r];

            zero = zero && (c == 3 || v == 0.0f);
            same = same && std::abs(v - m[(c * 4) + r]) < kSame;
        }
    }

    // Zeroed or hidden by the game (2), as loaded (0), or else moved (1).
    if (zero || gone) {
        return 2;
    }

    // As loaded.
    if (same) {
        return 0;
    }

    // A moved instance takes the game's matrix, made 4 by 4: the three rows of each column, then
    // the fourth row of an affine matrix.
    for (std::size_t c = 0; c < 4; ++c) {
        // One entry of the column.
        for (std::size_t r = 0; r < 3; ++r) {
            w[(c * 4) + r] = g[(c * 3) + r];
        }

        w[(c * 4) + 3] = c == 3 ? 1.0f : 0.0f;
    }

    return 1;
}

bool LevelScene::move_layer(std::size_t k, const GameScenery& game) {
    const Scenery& scenery = m_scenery[k];
    MovedScenery& moved = m_moved[k];
    const auto& now = game.matrices[k];
    const std::size_t count = scenery.source.size();

    // A layer with no instances, or a game list of another length, is drawn as loaded.
    if (count == 0 || now.size() != count) {
        return false;
    }

    // The first time: the game's matrices must be the loaded instances', or the layer is
    // drawn as loaded (an edited level, another export's order).
    if (moved.checked < 0) {
        check_scenery_order(k, now);
    }

    // A layer whose matrices did not match the first time stays as loaded.
    if (moved.checked == 0) {
        return false;
    }

    const bool ties = kSceneryLayers[k] == Layer::Ties;
    // The ones the game hides by a bit of their record (GameScenery::tie_hidden): Dobbo
    // Orbit's buildings, whose ties stay where they stood once Giant Clank has knocked them
    // down, their collision mobys deleted.
    const auto& hidden = ties ? game.tie_hidden : game.shrub_hidden;
    bool changed = false;

    // Sort each instance: as loaded (0), moved (1), or zeroed or hidden by the game (2).
    for (std::size_t i = 0; i < count; ++i) {
        const Mat4& m = scenery.source[i].matrix;
        const bool gone = hidden.size() == count && hidden[i] != 0;
        const std::uint8_t state = moved_state(m, now[i], gone, moved.matrix[i]);

        m_moved_count += state == 1;
        changed = changed || state != moved.state[i];
        moved.state[i] = state;

        // Only an instance that is drawn and has relight data is lit again.
        if (state == 2) {
            continue;
        }

        const Mat4& where = state == 1 ? moved.matrix[i] : m;

        // A shrub with relight data, or a tie with it.
        if (!ties && i < m_shrub_relight.size()) {
            relight_scenery_shrub(k, i, state == 1, where, game);
        } else if (ties && i < m_tie_relight.size()) {
            relight_scenery_tie(k, i, state == 1, where, game);
        }
    }

    return changed;
}

void LevelScene::relight_scenery_shrub(
    std::size_t k, std::size_t i, bool moved_now, const Mat4& where, const GameScenery& game
) {
    const std::size_t count = m_scenery[k].source.size();
    MovedScenery& moved = m_moved[k];

    // A shrub a point light reaches (its record's list) or the game moved is lit again by
    // LightShrubs' pass with its merged third light; one neither, as loaded.
    const bool shrub_listed =
        game.shrub_lights.size() == count && game.shrub_spheres.size() == count;
    const std::uint16_t list = shrub_listed ? game.shrub_lights[i] : 0xFFFF;
    std::array<float, 32> key{};

    // Each nibble of the list names a point light (0xF ends it, four at most).
    for (std::uint16_t l = list, n = 0; (l & 0xF) != 0xF && n < 4; l >>= 4, ++n) {
        std::copy_n(
            m_point_lights.data() + (std::size_t{8} * (l & 7)), 8, key.data() + (std::size_t{8} * n)
        );
    }

    const std::uint8_t set = moved_now || list != 0xFFFF ? 0 : 0xFF;

    const std::array<float, 4> centre =
        shrub_listed ? game.shrub_spheres[i] : std::array<float, 4>{};
    key[31] = static_cast<float>(list);

    // The same set, matrix and lights as last time: its colours are already right.
    if (moved.lit_set[i] == set
        && (set == 0xFF || (moved.lit[i] == where && moved.lit_points[i] == key))) {
        return;
    }

    relight_shrub(i, set == 0xFF ? nullptr : &where, list, centre);
    moved.lit[i] = where;
    moved.lit_set[i] = set;
    moved.lit_points[i] = key;
}

void LevelScene::relight_scenery_tie(
    std::size_t k, std::size_t i, bool moved_now, const Mat4& where, const GameScenery& game
) {
    const std::size_t count = m_scenery[k].source.size();
    MovedScenery& moved = m_moved[k];
    const bool listed = game.tie_lights.size() == count && game.tie_spheres.size() == count;
    // A tie the game moved is lit again by where it is now, one a point light reaches with it
    // too; one neither moved nor reached, as loaded.
    std::array<TiePointLight, 4> points{};
    std::array<float, 32> key{};
    std::size_t lights = 0;

    // Each nibble of the list names a point light (0xF ends it, four at most).
    for (std::uint16_t list = listed ? game.tie_lights[i] : 0xFFFF; lights < 4; list >>= 4) {
        const std::size_t slot = list & 0xF;

        // 0xF ends the list.
        if (slot == 0xF) {
            break;
        }

        TiePointLight& p = points[lights];
        const float* bank = m_point_lights.data() + (8 * (slot & 7));

        p.colour = {bank[0], bank[1], bank[2]};
        p.falloff = bank[3];
        p.position = {bank[4], bank[5], bank[6]};
        p.reach = bank[7];
        std::copy_n(bank, 8, key.data() + (8 * lights));
        ++lights;
    }

    const std::uint8_t set = moved_now || lights > 0 ? m_tie_relight[i].light_set : 0xFF;

    // The same set, matrix and lights as last time: its colours are already right.
    if (moved.lit_set[i] == set
        && (set == 0xFF || (moved.lit[i] == where && moved.lit_points[i] == key))) {
        return;
    }

    // Neither moved nor reached: the colours as loaded.
    if (set == 0xFF) {
        relight_moved_tie(i, nullptr);
    } else {
        relight_moved_tie(
            i,
            &where,
            std::span<const TiePointLight>(points.data(), lights),
            listed ? game.tie_spheres[i] : std::array<float, 4>{}
        );
    }

    moved.lit[i] = where;
    moved.lit_set[i] = set;
    moved.lit_points[i] = key;
}

void LevelScene::relight_moved_tie(
    std::size_t i,
    const Mat4* matrix,
    std::span<const TiePointLight> points,
    const std::array<float, 4>& sphere
) {
    const Instance& instance = m_scenery[0].source[i];
    const TieRelight& relight = m_tie_relight[i];

    // No light texture, an unlit tie, or relight data out of range: nothing to relight.
    if (m_lights.id() == 0 || instance.lights < 0 || relight.cls < 0
        || static_cast<std::size_t>(relight.cls) >= m_tie_relight_classes.size()
        || static_cast<std::size_t>(relight.first) + relight.count > m_tie_slots.size()) {
        return;
    }

    const TieRelightClass& cls = m_tie_relight_classes[static_cast<std::size_t>(relight.cls)];
    const std::size_t first = static_cast<std::size_t>(instance.lights);
    const std::size_t count = cls.vertices.size() / 5;

    // A class whose colours would run past the level's has nothing to send.
    if (first + count > m_light_colours.size()) {
        return;
    }

    std::vector<std::uint32_t> colours;

    // With a place and the game's light bank, light it as the game does; else the loaded colours.
    if (matrix != nullptr && m_light_sets.size() == std::size_t{16} * 16) {
        relight_tie(
            cls,
            std::span(m_tie_slots).subspan(relight.first, relight.count),
            *matrix,
            std::span<const float, 16>(
                m_light_sets.data() + (std::size_t{16} * relight.light_set), 16
            ),
            colours,
            points,
            sphere
        );
    } else {
        colours.assign(m_light_colours.begin() + first, m_light_colours.begin() + first + count);
    }

    upload_light_colours(first, colours);
}

void LevelScene::upload_light_colours(std::size_t first, std::span<const std::uint32_t> colours) {
    // Nothing to send, or a span past the texture's texels.
    if (colours.empty() || first + colours.size() > m_light_texels.size()) {
        return;
    }

    std::copy(
        colours.begin(), colours.end(), m_light_texels.begin() + static_cast<std::ptrdiff_t>(first)
    );
    m_light_dirty.emplace_back(first, first + colours.size());
}

void LevelScene::upload_light_rows(std::size_t from, std::size_t to) {
    constexpr std::size_t kWidth = kLightWidth;
    const std::size_t first_row = from / kWidth;
    const std::size_t last_row = (to - 1) / kWidth;
    const std::span<const std::uint32_t> texels = m_light_texels;

    // A span within one row is sent as it is; one across rows sends its whole rows.
    if (first_row == last_row) {
        m_lights.update(
            {.x = static_cast<int>(from % kWidth),
             .y = static_cast<int>(first_row),
             .width = static_cast<int>(to - from),
             .height = 1},
            std::as_bytes(texels.subspan(from, to - from))
        );
        return;
    }

    const std::size_t rows = last_row - first_row + 1;

    m_lights.update(
        {.y = static_cast<int>(first_row),
         .width = static_cast<int>(kWidth),
         .height = static_cast<int>(rows)},
        std::as_bytes(texels.subspan(first_row * kWidth, rows * kWidth))
    );
}

void LevelScene::flush_light_colours() {
    // No colours changed since the last flush.
    if (m_light_dirty.empty()) {
        return;
    }

    // Spans less than a row apart are uploaded as one: the texels between them are sent again
    // as the texture already has them.
    constexpr std::size_t kWidth = kLightWidth;

    std::sort(m_light_dirty.begin(), m_light_dirty.end());
    std::size_t from = m_light_dirty.front().first;
    std::size_t to = m_light_dirty.front().second;

    // Merge the sorted spans, sending a run when the next one starts more than a row away.
    for (const auto& [a, b] : m_light_dirty) {
        // Too far from the run: send the run and start a new one here.
        if (a > to + kWidth) {
            upload_light_rows(from, to);
            from = a;
        }

        to = std::max(to, b);
    }

    upload_light_rows(from, to);
    m_light_dirty.clear();
}

std::array<std::uint32_t, 24> LevelScene::game_shrub_colours(
    const LevelData::ShrubRelight& relight,
    const Mat4& matrix,
    std::uint16_t list,
    const std::array<float, 4>& centre
) const {
    // Ratchet & Clank's LightShrubs, which Going Commando's (0x2E2C38) is instruction for
    // instruction, point lights merged from the run-time record's centre and list.
    namespace geo = openrac::assets::rac1;
    geo::ShrubClass cls;

    cls.normals.assign(
        m_shrub_relight_classes[static_cast<std::size_t>(relight.cls)].begin(),
        m_shrub_relight_classes[static_cast<std::size_t>(relight.cls)].end()
    );
    geo::ShrubInstance inst;

    // The scene's matrix, column by column, into the game's shrub record.
    for (std::size_t c = 0; c < 4; ++c) {
        // One entry of the column.
        for (std::size_t r = 0; r < 4; ++r) {
            inst.matrix[c][r] = matrix[(c * 4) + r];
        }
    }

    inst.matrix[3][3] = 0.01f;
    inst.colour = relight.colour;
    inst.dir_lights = relight.select;
    geo::LightBank bank;

    // The game's 16 directional light sets.
    for (std::size_t s = 0; s < 16 && s < bank.sets.size(); ++s) {
        std::memcpy(&bank.sets[s], m_light_sets.data() + (16 * s), sizeof(geo::DirLightSet));
    }

    bank.count = 16;
    geo::PointLightBank points{};

    std::memcpy(points.data(), m_point_lights.data(), sizeof(points));
    const geo::ShrubPalette palette =
        geo::light_shrub_instance(cls, inst, bank, geo::ShrubPointLights{&points, list, &centre});
    std::array<std::uint32_t, 24> colours{};

    // Pack each colour as RGBA bytes, red lowest.
    for (std::size_t j = 0; j < 24; ++j) {
        colours[j] = static_cast<std::uint32_t>(palette[j][0])
                     | static_cast<std::uint32_t>(palette[j][1]) << 8
                     | static_cast<std::uint32_t>(palette[j][2]) << 16
                     | static_cast<std::uint32_t>(palette[j][3]) << 24;
    }

    return colours;
}

void LevelScene::relight_shrub(
    std::size_t i, const Mat4* matrix, std::uint16_t list, const std::array<float, 4>& centre
) {
    const Instance& instance = m_scenery[1].source[i];
    const LevelData::ShrubRelight& relight = m_shrub_relight[i];

    // No light texture, an unlit shrub, or relight data out of range: nothing to relight.
    if (m_lights.id() == 0 || instance.lights < 0 || relight.cls < 0
        || static_cast<std::size_t>(relight.cls) >= m_shrub_relight_classes.size()) {
        return;
    }

    const std::size_t first = static_cast<std::size_t>(instance.lights);

    // A shrub's 24 colours would run past the level's.
    if (first + 24 > m_light_colours.size()) {
        return;
    }

    std::array<std::uint32_t, 24> colours{};

    // With a place and the game's light bank, light it as the game does; else the loaded colours.
    if (matrix != nullptr && m_light_sets.size() == std::size_t{16} * 16) {
        colours = game_shrub_colours(m_shrub_relight[i], *matrix, list, centre);
    } else {
        std::copy_n(
            m_light_colours.begin() + static_cast<std::ptrdiff_t>(first), 24, colours.begin()
        );
    }

    upload_light_colours(first, colours);
}

void LevelScene::add_moved_scenery(
    std::vector<Instance>& live,
    const std::array<bool, 2>& layers,
    const std::function<Mat4(std::size_t, std::size_t, const Mat4&)>& at
) const {
    // Each scenery layer the game ran this tick adds its moved instances.
    for (std::size_t k = 0; k < m_scenery.size(); ++k) {
        // A layer whose pass the game did not run this tick (the vendor's frozen world) has none.
        if (k >= layers.size() || !layers[k]) {
            continue;
        }

        const Scenery& scenery = m_scenery[k];
        const MovedScenery& moved = m_moved[k];

        // Each instance the game moved or the wind sways, and that is drawn.
        for (std::size_t i = 0; i < scenery.source.size(); ++i) {
            const std::uint8_t state = i < moved.state.size() ? moved.state[i] : 0;
            const bool sway = swaying(k, i);

            // Only moved (state 1) or swaying, drawn and not mod-hidden instances join the mobys.
            if ((state != 1 && !sway) || state == 2
                || (!scenery.drawn.empty() && scenery.drawn[i] == 0) || mod_hidden(k, i)) {
                continue;
            }

            Instance instance = scenery.source[i];
            const Mat4& now = state == 1 ? moved.matrix[i] : instance.matrix;

            // Between ticks the place is blended and the tick's lean put on it.
            instance.matrix = swayed(k, i, at ? at(k, i, now) : now);

            // Only a moved instance leaves its place in the visibility grid.
            if (state == 1) {
                instance.occlusion = Pvs::kAlways;
            }

            // A stable identity for the motion history: layer and place, apart from the mobys'
            // addresses (below 0x2000000).
            instance.temporal_id = (std::uint64_t{k + 1} << 40) | i;
            live.push_back(instance);
        }
    }
}

bool LevelScene::shrub_draws_usable() const {
    const Scenery& shrubs = m_scenery[1];

    return !shrubs.source.empty() && m_shrub_draws.size() == shrubs.source.size()
           && m_shrub_billboards.size() == shrubs.source.size();
}

void LevelScene::set_shrub_draws(std::vector<ShrubDraw> draws) {
    m_shrub_draws = std::move(draws);
}

void LevelScene::add_shrub_effects(std::vector<Instance>& live) const {
    // Without ShrubProc's choices for every shrub there are no fading shrubs or billboards.
    if (!shrub_draws_usable()) {
        return;
    }

    const auto& source = m_scenery[1].source;

    // Each shrub ShrubProc does not draw whole may add a fading mesh and a billboard.
    for (std::size_t i = 0; i < source.size(); ++i) {
        const ShrubDraw& draw = m_shrub_draws[i];

        // The fading list: the mesh at its vertex alpha, its texels at 0x0C and over writing depth.
        if (draw.mesh != 0 && draw.mesh < 0x80) {
            Instance mesh = source[i];

            mesh.matrix = swayed(1, i, mesh.matrix);
            mesh.tint[3] = static_cast<float>(draw.mesh) / 128.0f;
            mesh.blend = 4;
            live.push_back(mesh);
        }

        // The billboard: its first pass (0x80, TEST 0x5360b) as a moby's face, its second (TEST
        // 0x53001) blended without depth; coloured with the instance's average lit colour.
        if (draw.billboard != 0 && m_shrub_billboards[i] >= 0) {
            Instance billboard;

            billboard.model = static_cast<std::uint32_t>(m_shrub_billboards[i]);
            billboard.matrix = draw.billboard_matrix;
            billboard.tint = m_shrub_colours[i];
            billboard.tint[3] = static_cast<float>(draw.billboard) / 128.0f;
            billboard.blend = draw.billboard == 0x80 ? 1 : 5;
            billboard.occlusion = source[i].occlusion;
            live.push_back(billboard);
        }
    }
}

}  // namespace openrac::scene
