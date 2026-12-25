// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A mod's material on a moby as the renderer carries it (interface 1.23): packed with the shine
// distance into the instance's `lights` (scene::pack_moby_lights) and read back as mesh.vert reads
// it, for every shine distance a moby can have; a lit tie's `lights` untouched.
#include <array>
#include <cmath>
#include <cstdint>

#include "check.h"
#include "polaris/features/scene/level.h"

using namespace openrac;

namespace {

// OPENRAC_MOBY_MATERIAL_NONE, _TINT, _PLATINUM and _OBSIDIAN (sdk/include/openrac/openrac_mod.h).
constexpr std::uint16_t kNone = 0;
constexpr std::uint16_t kTint = 1;
constexpr std::uint16_t kPlatinum = 2;
constexpr std::uint16_t kObsidian = 3;

// What mesh.vert makes of `lights`: the mod's material and the shine distance (0: none).
struct Read {
    int material = 0;  // The mod's material code.
    int distance = 0;  // The shine distance, 0 for none.
};

// Returns `lights` read as mesh.vert reads it, in floats as the shader has them.
Read read_lights(int packed) {
    const float lights = static_cast<float>(packed);
    const float code = lights < -0.5f ? -lights - 1.0f : 0.0f;

    const float material =
        std::floor(code / static_cast<float>(scene::kMobyMaterialLightsStep) + 0.001f);
    const float distance = code - static_cast<float>(scene::kMobyMaterialLightsStep) * material;

    // NOLINTNEXTLINE(bugprone-incorrect-roundings): mesh.vert's own int(x + 0.5)
    return {static_cast<int>(material + 0.5f), static_cast<int>(distance + 0.5f)};
}

// A moby's shine distance is its byte at +0x73: none (-1) or 1 to 255, -1 - distance.
constexpr int kDistances = 256;

// Returns the paint codes the tests use: paint (1.34) at the least and the most glow, and with an
// accent (1.38) of none, black, the highest and one between, whose codes run to 8223.
std::array<std::uint16_t, 5> paint_codes() {
    return {
        scene::paint_material(0),
        scene::paint_material(15),
        scene::paint_material(0, true, 0x000000),
        scene::paint_material(7, true, 0x40F0FF),
        scene::paint_material(15, true, 0xFFFFFF),
    };
}

// Checks the paint codes: the glow level in the low bits, the accent's top 3 bits a channel above.
void test_paint_codes() {
    const std::array<std::uint16_t, 5> painted = paint_codes();

    CHECK(painted[0] == scene::kModMaterialPaint && painted[1] == scene::kModMaterialPaint + 15);
    CHECK(painted[2] == scene::kModMaterialPaint + 16);
    CHECK(painted[4] == 8223);

    // The accent of 0x40F0FF keeps its top 3 bits a channel: 010, 111, 111.
    CHECK(painted[3] == scene::kModMaterialPaint + 7 + 16 * (1 + (2 << 6 | 7 << 3 | 7)));

    // The accent's colour does not move the glow level, and the level does not move the accent.
    CHECK(scene::paint_material(3, true, 0x804020) != scene::paint_material(4, true, 0x804020));
    CHECK(scene::paint_material(3, true, 0x804020) != scene::paint_material(3, true, 0x804040));
}

// Checks that `material` packed with each shine distance reads back as it went in.
void check_every_distance(std::uint16_t material) {
    // The distances 0 (none) to 255.
    for (int distance = 0; distance < kDistances; ++distance) {
        const Read r = read_lights(scene::pack_moby_lights(-1 - distance, material));

        CHECK(r.material == material && r.distance == distance);
    }
}

// Checks that every material with every distance comes back as it went in.
void test_every_material_and_distance_round_trip() {
    const std::array<std::uint16_t, 5> painted = paint_codes();

    // Each plain material and each paint code goes through every distance.
    for (const std::uint16_t material :
         {kNone,
          kTint,
          kPlatinum,
          kObsidian,
          painted[0],
          painted[1],
          painted[2],
          painted[3],
          painted[4]}) {
        check_every_distance(material);
    }
}

// Checks that no material, and a lit tie's light colour, leave `lights` as it was.
void test_lights_without_a_material_are_kept() {
    // No material leaves `lights` as it was.
    CHECK(scene::pack_moby_lights(-25, 0) == -25);
    // A lit tie's first light colour is never a material.
    CHECK(scene::pack_moby_lights(7, kPlatinum) == 7);
    CHECK(read_lights(7).material == 0);
    // An instance carries none unless the frontend gives it one.
    CHECK(scene::Instance{}.mod_material == 0);
    CHECK(sizeof(scene::Instance{}.mod_material) >= 2);
}

}  // namespace

// Runs the tests in order.
int main() {
    test_paint_codes();
    test_every_material_and_distance_round_trip();
    test_lights_without_a_material_are_kept();

    return test::result();
}
