// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests scene::kMobyPassSteps (polaris/features/scene/moby_passes.h): the mobys' colour passes write depth as the
// GS's TEST 0x5360b does, so a near glow face hides the far ones (the parked ship's thrusters).

#include <cstddef>
#include <utility>

#include "polaris/features/scene/moby_passes.h"
#include "polaris/features/world/gs_pass.h"
#include "tests/check.h"

namespace {

using namespace openrac::scene;

// Checks one step's depth write and glow split by its pass, counting the glow and effect draws in
// `glow_draws` and `effect_draws`.
void check_step_depth(const MobyPassStep& step, int& glow_draws, int& effect_draws) {
    // A glow draw writes depth only in its first half, the faces at or above the reference.
    if (step.pass == kMobyGlow) {
        ++glow_draws;
        CHECK(step.depth_write == (step.glow_split == 1));
    } else if (step.pass == kMobyEffects) {
        // The effect mobys are split the same way, so neither of their draws is unsplit.
        ++effect_draws;
        CHECK(step.glow_split != 0);
        CHECK(step.depth_write == (step.glow_split == 1));
    } else if (step.pass == kMobyTranslucent) {
        // So are the part-transparent texels of the solid mobys (the sewer crystals' mounds, which
        // the water behind them covered).
        CHECK(step.glow_split != 0);
        CHECK(step.depth_write == (step.glow_split == 1));
    } else if (step.pass == kMobySolid) {
        // The solid faces always write depth and are not split.
        CHECK(step.depth_write);
        CHECK(step.glow_split == 0);
    } else {
        // Every other blended pass writes no depth.
        CHECK(!step.depth_write);
    }
}

// The solid faces write depth; the glow faces and the blended mobys at or above their reference
// write it before the rest of them and every other blended pass, which write none.
void test_glow_writes_depth_before_the_blended_passes() {
    int glow_draws = 0;
    int effect_draws = 0;
    bool depth_written_after_blended = false;
    bool blended_seen = false;

    // Walk the steps in draw order, counting the glow and effect draws and the first blended one.
    for (const MobyPassStep& step : kMobyPassSteps) {
        check_step_depth(step, glow_draws, effect_draws);
        blended_seen |= !step.depth_write;
        depth_written_after_blended |= blended_seen && step.depth_write;
    }

    CHECK(glow_draws == 2);
    CHECK(effect_draws == 2);
    CHECK(!depth_written_after_blended);
    CHECK(kMobyPassSteps[0].pass == kMobySolid);
    CHECK(kMobyPassSteps[1].pass == kMobyGlow && kMobyPassSteps[1].glow_split == 1);
}

// The split is the mobys' TEST_1 reference: alpha GEQUAL 0x60 writes Z, the rest colour only; a
// moby fading at its draw distance has 0x08.
void test_the_reference_is_the_moby_test() {
    constexpr auto kTest =
        openrac::renderer::world::Test1::decode(openrac::renderer::world::test1::kWorld);
    CHECK(kTest.is_z_write_split());
    CHECK(kTest.aref == 0x60);
    constexpr auto kFading =
        openrac::renderer::world::Test1::decode(openrac::renderer::world::test1::kMobyFading);
    CHECK(kFading.is_z_write_split());
    CHECK(kFading.aref == 0x08);
}

// In the opacity split, each pass's opaque fragments draw before its blended ones, with the same
// depth write and glow split.
void test_opaque_fragments_precede_blended_fragments() {
    CHECK(kMobyOpaqueSplitSteps[0].pass == kMobySolid);

    // Steps 1 and 3, then 2 and 4, are the opaque and blended halves of one pass.
    for (const auto [opaque, blended] : {std::pair{1, 3}, std::pair{2, 4}}) {
        const auto& early = kMobyOpaqueSplitSteps[opaque];
        const auto& late = kMobyOpaqueSplitSteps[blended];

        CHECK(early.pass == late.pass);
        CHECK(early.depth_write && late.depth_write);
        CHECK(early.glow_split == late.glow_split);
        CHECK(early.opacity_split == 1 && late.opacity_split == -1);
    }
}

void test_effect_alpha_split_bounds() {
    constexpr float reference = 0.75f;
    const MobyPassStep depth{kMobyEffects, 1, true};
    const MobyPassStep blend{kMobyEffects, 2, false};
    const MobyPassStep opaque{kMobyEffects, 1, true, 1};
    const MobyPassStep nonopaque{kMobyEffects, 1, true, -1};

    CHECK(!effect_alpha_split_possible(depth, 0, 0.5f, reference, false));
    CHECK(effect_alpha_split_possible(depth, 0, reference, reference, false));
    CHECK(effect_alpha_split_possible(blend, reference, 1.f, reference, false));
    CHECK(!effect_alpha_split_possible(blend, 0.9f, 1.f, reference, false));
    CHECK(!effect_alpha_split_possible(opaque, 0, 0.9f, reference, false));
    CHECK(effect_alpha_split_possible(opaque, 0, 1.f, reference, false));
    CHECK(!effect_alpha_split_possible(nonopaque, 1.f, 1.f, reference, true));
    CHECK(effect_alpha_split_possible(nonopaque, 1.f, 1.f, reference, false));
}

}  // namespace

// Runs the tests in the order they are written.
int main() {
    test_glow_writes_depth_before_the_blended_passes();
    test_the_reference_is_the_moby_test();
    test_opaque_fragments_precede_blended_fragments();
    test_effect_alpha_split_bounds();

    return openrac::test::result();
}
