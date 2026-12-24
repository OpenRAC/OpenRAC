// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The moby distance fade and cull (game/common/moby_proc.h, game/rac1/game_state.h): the port's
// replay against a copy of hostgen's translation of MobyProc's distance steps, with Draw
// distance's scale, Unlimited, the free camera's reach and a view block that is missing; and the
// nanotech orb's glow emitter. The expected values come from that translation, run here, and from
// the fade's arithmetic.

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <random>
#include <vector>

#include "game/common/moby_proc.h"
#include "game/common/profile.h"
#include "game/rac1/game_state.h"
#include "openrac/ps2float.h"
#include "tests/check.h"

namespace {
using namespace openrac;

// Returns the bits of `f`.
std::uint32_t bits_of(float f) {
    std::uint32_t u = 0;

    std::memcpy(&u, &f, sizeof(u));
    return u;
}

// Returns the float whose bits are `u`.
float float_of(std::uint32_t u) {
    float f = 0.0f;

    std::memcpy(&f, &u, sizeof(f));
    return f;
}

// MobyProc's per-moby distance steps as hostgen's asmc translates them (NTSC-U 0x211B60 on, the
// asm shadow's statements kept in order, lanes and 64-bit sign tests included).
std::optional<std::uint8_t> asmc_moby_proc(
    const std::uint8_t* moby, const renderer::Vec3& eye, const host::GameState::MobyView& view
) {
    float vf1[4];
    float vf2[3];
    float vf3[2];
    float vf24[3];
    float vf19[2];

    std::memcpy(vf1, moby, sizeof(vf1));

    // The eye times 1024, lane by lane (vmul).
    for (int i = 0; i < 3; ++i) {
        vf24[i] = openrac_ps2_mul(eye[i], 1024.0f);
    }

    std::int16_t lh = 0;

    std::memcpy(&lh, moby + 0x32, sizeof(lh));
    // pminw with the cap, dsll32 by 10 (r2 << 42), qmtc2: the y lane is the low word of r2 << 10.
    const std::int32_t lane = std::min<std::int32_t>(lh, view.draw_cap);
    const auto r2 = static_cast<std::uint64_t>(static_cast<std::int64_t>(lane)) << 42;
    const auto vf4y = static_cast<std::uint32_t>(r2 >> 32);

    // The sphere less the eye, lane by lane (vsub).
    for (int i = 0; i < 3; ++i) {
        vf2[i] = openrac_ps2_sub(vf1[i], vf24[i]);
    }

    vf3[0] = openrac_ps2_mul(1.0f, vf1[3]);
    vf3[1] = openrac_ps2_mul(-1.0f, vf1[3]);
    vf19[1] = openrac_ps2_itof(static_cast<std::int32_t>(vf4y));
    const auto& a = view.depth_axis;
    float acc = openrac_ps2_mul(a[0], vf2[0]);

    acc = openrac_ps2_add(acc, openrac_ps2_mul(a[1], vf2[1]));
    const float z = openrac_ps2_add(acc, openrac_ps2_mul(a[2], vf2[2]));

    vf19[1] = openrac_ps2_sub(vf19[1], vf1[3]);
    vf19[0] = view.near_plane;
    vf1[0] = openrac_ps2_add(vf3[0], z);
    vf1[1] = openrac_ps2_add(vf3[1], z);
    vf3[0] = openrac_ps2_sub(vf19[0], vf1[0]);
    vf3[1] = openrac_ps2_sub(vf19[1], vf1[1]);
    const std::uint64_t r1 = bits_of(vf3[0]) | (std::uint64_t{bits_of(vf3[1])} << 32);

    // bltz on the far lane's sign: culled.
    if (static_cast<std::int64_t>(r1) < 0) {
        return std::nullopt;
    }

    // bgez on the near lane's sign: culled.
    if (static_cast<std::int64_t>(r1 << 32) >= 0) {
        return std::nullopt;
    }

    vf3[1] = float_of(static_cast<std::uint32_t>(openrac_ps2_ftoi(vf3[1])));
    const std::uint64_t r = (bits_of(vf3[0]) | (std::uint64_t{bits_of(vf3[1])} << 32)) >> 39;
    const auto fade = std::min<std::int32_t>(static_cast<std::int32_t>(r), 0x80);

    return static_cast<std::uint8_t>(fade);
}

// Writes the bounding `sphere` (centre and radius) and the draw `distance` into the moby record.
void place(std::uint8_t* moby, const float sphere[4], std::int16_t distance) {
    std::memcpy(moby, sphere, 16);
    std::memcpy(moby + 0x32, &distance, sizeof(distance));
}

// The random source of matches_the_asm and the ranges it draws from.
struct RandomCases {
    std::mt19937 rng{1161};                                   // Seeded, so every run is the same.
    std::uniform_real_distribution<float> unit{-1.0f, 1.0f};  // A unit range.
    std::uniform_real_distribution<float> spot{-600.0f, 600.0f};  // A camera coordinate.
    std::uniform_real_distribution<float> deep{-40.0f, 300.0f};   // A depth ahead of the camera.
    std::uniform_int_distribution<int> distance{-8, 400};         // A moby's draw distance.
};

// How many random cases took each branch of the fade.
struct Branches {
    int culled = 0;  // Not drawn.
    int fading = 0;  // Drawn faded, under 0x80.
    int whole = 0;   // Drawn whole.
};

// Returns the component of `axis` the sphere is moved across by on coordinate `i`: a direction
// across the axis.
float across_component(const renderer::Vec3& axis, int i) {
    // z takes x; x takes y, negated; y takes z.
    if (i == 2) {
        return axis[0];
    }

    return i == 0 ? -axis[1] : axis[2];
}

// Checks random case `n`: a camera, a view and a moby, the replay against the translation; counts
// the branch it took in `branches`.
void check_random_case(RandomCases& random, int n, Branches& branches) {
    std::mt19937& rng = random.rng;
    host::GameState state;
    renderer::Vec3 axis{random.unit(rng), random.unit(rng), random.unit(rng)};
    const float length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);

    // An axis too short to normalise is skipped.
    if (length < 0.1f) {
        return;
    }

    // The axis made one unit long.
    for (auto& c : axis) {
        c /= length;
    }

    state.camera_position = {random.spot(rng), random.spot(rng), random.spot(rng) * 0.2f};
    state.forward = axis;
    host::GameState::MobyView view;

    view.depth_axis = {axis[0], axis[1], axis[2]};
    view.draw_cap = n % 7 == 0 ? std::uniform_int_distribution<int>(0, 200)(rng) : 0x7FFF;
    view.near_plane = n % 3 == 0 ? 0.0f : 0.1f * 1024.0f;
    state.moby_view = view;
    const auto dd = static_cast<std::int16_t>(random.distance(rng));

    // Near the fade's edge often: the sphere's far side within the last 16 units.
    const float depth =
        n % 2 == 0 ? random.deep(rng)
                   : static_cast<float>(dd) - 18.0f + 20.0f * (random.unit(rng) + 1.0f) * 0.5f;
    const float side = random.unit(rng) * depth * 0.5f;
    const float radius = std::fabs(random.unit(rng)) * 6.0f;
    float sphere[4];

    // Each of the sphere's three coordinates: along the axis, then across it.
    for (int i = 0; i < 3; ++i) {
        const float across = across_component(axis, i);

        sphere[i] = (state.camera_position[i] + axis[i] * depth + across * side) * 1024.0f;
    }

    sphere[3] = radius * 1024.0f;
    std::uint8_t moby[0x100] = {};

    place(moby, sphere, dd);
    const auto expect = asmc_moby_proc(moby, state.camera_position, view);
    const auto got = game::rac1::moby_distance_fade(moby, state);

    CHECK(expect == got);

    // Counted by the branch it took.
    if (!expect) {
        ++branches.culled;
    } else if (*expect < 0x80) {
        ++branches.fading;
    } else {
        ++branches.whole;
    }
}

// The port's replay agrees with the translation on random spheres, cameras and views, the fade's
// last 16 units included.
void matches_the_asm() {
    RandomCases random;
    Branches branches;

    // 200000 random cases.
    for (int n = 0; n < 200000; ++n) {
        check_random_case(random, n, branches);
    }

    // Every branch was taken many times.
    CHECK(branches.culled > 1000 && branches.fading > 1000 && branches.whole > 1000);
}

// Hand-picked cases: the fade over the last 16 units, the cap, the eye inside the sphere.
void the_last_16_units() {
    host::GameState state;

    state.camera_position = {100.0f, 0.0f, 0.0f};
    state.forward = {1.0f, 0.0f, 0.0f};
    state.moby_view = host::GameState::MobyView{{1.0f, 0.0f, 0.0f}, 0x7FFF, 0.1f * 1024.0f};
    std::uint8_t moby[0x100] = {};

    const auto at = [&](float depth, float r, std::int16_t dd) {
        const float sphere[4] = {(100.0f + depth) * 1024.0f, 0.0f, 0.0f, r * 1024.0f};
        place(moby, sphere, dd);
        return game::rac1::moby_distance_fade(moby, state);
    };
    CHECK(at(40.0f, 1.0f, 64) == std::uint8_t{0x80});  // 22 units short of the edge
    CHECK(at(56.0f, 0.0f, 64) == std::uint8_t{0x40});  // 8 of the last 16 units left
    CHECK(at(63.0f, 0.0f, 64) == std::uint8_t{0x08});
    CHECK(!at(65.0f, 0.0f, 64));                       // past it
    CHECK(at(-0.5f, 1.0f, 64) == std::uint8_t{0x80});  // the eye inside the sphere
    CHECK(!at(-5.0f, 1.0f, 64));                       // behind the eye
    state.moby_view->draw_cap = 48;                    // the cap wins over +0x32
    CHECK(at(40.0f, 0.0f, 64) == std::uint8_t{0x40});
    CHECK(!at(50.0f, 0.0f, 64));
    // Pokitaru's class 1161 turned by -5 pi: thousands of units to the side, culled by the sides.
    // Seen at a right angle (a player's camera): its depth is within the draw distance.
    state.camera_position = {507.0f, 411.0f, 232.0f};
    state.forward = {-0.474f, 0.877f, 0.0f};
    state.moby_view = host::GameState::MobyView{{-0.474f, 0.877f, 0.0f}, 0x7FFF, 0.1f * 1024.0f};
    const float far_side[4] =
        {9286.5f * 1024.0f, 5217.6f * 1024.0f, 235.1f * 1024.0f, 1.08f * 1024.0f};
    place(moby, far_side, 64);
    CHECK(!game::rac1::moby_distance_fade(moby, state));
    // A sphere never built (all zero) is a point at the origin, as MobyProc reads it: Hrugis
    // Cloud's turret arms (class 0x134F, draw distance 0x1FF), seen from the start of the level.
    state.camera_position = {425.0f, 470.0f, 503.0f};
    state.forward = {1.0f, 0.0f, 0.0f};
    state.moby_view = host::GameState::MobyView{{1.0f, 0.0f, 0.0f}, 960, 0.1f * 1024.0f};
    const float none[4] = {};

    place(moby, none, 0x1FF);
    CHECK(!asmc_moby_proc(moby, state.camera_position, *state.moby_view));
    CHECK(!game::rac1::moby_distance_fade(moby, state));
    // Looking back at the origin, it is past the draw distance.
    state.forward = {-0.53f, -0.58f, -0.62f};
    state.moby_view->depth_axis = state.forward;
    CHECK(!asmc_moby_proc(moby, state.camera_position, *state.moby_view));
    CHECK(!game::rac1::moby_distance_fade(moby, state));
}

// Where the orb test lays out the orb's moby and its pvars in RAM.
constexpr std::uint32_t kOrb = 0x1000;
constexpr std::uint32_t kVars = 0x1100;

// Writes `value` at game address `address` of `ram`.
template <typename T>
void write_ram(std::vector<std::uint8_t>& ram, std::uint32_t address, T value) {
    std::memcpy(ram.data() + address, &value, sizeof(value));
}

// Puts the orb in `state` and checks the capture: no moby, and the orb only while it is active.
void check_orb_state(
    std::vector<std::uint8_t>& ram, const game::rac1::GameAddresses& addresses, std::uint8_t state
) {
    write_ram(ram, kOrb + 0x20, state);
    const auto captured = game::rac1::read_game_state(ram, addresses);

    CHECK(captured.mobys.empty());

    // Only the active states show the orb.
    if (state == 1 || state == 2) {
        CHECK(captured.nanotech_orbs == (std::vector<renderer::Vec3>{{10, 20, 30.75f}}));
    } else {
        CHECK(captured.nanotech_orbs.empty());
    }
}

// Captures exactly one bobbing emitter for the glow-only pickup while it is active.
void test_nanotech_orb_without_mesh(const game::rac1::GameAddresses& addresses) {
    std::vector<std::uint8_t> ram(0x200000);

    write_ram(ram, addresses.moby_first, kOrb);
    write_ram(ram, addresses.moby_end, kOrb + 0x100);
    write_ram(ram, kOrb + 0x10, renderer::Vec3{10.0f, 20.0f, 30.0f});
    write_ram(ram, kOrb + 0x78, kVars);
    write_ram(ram, kOrb + 0xA6, std::uint16_t{806});
    write_ram(ram, kVars, 0.25f);

    // Each orb state, active (1, 2) or not.
    for (const auto state : std::array<std::uint8_t, 5>{0, 1, 2, 3, 0xFE}) {
        check_orb_state(ram, addresses, state);
    }

    write_ram(ram, kOrb + 0x20, std::uint8_t{1});
    write_ram(ram, kVars, -0.25f);
    CHECK(
        game::rac1::read_game_state(ram, addresses).nanotech_orbs
        == (std::vector<renderer::Vec3>{{10, 20, 30.25f}})
    );
}

// A camera at x 100 looking down +x, with the view block known, Draw distance's `scale` and the
// view's `draw_cap` (0x7FFF: no cap).
host::GameState scaled_view(float scale, std::int32_t draw_cap = 0x7FFF) {
    host::GameState state;
    // The near plane 0.1 units in the game's 1/1024 units.
    host::GameState::MobyView view{{1.0f, 0.0f, 0.0f}, draw_cap, 0.1f * 1024.0f};

    state.camera_position = {100.0f, 0.0f, 0.0f};
    state.forward = {1.0f, 0.0f, 0.0f};
    view.scale = scale;
    state.moby_view = view;

    return state;
}

// The fade of a moby `depth` units ahead of `state`'s camera, radius `r`, draw distance `dd`.
std::optional<std::uint8_t> ahead(
    const host::GameState& state, float depth, float r, std::int16_t dd
) {
    std::uint8_t moby[0x100] = {};
    const float sphere[4] = {(100.0f + depth) * 1024.0f, 0.0f, 0.0f, r * 1024.0f};

    place(moby, sphere, dd);
    return host::moby_proc_distance_fade(moby, state);
}

// Draw distance scaled by 2: the reach is twice +0x32 and the fade runs over its last 16 units
// (fade = (reach - depth) * 1024 >> 7, at most 0x80).
void test_a_scaled_reach_fades_over_its_last_16_units() {
    const host::GameState state = scaled_view(2.0f);

    // 64 * 2 = 128 units of reach: 28 short of it, whole.
    CHECK(ahead(state, 100.0f, 1.0f, 64) == std::uint8_t{0x80});
    // 8 units short: 8 * 1024 >> 7 = 0x40.
    CHECK(ahead(state, 120.0f, 1.0f, 64) == std::uint8_t{0x40});
    // 1 unit short: 1024 >> 7 = 8.
    CHECK(ahead(state, 127.0f, 1.0f, 64) == std::uint8_t{0x08});
    // Past it.
    CHECK(!ahead(state, 129.0f, 1.0f, 64));
    // The radius does not reach farther: the far test is reach less the centre's depth, as the
    // game's (reach - r) - (z - r) (pinned as found).
    CHECK(!ahead(state, 129.0f, 10.0f, 64));
}

// Scaled or Unlimited, a moby wholly nearer than the near plane, or with no draw distance, is
// culled.
void test_a_scaled_reach_keeps_the_near_plane_and_the_zero_distance() {
    // 2: twice the reach; 0: Unlimited.
    for (const float scale : {2.0f, 0.0f}) {
        const host::GameState state = scaled_view(scale);

        // 5 units behind the eye, radius 1: its near side is behind the near plane.
        CHECK(!ahead(state, -5.0f, 1.0f, 64));
        CHECK(!ahead(state, 10.0f, 1.0f, 0));
        CHECK(!ahead(state, 10.0f, 1.0f, -3));
    }

    // The cap below 1 culls too.
    const host::GameState capped = scaled_view(2.0f, 0);

    CHECK(!ahead(capped, 10.0f, 1.0f, 64));
}

// Unlimited (a scale of 0 or less) draws whole up to 4096 units, the nearest point of the sphere.
void test_unlimited_reaches_4096_units_whole() {
    // 0 and -1 both stand for Unlimited.
    for (const float scale : {0.0f, -1.0f}) {
        const host::GameState state = scaled_view(scale);

        // 4000 units out, far past its 64: whole.
        CHECK(ahead(state, 4000.0f, 1.0f, 64) == std::uint8_t{0x80});
        // Its centre 4097 units out, its nearest point 4095: still whole.
        CHECK(ahead(state, 4097.0f, 2.0f, 64) == std::uint8_t{0x80});
        // Its nearest point 4199 units out: past the reach.
        CHECK(!ahead(state, 4200.0f, 1.0f, 64));
    }
}

// Without the view block the host's floats decide: whole or culled, never a fade, the radius
// counted only on the near side.
void test_without_the_view_block_the_host_decides() {
    host::GameState state = scaled_view(1.0f);

    state.moby_view.reset();
    // 40 of its 64 units: whole; 63 and exactly 64: still whole, with no fade (pinned as found).
    CHECK(ahead(state, 40.0f, 1.0f, 64) == std::uint8_t{0x80});
    CHECK(ahead(state, 63.0f, 1.0f, 64) == std::uint8_t{0x80});
    CHECK(ahead(state, 64.0f, 1.0f, 64) == std::uint8_t{0x80});
    // Its centre past 64: culled, however far its radius reaches back (pinned as found).
    CHECK(!ahead(state, 64.5f, 10.0f, 64));
    // Near side at the eye or behind it (depth + radius <= 32 / 1024): culled; 0.5 ahead: whole.
    CHECK(!ahead(state, -1.0f, 1.0f, 64));
    CHECK(ahead(state, -1.0f, 1.5f, 64) == std::uint8_t{0x80});
    // A sphere that is not a number.
    CHECK(!ahead(state, std::numeric_limits<float>::quiet_NaN(), 1.0f, 64));
}

// Without the view block the side cull still applies: 1000 units to the side at a depth of 10 is
// past the cone of tangent 8 ((10 + 1) * 8 + 1 = 89 units wide there).
void test_without_the_view_block_the_sides_cull() {
    host::GameState state = scaled_view(1.0f);

    state.moby_view.reset();
    std::uint8_t moby[0x100] = {};
    const float side[4] = {110.0f * 1024.0f, 1000.0f * 1024.0f, 0.0f, 1024.0f};

    // 2000: a draw distance past the side's reach, so only the side cull can cull it.
    place(moby, side, 2000);
    CHECK(!host::moby_proc_distance_fade(moby, state));
    // 80 units to the side: within 89, drawn.
    const float near_side[4] = {110.0f * 1024.0f, 80.0f * 1024.0f, 0.0f, 1024.0f};

    place(moby, near_side, 2000);
    CHECK(host::moby_proc_distance_fade(moby, state) == std::uint8_t{0x80});
}

// A sphere never built (all zero) keeps the game's own reach at every Draw distance: Hrugis Cloud's
// turret boxes (class 0x134F, draw distance 511) 600 units from the origin, looking at it.
void test_an_unbuilt_sphere_keeps_the_game_reach() {
    std::uint8_t moby[0x100] = {};
    const float unbuilt[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const float built[4] = {0.0f, 0.0f, 0.0f, 1024.0f};

    // 4 (400%), 2 and Unlimited, then Original.
    for (const float scale : {4.0f, 2.0f, 0.0f, 1.0f}) {
        host::GameState state = scaled_view(scale);

        state.camera_position = {-600.0f, 0.0f, 0.0f};
        place(moby, unbuilt, 511);
        CHECK(!host::moby_proc_distance_fade(moby, state));
        // Nearer than its 511 units: drawn, as MobyProc draws it.
        state.camera_position = {-300.0f, 0.0f, 0.0f};
        CHECK(host::moby_proc_distance_fade(moby, state) == std::uint8_t{0x80});
    }

    // A built sphere at the same place still takes the setting's reach.
    host::GameState state = scaled_view(4.0f);

    state.camera_position = {-600.0f, 0.0f, 0.0f};
    place(moby, built, 511);
    CHECK(host::moby_proc_distance_fade(moby, state) == std::uint8_t{0x80});
}

// An unbuilt sphere within the reach's depth but off the picture's side is culled, as MobyProc's
// side test culls the origin: the Hrugis Cloud boxes showed when the camera looked past the origin.
void test_an_unbuilt_sphere_off_the_side_is_culled() {
    std::uint8_t moby[0x100] = {};
    const float unbuilt[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    // Original and 400%.
    for (const float scale : {1.0f, 4.0f}) {
        host::GameState state = scaled_view(scale);

        place(moby, unbuilt, 511);
        // 300 units deep and 600 to the left: a tangent of 2, past the picture's 0.63.
        state.camera_position = {-300.0f, -600.0f, 0.0f};
        CHECK(!host::moby_proc_distance_fade(moby, state));
        // 300 deep and 100 to the left: on the picture, drawn.
        state.camera_position = {-300.0f, -100.0f, 0.0f};
        CHECK(host::moby_proc_distance_fade(moby, state) == std::uint8_t{0x80});
        // 300 deep and 200 above: a tangent of 0.67, past the picture's 0.48.
        state.camera_position = {-300.0f, 0.0f, -200.0f};
        CHECK(!host::moby_proc_distance_fade(moby, state));
    }
}

// The freecam's reach: the draw distance alone without the view block (no cap), scaled with it.
void test_the_free_camera_reach_follows_the_scale() {
    std::uint8_t moby[0x100] = {};

    // A moby `behind` units behind the camera at x 100, radius 1, draw distance 64.
    const auto behind = [&](const host::GameState& state, float back) {
        const float sphere[4] = {(100.0f - back) * 1024.0f, 0.0f, 0.0f, 1024.0f};
        place(moby, sphere, 64);
        return host::moby_free_camera_reach(moby, state);
    };
    host::GameState state = scaled_view(2.0f);

    // 2 * 64 = 128: 119 units away is kept, 139 is not.
    CHECK(behind(state, 120.0f) == std::uint8_t{0x80});
    CHECK(!behind(state, 140.0f));
    // Without the view block: 64 units, no cap; 63 away is kept, 69 is not.
    state.moby_view.reset();
    CHECK(behind(state, 64.0f) == std::uint8_t{0x80});
    CHECK(!behind(state, 70.0f));
}

}  // namespace

// The freecam: a moby behind the game's camera is kept by its draw distance in any
// direction; past it, with no draw distance, or with a sphere that is not a number, it is not.
void the_free_camera_reaches_behind() {
    host::GameState state;

    state.camera_position = {100.0f, 0.0f, 0.0f};
    state.forward = {1.0f, 0.0f, 0.0f};
    state.moby_view = host::GameState::MobyView{{1.0f, 0.0f, 0.0f}, 0x7FFF, 0.1f * 1024.0f};
    std::uint8_t moby[0x100] = {};

    const auto at = [&](float x, float r, std::int16_t dd) {
        const float sphere[4] = {x * 1024.0f, 0.0f, 0.0f, r * 1024.0f};
        place(moby, sphere, dd);
        return host::moby_free_camera_reach(moby, state);
    };
    CHECK(at(80.0f, 1.0f, 64) == std::uint8_t{0x80});     // 20 units behind: kept ...
    CHECK(!game::rac1::moby_distance_fade(moby, state));  // ... where the game's view culls it
    CHECK(!at(30.0f, 1.0f, 64));                          // 69 units behind, past its 64
    CHECK(!at(80.0f, 1.0f, 0));                           // no draw distance
    state.moby_view->draw_cap = 16;                       // the cap still wins
    CHECK(!at(80.0f, 1.0f, 64));
    state.moby_view->scale = 0.0f;  // Unlimited
    CHECK(at(-2000.0f, 1.0f, 64) == std::uint8_t{0x80});
    CHECK(!at(-9000.0f, 1.0f, 64));  // Pokitaru's class 1161, far out
    const float nan = std::numeric_limits<float>::quiet_NaN();

    CHECK(!at(nan, 1.0f, 64));
}

// Runs every test, the orb test once for each version's level table.
int main() {
    matches_the_asm();
    the_last_16_units();
    the_free_camera_reaches_behind();
    test_a_scaled_reach_fades_over_its_last_16_units();
    test_a_scaled_reach_keeps_the_near_plane_and_the_zero_distance();
    test_unlimited_reaches_4096_units_whole();
    test_without_the_view_block_the_host_decides();
    test_without_the_view_block_the_sides_cull();
    test_an_unbuilt_sphere_keeps_the_game_reach();
    test_an_unbuilt_sphere_off_the_side_is_culled();
    test_the_free_camera_reach_follows_the_scale();
    test_nanotech_orb_without_mesh(game::rac1::kRac1PalLevels[0]);
    test_nanotech_orb_without_mesh(game::rac1::kRac1NtscLevels[0]);

    return openrac::test::result();
}
