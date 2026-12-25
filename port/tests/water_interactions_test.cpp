// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Water pushed by projectiles: which moby classes the rac1 profile counts as water projectiles, the
// sweeps frontend/water_interactions.h makes from them, and the coarse contact test of
// polaris/enhanced/renderer/water_impulse_contact.h. The class ids are the profile's own table, from
// extractor/moby_classes.tsv; the positions and sizes are picked on either side of a contact.
#include <limits>

#include "game/common/frontend/water_interactions.h"
#include "polaris/enhanced/renderer/water_impulse_contact.h"
#include "tests/check.h"
using namespace openrac;

namespace {

// Checks that the profile of `region` lists the water projectiles, and that a projectile makes one
// sweep only from where the same moby was the frame before.
void test_projectile_sweeps(const char* region) {
    const auto& profile = host::game_profile(region);

    // A thrown bomb, the homing shot and others the profile lists.
    for (const int projectile : {121, 305, 153, 172, 41}) {
        CHECK(profile.water_projectile(projectile));
    }

    // No class, and classes the profile leaves out.
    for (const int other : {0, 695, 168, 192, 226}) {
        CHECK(!profile.water_projectile(other));
    }

    host::LiveMoby old;

    old.address = 123;
    old.class_id = 305;
    auto current = old;

    current.matrix[14] = 2;
    std::vector<renderer::WaterImpulse> impulses;

    frontend::water_projectile_impulses(profile, std::array{current}, std::array{old}, impulses);
    CHECK(impulses.size() == 1 && impulses[0].from[2] == 0 && impulses[0].to[2] == 2);
    impulses.clear();
    frontend::water_projectile_impulses(profile, std::array{old}, std::array{old}, impulses);
    CHECK(impulses.empty());

    // A jump too far, or a position that is not a number, makes no sweep.
    for (const auto value : {100.f, std::numeric_limits<float>::quiet_NaN()}) {
        current.matrix[14] = value;
        frontend::water_projectile_impulses(
            profile, std::array{current}, std::array{old}, impulses
        );
        CHECK(impulses.empty());
    }

    current = old;
    current.matrix[14] = 1;
    current.address = 124;
    frontend::water_projectile_impulses(profile, std::array{current}, std::array{old}, impulses);
    CHECK(impulses.empty());  // Spawn slots never sweep from an unrelated position.
    current.address = old.address;
    current.class_id = 121;
    frontend::water_projectile_impulses(profile, std::array{current}, std::array{old}, impulses);
    CHECK(impulses.empty());  // Slot reuse by another projectile type.
    current.class_id = old.class_id;
    impulses.resize(renderer::kWaterImpulseLimit);
    frontend::water_projectile_impulses(profile, std::array{current}, std::array{old}, impulses);
    CHECK(impulses.size() == renderer::kWaterImpulseLimit);
}

// Checks the coarse contact test on a small made-up coast.
void test_impulse_contact() {
    // One body of 4 by 4 cells at the origin; the coast's first value is a cell's height plus 512.
    std::array<std::array<float, 4>, 5> bodies{};

    bodies[1][3] = bodies[2][3] = 4;
    std::array<std::array<float, 4>, 16> coast;

    coast.fill({514, 1, 0, 0});  // Wet, rest Z=2.
    renderer::WaterImpulse shot{{.75f, .75f, 10}, {.75f, .75f, -10}, .25f, .5f};

    CHECK(
        enhanced::water_impulse_contact(bodies, coast, shot)
    );  // Swept crossing, neither endpoint wet.
    shot.from = shot.to = {.75f, .75f, 4};
    CHECK(!enhanced::water_impulse_contact(bodies, coast, shot));
    shot.radius = 2;
    CHECK(
        enhanced::water_impulse_contact(bodies, coast, shot)
    );  // Nearby blast reaches the surface.
    shot.from[0] = shot.to[0] = 100;
    CHECK(!enhanced::water_impulse_contact(bodies, coast, shot));
    shot.from = shot.to = {.75f, .75f, 2};
    coast.fill({});
    CHECK(!enhanced::water_impulse_contact(bodies, coast, shot));  // Dry cell.
    shot.radius = std::numeric_limits<float>::quiet_NaN();
    CHECK(!enhanced::water_impulse_contact(bodies, coast, shot));
}

}  // namespace

// Runs the checks for both rac1 regions, then the contact test.
int main() {
    // PAL and NTSC share these classes, so both give the same answers.
    for (const auto* region : {"rac1-pal", "rac1-ntsc"}) {
        test_projectile_sweeps(region);
    }

    test_impulse_contact();

    return test::result();
}
