// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The world renderers' CPU side: terrain and tie level of detail, culling and
// fog, checked against the rules their headers document.

#include <array>
#include <cmath>

#include "renderer/world/fog.h"
#include "renderer/world/tfrag_lod.h"
#include "renderer/world/tie_lod.h"
#include "tests/check.h"

namespace {

using namespace openrac::renderer;
using namespace openrac::renderer::world;

// Checks the terrain's mode lists, LOD distances and thresholds, and the mode each distance picks.
void tfrag_lod_rule() {
    CHECK(tfrag_mode_list(6) == 2);
    CHECK(tfrag_mode_list(8) == 1);
    CHECK(tfrag_mode_list(0xa) == 1);
    CHECK(tfrag_mode_list(0xe) == 0);
    CHECK(tfrag_mode_list(0x14) == 0);

    // L = 10: D0, D1, D2 = 60, 40, 20 game units.
    const auto d = tfrag_lod_distances(10.0f);

    CHECK(d[0] == 60.0f && d[1] == 40.0f && d[2] == 20.0f);
    const auto t = tfrag_lod_thresholds(10.0f);

    CHECK(t[0] == 61440 && t[1] == 40960 && t[2] == 20480);

    CHECK(tfrag_lod_mode(70000.0f, 1000.0f, false, t) == 6);
    CHECK(tfrag_lod_mode(1000.0f, 100.0f, true, t) == 6);     // base only: always LOD 2
    CHECK(tfrag_lod_mode(60000.0f, 2000.0f, false, t) == 8);  // straddles D0
    CHECK(tfrag_lod_mode(50000.0f, 1000.0f, false, t) == 0xa);
    CHECK(tfrag_lod_mode(41000.0f, 1000.0f, false, t) == 0xe);  // straddles D1
    CHECK(tfrag_lod_mode(30000.0f, 100.0f, false, t) == 0x10);
    CHECK(tfrag_lod_mode(1000.0f, 100.0f, false, t) == 0x14);
}

// Returns a cube's cull data: its bounding sphere at (x, y, z) of radius `r` and its 8 corners.
TfragCull box(float x, float y, float z, float r) {
    TfragCull c;

    c.sphere = {x, y, z, r};
    int i = 0;

    // Every corner, one sign of each axis at a time.
    for (const float dx : {-r, r}) {
        // Both signs of y.
        for (const float dy : {-r, r}) {
            // Both signs of z.
            for (const float dz : {-r, r}) {
                c.corners[static_cast<std::size_t>(i++)] = {x + dx, y + dy, z + dz};
            }
        }
    }

    return c;
}

// Checks that a terrain block is drawn, culled or clipped by where it is against the view.
void tfrag_cull() {
    const auto t = tfrag_lod_thresholds(10.0f);
    // A camera at the origin looking down +z, with no rotation.
    const Vec3 eye{0.0f, 0.0f, 0.0f};
    const std::array<Vec3, 3> rows{Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
    const float far_cull = 512000.0f;

    // Wholly inside the view: the LOD rule.
    CHECK(tfrag_proc(box(0, 0, 30000, 100), eye, rows, t, 1.0f, 1.0f, far_cull) == 0x10);
    // Behind the camera, beyond the far cull, outside a side plane.
    CHECK(tfrag_proc(box(0, 0, -30000, 100), eye, rows, t, 1.0f, 1.0f, far_cull) == kTfragCulled);
    CHECK(tfrag_proc(box(0, 0, 600000, 100), eye, rows, t, 1.0f, 1.0f, far_cull) == kTfragCulled);
    CHECK(
        tfrag_proc(box(50000, 0, 30000, 100), eye, rows, t, 1.0f, 1.0f, far_cull) == kTfragCulled
    );
    // Across the near plane: the clipping path.
    CHECK(tfrag_proc(box(0, 0, 0, 100), eye, rows, t, 1.0f, 1.0f, far_cull) == kTfragClip);
}

// Checks the tie LOD and the blend between two LODs near each distance.
void tie_lod_rule() {
    const std::array<float, 3> dist{10.0f, 20.0f, 40.0f};

    CHECK((tie_lod(5.0f, dist) == TieLodPick{0, 0.0f, 0.0f, 256.0f}));
    CHECK((tie_lod(10.0f, dist) == TieLodPick{0, 0.0f, 0.0f, 256.0f}));
    CHECK((tie_lod(50.0f, dist) == TieLodPick{2, 0.0f, 0.0f, 256.0f}));
    CHECK((tie_lod(15.0f, dist) == TieLodPick{0, 0.5f, 128.0f, 128.0f}));
    CHECK((tie_lod(30.0f, dist) == TieLodPick{1, 0.5f, 128.0f, 128.0f}));
    CHECK((tie_lod(40.0f, dist) == TieLodPick{1, 1.0f, 256.0f, 0.0f}));
}

// Checks when a tie is culled, the depth it is drawn at, and the record of a culled tie.
void tie_culling() {
    CHECK(!tie_cull({0, 0, 10}, 1.0f, 0.0f, 1.0f, 1.0f));     // no draw distance
    CHECK(!tie_cull({0, 0, 200}, 1.0f, 100.0f, 1.0f, 1.0f));  // beyond it
    CHECK(!tie_cull({0, 0, -5}, 1.0f, 100.0f, 1.0f, 1.0f));   // in front of the near plane
    CHECK(!tie_cull({50, 0, 10}, 1.0f, 100.0f, 1.0f, 1.0f));  // outside a side
    CHECK(tie_cull({0, 0, 10}, 1.0f, 100.0f, 1.0f, 1.0f) == 10.0f);
    CHECK(tie_cull({0, 0, 0}, 1.0f, 100.0f, 1.0f, 1.0f) == 0.0f);  // depth clamped at 0

    const WorldFog fog;
    const auto culled = tie_record({0, 0, 200}, 1.0f, 100.0f, {10, 20, 40}, fog, 1.0f, 1.0f);

    CHECK(culled[0] == kTieCulled && culled[1] == 0 && culled[2] == 0 && culled[3] == 0);
}

// Checks the fog's line from the near to the far intensity, its parameters and the tie's fog.
void fog_line() {
    // No fog at the camera, full fog at 100 units.
    WorldFog fog;

    fog.near_dist = 0.0f;
    fog.far_dist = 100.0f * kUnits;
    fog.near_intensity = 255.0f;
    fog.far_intensity = 0.0f;
    CHECK(fog.vertex_f(0.0f) == 255.0f);
    CHECK(fog.vertex_f(fog.far_dist) == 0.0f);
    CHECK(std::fabs(fog.vertex_f(50.0f * kUnits) - 127.5f) < 0.01f);
    CHECK(fog.vertex_f(1e9f) == 0.0f);  // clamped
    CHECK(fog.vertex_f(-1e9f) == 255.0f);

    const auto p = fog_params(fog);

    CHECK(p[2] == 0.0f && p[3] == 255.0f);
    CHECK(std::fabs(p[0] * 50.0f * kUnits + p[1] - 127.5f) < 0.01f);

    CHECK(tie_fog_value(0.0f, fog) == 255);
    CHECK(tie_fog_value(200.0f, fog) == 0);
    CHECK(tie_fog_value(50.0f, fog) == 127);

    // The tie record carries F above the LOD.
    const auto r = tie_record({0, 0, 50}, 1.0f, 100.0f, {10, 20, 40}, fog, 1.0f, 1.0f);

    CHECK(r[0] == (2u | (127u << 8)));
}

// The level scene's clamp is the programs': F = max(min(F, near), far), so a near intensity under
// the far one never fogs past the far intensity, and a far intensity of 255 fogs nothing (the
// Electrolyzer puzzles use near 100, far 255).
void scene_fog() {
    const auto level = scene_fog_params(0.0f, 100.0f * kUnits, 255.0f, 102.0f);

    CHECK(level.has_value());

    // The parameters are read only when there are some; the check above fails otherwise.
    if (level) {
        CHECK((*level)[2] == 102.0f && (*level)[3] == 255.0f);
        CHECK(std::fabs((*level)[0] * 50.0f * kUnits + (*level)[1] - 178.5f) < 0.01f);
    }

    CHECK(!scene_fog_params(0.0f, 100.0f * kUnits, 100.0f, 255.0f).has_value());
    CHECK(!scene_fog_params(0.0f, 100.0f * kUnits, 255.0f, 255.0f).has_value());
    CHECK(!scene_fog_params(50.0f, 50.0f, 255.0f, 0.0f).has_value());

    // Near under far, far under 255: the far intensity everywhere.
    const auto inverted = scene_fog_params(0.0f, 100.0f * kUnits, 100.0f, 200.0f);

    CHECK(inverted.has_value());

    // The parameters are read only when there are some; the check above fails otherwise.
    if (inverted) {
        CHECK((*inverted)[2] == 200.0f && (*inverted)[3] == 200.0f);
    }

    // Full fog everywhere stays on.
    const auto full = scene_fog_params(0.0f, 1.0f, 0.0f, 0.0f);

    CHECK(full.has_value() && (*full)[2] == 0.0f && (*full)[3] == 0.0f);
}

}  // namespace

// Runs each check of the world renderers' CPU side.
int main() {
    tfrag_lod_rule();
    tfrag_cull();
    tie_lod_rule();
    tie_culling();
    fog_line();
    scene_fog();

    return openrac::test::result();
}
