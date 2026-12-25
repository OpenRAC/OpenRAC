// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The object picker (polaris/features/scene/object_picker.h): a ray from the camera through a point of the screen
// hits the nearest triangle of the layers asked for, through scaled, singular and posed instances,
// and the picker's JSON report; a chrome packet's replacement face is picked only with Enhanced on.
// The expected values follow from the hand-made triangles and the camera's arithmetic.

#include <cmath>

#include "common/json.h"
#include "polaris/features/scene/material_overrides.h"
#include "polaris/features/scene/object_picker.h"
#include "tests/check.h"
using namespace openrac;

namespace {

// Adds a chrome packet to `level`'s model and prepares its chrome geometry; false when the
// replacement face was not added (a failed check).
bool add_chrome_packet(scene::LevelData& level) {
    // The chrome packet repeats the colour face with different indices and adds a face to its
    // right.
    const auto body = level.vertices;

    level.vertices.insert(level.vertices.end(), body.begin(), body.end());

    // The added copy sits 2 units to the right of the face.
    for (auto vertex : body) {
        vertex.position[0] += 2;
        level.vertices.push_back(vertex);
    }

    level.indices = {0, 1, 2, 5, 4, 3, 6, 7, 8};
    scene::Material chrome;

    chrome.name = "metal_chrome";
    chrome.metal = true;
    chrome.image = 0;
    level.materials.push_back(chrome);
    auto& primitives = level.models[0].primitives;

    primitives.push_back({3, 6, 1});
    scene::prepare_chrome_geometry(level);
    CHECK(primitives.size() == 4);

    return primitives.size() == 4;
}

// Returns a catalog of one rule that gives the replacement face of `level`'s model, its last
// primitive, the original material type.
materials::Catalog restore_rule(const scene::LevelData& level) {
    materials::Catalog catalog;
    materials::Rule rule;

    rule.id = "restore";
    rule.match.model = level.models[0].name;
    rule.match.material_slot = level.models[0].primitives.back().material;
    rule.properties["type"] = std::string("original");
    catalog.rules.emplace(rule.id, rule);

    return catalog;
}

// Picks `moby` in `level` with a chrome packet added: the replacement face is picked only in
// Enhanced, a material rule that restores it picks the classic face again, and the classic pick
// does not change.
void check_chrome_picks(
    const scene::LevelData& level, const renderer::Camera& camera, scene::Instance moby
) {
    const auto& replacement = level.models[0].primitives.back();

    CHECK(replacement.enhanced_only && replacement.index_count == 3);
    CHECK(level.indices[replacement.first_index] == 6);
    CHECK(
        !level.materials[replacement.material].metal
        && level.materials[replacement.material].image == -1
    );
    scene::ObjectPicker picker;
    constexpr auto kMobys = 1u << unsigned(scene::Layer::Mobys);

    moby.matrix = renderer::translation({0, 0, -5});
    const std::array live{moby};
    const auto base = picker.cast(level, live, {}, camera, kMobys, {}, true);

    CHECK(base && base->material == 0);
    const std::array ndc{2.f / (5.f * std::tan(.5f)), 0.f};
    const auto classic = picker.cast(level, live, {}, camera, kMobys, ndc);

    CHECK(classic && classic->material == 1);
    const auto enhanced = picker.cast(level, live, {}, camera, kMobys, ndc, true);

    CHECK(enhanced && enhanced->material == replacement.material);
    const auto assets = scene::identify_materials(level, {});

    CHECK(assets);
    const auto bindings = scene::resolve_materials(*assets, restore_rule(level));

    CHECK(bindings);

    // Without bindings the picks below cannot run; the check above failed.
    if (!bindings) {
        return;
    }

    const auto restored = picker.cast(level, live, {}, camera, kMobys, ndc, true, bindings->get());

    CHECK(restored && restored->material == replacement.material);
    CHECK(restored && level.models[0].primitives[restored->primitive].material == 1);
    const auto kept = picker.cast(level, live, {}, camera, kMobys, {}, true, bindings->get());

    CHECK(kept && level.models[0].primitives[kept->primitive].material == 0);
    CHECK(!scene::material_pass_visible(
        replacement, level.materials[replacement.material], true, true
    ));
    CHECK(
        scene::material_pass_visible(
            replacement, level.materials[replacement.material], true, false
        )
    );
    // The snapshot used for live picking must not change the classic selection.
    const auto still_classic =
        picker.cast(level, live, {}, camera, kMobys, ndc, false, bindings->get());
    CHECK(still_classic && still_classic->material == 1);

    // LOD geometry is appended after material bindings were resolved. Its hit still identifies
    // the original class and material, while keeping the actual model for triangle refresh.
    auto lod_level = level;
    auto lod = level.models[0];

    lod.material_source = 0;
    lod_level.models.push_back(std::move(lod));
    moby.model = static_cast<std::uint32_t>(lod_level.models.size() - 1);
    const std::array lod_live{moby};
    scene::ObjectPicker lod_picker;

    const auto lod_hit =
        lod_picker.cast(lod_level, lod_live, {}, camera, kMobys, ndc, true, bindings->get());
    CHECK(lod_hit && lod_hit->model == moby.model && lod_hit->class_id == 42);
    CHECK(lod_hit && lod_hit->material == replacement.material);
    CHECK(lod_hit && lod_level.models[lod_hit->model].primitives[lod_hit->primitive].material == 1);
}

// A chrome packet's replacement face is picked only in Enhanced, a material rule that restores it
// picks the classic face again, and the classic pick does not change.
void check_chrome_replacement(
    scene::LevelData level, const renderer::Camera& camera, const scene::Instance& moby
) {
    // Without the replacement face there is nothing more to check; the check in the step failed.
    if (!add_chrome_packet(level)) {
        return;
    }

    check_chrome_picks(level, camera, moby);
}

// Returns a level of one triangle, used once as terrain 10 units ahead and once as a tie 5 units
// ahead, with one moby class (42) drawn with its model.
scene::LevelData triangle_level() {
    // The triangle's corners: (-1, -1), (1, -1) and (0, 1).
    constexpr float kCornerX[] = {-1.f, 1.f, 0.f};
    constexpr float kCornerY[] = {-1.f, -1.f, 1.f};
    scene::LevelData level;

    // One vertex per corner.
    for (unsigned i = 0; i < 3; ++i) {
        scene::Vertex v{};

        v.position[0] = kCornerX[i];
        v.position[1] = kCornerY[i];
        level.vertices.push_back(v);
    }

    level.indices = {0, 1, 2};
    level.materials.resize(1);
    level.materials[0].image = 0;
    level.image_paths = {"texture\"with\nquotes.png"};
    level.models.resize(1);
    level.models[0].name = "test triangle";
    level.models[0].primitives.push_back({0, 3, 0});
    level.moby_classes[42] = {0, false};
    scene::Instance terrain;

    terrain.matrix = renderer::translation({0, 0, -10});
    level.instances[unsigned(scene::Layer::Terrain)] = {terrain};
    scene::Instance tie;

    tie.matrix = renderer::translation({0, 0, -5});
    level.instances[unsigned(scene::Layer::Ties)] = {tie};

    return level;
}

// The nearest layer is hit, a ray past the triangle misses, a layer mask picks one layer, an
// off-centre ray hits a moved tie, a scaled tie keeps its distance, and a singular one is not hit.
// Leaves `level`'s tie singular, as the steps after it expect.
void test_layers_and_instances(
    scene::LevelData& level, scene::ObjectPicker& picker, const renderer::Camera& camera
) {
    auto hit = picker.cast(level, {}, {}, camera);

    CHECK(hit && hit->layer == scene::Layer::Ties && std::abs(hit->distance - 5) < 1e-5);
    auto miss = picker.cast(level, {}, {}, camera, 0x1e, {.9f, .9f});

    CHECK(!miss);
    auto ground = picker.cast(level, {}, {}, camera, 1u << unsigned(scene::Layer::Terrain));

    CHECK(ground && ground->distance == 10);
    level.instances[unsigned(scene::Layer::Ties)][0].matrix[12] = 2;
    auto off_centre = picker.cast(level, {}, {}, camera, 0x1e, {2.f / (5.f * std::tan(.5f)), 0});

    CHECK(off_centre && off_centre->layer == scene::Layer::Ties);
    CHECK(off_centre && std::abs(off_centre->position[0] - 2) < 1e-5);
    level.instances[unsigned(scene::Layer::Ties)][0].matrix[12] = 0;
    // Scale must not corrupt world-space hit distances; singular transforms cannot be hit.
    level.instances[unsigned(scene::Layer::Ties)][0].matrix[0] = 2;
    hit = picker.cast(level, {}, {}, camera);
    CHECK(hit && std::abs(hit->distance - 5) < 1e-5);
    level.instances[unsigned(scene::Layer::Ties)][0].matrix[10] = 0;
    hit = picker.cast(level, {}, {}, camera);
    CHECK(hit && hit->layer == scene::Layer::Terrain);
}

// The live mobys of the posed-moby test and their joint matrices.
struct Pose {
    std::vector<scene::Instance> live;    // The one live moby.
    std::vector<renderer::Mat4> palette;  // Its joint's matrix.
};

// Checks the refresh of the moby `hit` as the moby of `pose` moves and when its identity changes,
// and the picker's JSON report of it.
void check_refresh_and_report(
    const scene::LevelData& level,
    scene::ObjectPicker& picker,
    const renderer::Camera& camera,
    Pose& pose,
    scene::PickHit& hit
) {
    pose.live[0].matrix[12] = 1;
    CHECK(picker.refresh(level, pose.live, pose.palette, camera, hit));
    CHECK(std::abs(hit.position[0] - 1) < 1e-5);
    auto saved = hit;

    pose.live[0].temporal_id = 7;
    CHECK(!picker.refresh(level, pose.live, pose.palette, camera, hit));
    const scene::PickResult result{true, 1, 77, saved};
    auto report = scene::picker_report_json(result, true, "rac1\nntsc", "class\"42");
    json::Value parsed;
    std::string error;

    CHECK(json::parse(report, parsed, error));
    CHECK(parsed["hit"]["texture"].string() == level.image_paths[0]);
    CHECK(parsed["hit"]["identity"].number() == 0x123456);
    CHECK(parsed["level"].number() == 1);
    CHECK(json::parse(scene::picker_report_json(result, false, "rac1"), parsed, error));
    CHECK(parsed["hit"].is_null());
}

// Animated geometry is picked at its posed position, not its bind pose, and a moby hit refreshes
// and reports as check_refresh_and_report says. Leaves `level`'s vertices weighted.
void test_posed_mobys(
    scene::LevelData& level, scene::ObjectPicker& picker, const renderer::Camera& camera
) {
    // Animated geometry must be picked at its posed position, not its bind pose.
    Pose pose{std::vector<scene::Instance>(1), {renderer::translation({2, 0, 0})}};
    auto& live = pose.live;
    auto& palette = pose.palette;

    live[0].matrix = renderer::translation({0, 0, -3});
    live[0].palette = 0;
    live[0].temporal_id = 0x123456;

    // Every vertex follows the palette's first matrix in full.
    for (auto& v : level.vertices) {
        v.weights[0] = 1;
    }

    auto hit = picker.cast(level, live, palette, camera);

    CHECK(hit && hit->layer == scene::Layer::Terrain);
    palette[0] = renderer::identity();
    hit = picker.cast(level, live, palette, camera);
    CHECK(
        hit && hit->layer == scene::Layer::Mobys && hit->class_id == 42 && hit->identity == 0x123456
    );

    // The refresh and report checks need the moby hit; the check above failed without it.
    if (hit) {
        check_refresh_and_report(level, picker, camera, pose, *hit);
    }
}

// Multiple BVH leaves preserve source triangle IDs and camera translation. Leaves `camera` as it
// found it.
void test_many_bvh_leaves(
    const scene::LevelData& level, scene::ObjectPicker& picker, renderer::Camera& camera
) {
    auto dense = level;

    // 20 more copies of the triangle, 4 units apart along x, so the BVH has many leaves.
    for (unsigned n = 1; n <= 20; ++n) {
        // Copy the triangle's three corners.
        for (unsigned i = 0; i < 3; ++i) {
            auto vertex = level.vertices[i];

            vertex.position[0] += 4.f * float(n);
            dense.indices.push_back(unsigned(dense.vertices.size()));
            dense.vertices.push_back(vertex);
        }
    }

    dense.models[0].primitives[0].index_count = unsigned(dense.indices.size());
    picker.clear();
    camera.position = {80, 0, 0};
    camera.view = renderer::look_along(camera.position, {0, 0, -1}, {0, 1, 0});
    const auto hit = picker.cast(dense, {}, {}, camera);

    CHECK(hit && hit->triangle == 20 && hit->layer == scene::Layer::Terrain);
    camera.position = {};
    camera.view = renderer::identity();
}

}  // namespace

// Builds one triangle used as terrain and as a tie, then checks the picks: nearest layer, a miss,
// one layer only, off centre, scaled and singular instances, posed mobys, refresh and the report,
// many BVH leaves, and a cleared picker. The steps share one level and one picker, in this order.
int main() {
    scene::LevelData level = triangle_level();
    renderer::Camera camera;

    camera.view = renderer::identity();
    camera.projection = renderer::perspective_reversed(1, 1, .05f, 2000);
    check_chrome_replacement(level, camera, level.instances[unsigned(scene::Layer::Ties)][0]);
    scene::ObjectPicker picker;

    test_layers_and_instances(level, picker, camera);
    test_posed_mobys(level, picker, camera);
    test_many_bvh_leaves(level, picker, camera);
    // Geometry replacement invalidates the cached acceleration structure explicitly.
    picker.clear();
    level.instances[unsigned(scene::Layer::Terrain)].clear();
    level.instances[unsigned(scene::Layer::Ties)].clear();
    CHECK(!picker.cast(level, {}, {}, camera));

    return test::result();
}
