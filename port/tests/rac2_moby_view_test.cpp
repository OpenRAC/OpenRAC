// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Going Commando's profile gives MobyProc's view (GameState::moby_view) from each program's own
// globals, and leaves a moby past its draw distance or the program's cap undrawn, as the game does.
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "game/common/profile.h"
#include "tests/check.h"

// The profile's sway words are not read here.
extern "C" std::uint32_t openrac_relocate_data(std::uint32_t address) {
    return address;
}

namespace {
using namespace openrac;

// Stores the float `value` at `address` of `ram`.
void put_float(std::vector<std::uint8_t>& ram, std::uint32_t address, float value) {
    std::memcpy(ram.data() + address, &value, sizeof(value));
}

// Stores the 32-bit `value` at `address` of `ram`.
void put_word(std::vector<std::uint8_t>& ram, std::uint32_t address, std::int32_t value) {
    std::memcpy(ram.data() + address, &value, sizeof(value));
}

// One program's globals, USA v1.01's (game/rac2/profile.cpp kNtsc): BuildViewMatrices's rows,
// UpdateViewContext's block and CreateMoby's table end.
struct Program {
    int level;                   // The level the program runs, -1 for the boot program.
    std::uint32_t camera_rows;   // BuildViewMatrices's camera rows.
    std::uint32_t view_context;  // UpdateViewContext's block.
    std::uint32_t moby_end;      // The end of CreateMoby's table, where the cap sits.
};

// The camera at x = 100 looking down +x; the near plane 0.1 units, the cap `cap` units.
std::vector<std::uint8_t> memory(const Program& p, std::int32_t cap) {
    std::vector<std::uint8_t> ram(32u << 20);
    const std::uint32_t block = p.camera_rows - 0x370;

    put_float(ram, block + 0x08, 1.0f);  // the view matrix's third column: the depth axis
    put_float(ram, p.camera_rows - 0x230, 100.0f);
    put_float(ram, p.camera_rows, 1.0f);
    put_float(ram, p.camera_rows + 0x18, 1.0f);
    put_float(ram, p.camera_rows + 0x28, 1.0f);
    put_float(ram, p.view_context + 0xA0, 0.1f * 1024.0f);
    put_word(ram, p.moby_end + 0x10, cap);

    return ram;
}

// A moby `depth` units ahead of the camera, of draw distance `dd`.
std::optional<std::uint8_t> fade_at(
    const host::GameProfile& profile, const host::GameState& state, float depth, std::int16_t dd
) {
    std::uint8_t moby[0x100] = {};
    const float sphere[4] = {(100.0f + depth) * 1024.0f, 0.0f, 0.0f, 0.0f};

    std::memcpy(moby, sphere, sizeof(sphere));
    std::memcpy(moby + 0x32, &dd, sizeof(dd));

    return profile.moby_distance_fade(moby, state);
}

// Checks that each program's view gives the cap, the near plane and the depth axis it wrote.
void reads_each_programs_view() {
    const host::GameProfile& profile = host::game_profile("rac2-ntsc");

    // The boot program and two level programs, each with its own globals.
    for (const Program& p :
         {Program{-1, 0x001B5570, 0x001B9040, 0x001B1B64},
          Program{1, 0x001B96F0, 0x001BD9C0, 0x001B2564},
          Program{24, 0x001B88F0, 0x001BCBC0, 0x001B17A4}}) {
        const auto ram = memory(p, 960);
        const host::GameState state = profile.read_state(ram, p.level);

        CHECK(state.moby_view.has_value());

        // A view that is missing was already counted as a failure above.
        if (!state.moby_view) {
            continue;
        }

        CHECK(state.moby_view->draw_cap == 960);
        CHECK(state.moby_view->near_plane == 0.1f * 1024.0f);
        CHECK(state.moby_view->depth_axis[0] == 1.0f);
        CHECK(state.moby_view->depth_axis[1] == 0.0f);
        CHECK(state.moby_view->depth_axis[2] == 0.0f);
    }
}

// Checks that a moby past its draw distance, past the cap or behind the eye is not drawn.
void culls_past_the_distance_and_the_cap() {
    const host::GameProfile& profile = host::game_profile("rac2-ntsc");
    const Program boot{-1, 0x001B5570, 0x001B9040, 0x001B1B64};
    auto ram = memory(boot, 960);
    host::GameState state = profile.read_state(ram, -1);

    CHECK(fade_at(profile, state, 40.0f, 64) == std::uint8_t{0x80});
    CHECK(fade_at(profile, state, 56.0f, 64) == std::uint8_t{0x40});  // the last 16 units fade
    CHECK(!fade_at(profile, state, 65.0f, 64));                       // past +0x32
    CHECK(fade_at(profile, state, 900.0f, 4000) == std::uint8_t{0x80});
    CHECK(!fade_at(profile, state, 970.0f, 4000));  // past the cap
    CHECK(!fade_at(profile, state, -5.0f, 64));     // behind the eye
    // The cap lowered (every level has a routine that sets 144 for a while): culled sooner.
    ram = memory(boot, 144);
    state = profile.read_state(ram, -1);
    CHECK(!fade_at(profile, state, 150.0f, 4000));
    CHECK(fade_at(profile, state, 100.0f, 4000) == std::uint8_t{0x80});
}

// Captures a floating nanotech anchor without requiring the mesh axes and scale it never builds.
void test_nanotech_keeps_its_position_without_a_mesh() {
    std::array<std::uint8_t, 0x200> ram{};
    constexpr std::uint32_t kMoby = 0x100;
    constexpr std::uint16_t kNanotechClass = 806;

    std::memcpy(ram.data() + kMoby + 0xAA, &kNanotechClass, sizeof(kNanotechClass));
    ram[kMoby + 0x20] = 2;
    const renderer::Vec3 position{10, 20, 30};

    std::memcpy(ram.data() + kMoby + 0x10, position.data(), sizeof(position));

    // All releases share the callback-only nanotech layout.
    for (const std::string_view game : {"rac2-ntsc", "rac2-ntsc2", "rac2-pal"}) {
        const auto anchor = host::game_profile(game).read_moby(ram, kMoby);

        CHECK(anchor.has_value());

        // An anchor that is missing was already counted as a failure above.
        if (!anchor) {
            continue;
        }

        CHECK(anchor->model_only);
        CHECK(anchor->model_class == -1);
        CHECK(anchor->matrix == renderer::translation({10, 20, 30}));
    }
}

// Names a moby by its spawn id at +0xB2 (OpenRAC Editor's skins.json), 0xFFFF none.
void test_moby_spawn_id() {
    std::array<std::uint8_t, 0x100> moby{};

    moby[0xB2] = 0x34;
    moby[0xB3] = 0x01;

    // Every release keeps it at the same place.
    for (const std::string_view game : {"rac2-ntsc", "rac2-ntsc2", "rac2-pal"}) {
        CHECK(host::game_profile(game).moby_spawn_id(moby.data()) == 0x134);
    }

    moby[0xB2] = moby[0xB3] = 0xFF;
    CHECK(host::game_profile("rac2-ntsc").moby_spawn_id(moby.data()) == -1);
}

// Identifies position-attached nanotech sparks without attaching free-moving or warped particles.
void test_nanotech_sparks_name_their_position_anchor() {
    std::array<std::uint8_t, 0x40> record{};

    record[0] = 62;
    record[0x22] = 2;
    std::uint32_t owner = 0x100;

    std::memcpy(record.data() + 0x24, &owner, sizeof(owner));

    // The particle update's layout is shared by all three releases.
    for (const std::string_view game : {"rac2-ntsc", "rac2-ntsc2", "rac2-pal"}) {
        CHECK(host::game_profile(game).particle_attachment(record) == owner);
    }

    const host::GameProfile& profile = host::game_profile("rac2-ntsc");

    record[0x22] = 1;
    CHECK(profile.particle_attachment(record) == 0);
    record[0x22] = 0;
    CHECK(profile.particle_attachment(record) == 0);
    record[0x22] = 2;
    record[0x23] = 1;
    CHECK(profile.particle_attachment(record) == 0);
    record[0x23] = 0;
    record[0] = 0;
    CHECK(profile.particle_attachment(record) == 0);
    record[0] = 62;
    owner = 0xFFFFFFFFu;
    std::memcpy(record.data() + 0x24, &owner, sizeof(owner));
    CHECK(profile.particle_attachment(record) == 0);
    CHECK(profile.particle_attachment({}) == 0);
}

// The vendor's moby record the bangle tests use: the ammo preview's class at +0xAA, scaled by 1.
constexpr std::uint32_t kVendorMoby = 0x100;
constexpr std::int16_t kAmmoPreview = 3291;

// Adds the vendor's moby of `ram` with bangle word `word` and checks what `profile` draws of it:
// the mesh and bangle 0 with bit 15 clear, bangle 0 alone with it set.
void check_bangles(
    const host::GameProfile& profile, std::vector<std::uint8_t>& ram, std::int16_t word
) {
    std::memcpy(ram.data() + kVendorMoby + 0x7C, &word, sizeof(word));
    std::vector<host::LiveMoby> mobys;

    profile.add_moby(ram, kVendorMoby, mobys);
    // Bit 15 clear: the mesh and bangle 0; set: bangle 0 alone.
    CHECK(mobys.size() == (word > 0 ? 2u : 1u));

    // With no moby added the size check above has failed already.
    if (mobys.empty()) {
        return;
    }

    const host::LiveMoby& bangle = mobys.back();

    CHECK(bangle.address == kVendorMoby);
    CHECK(bangle.model_only);
    CHECK(bangle.model_class == 100000 + kAmmoPreview * 16);
}

// A moby the vendor draws from its own pool, not the list, comes with its bangles: the ammo
// preview (class 3291, bangle word 1) is drawn as its own mesh and bangle 0, the ammo box.
void test_extra_moby_keeps_its_bangles() {
    std::vector<std::uint8_t> ram(0x200);

    std::memcpy(ram.data() + kVendorMoby + 0xAA, &kAmmoPreview, sizeof(kAmmoPreview));
    put_float(ram, kVendorMoby + 0x2C, 1.0f);
    put_float(ram, kVendorMoby + 0xC0, 1.0f);
    put_float(ram, kVendorMoby + 0xD4, 1.0f);
    put_float(ram, kVendorMoby + 0xE8, 1.0f);

    // Every release draws the vendor's moby the same way.
    for (const std::string_view game : {"rac2-ntsc", "rac2-ntsc2", "rac2-pal"}) {
        const host::GameProfile& profile = host::game_profile(game);

        // The bangle word with bit 15 clear, then set.
        for (const std::int16_t word : {std::int16_t{1}, std::int16_t(0x8001)}) {
            check_bangles(profile, ram, word);
        }
    }
}

// Checks that `wrench` was found and is drawn as class `drawn`.
void check_wrench_form(const std::optional<host::LiveMoby>& wrench, int drawn) {
    CHECK(wrench.has_value());

    // The class is only read when the wrench was found.
    if (wrench) {
        CHECK(wrench->model_class == drawn);
    }
}

// The held wrench is drawn as the form whose pack the game loaded (the word at 0x001A72C0 on USA
// v1.01): levels 1 and 2 as their own classes, and challenge mode's 3 to 5 as the same three.
void test_wrench_takes_its_loaded_form() {
    std::vector<std::uint8_t> ram(0x001A7300);
    constexpr std::uint32_t kMoby = 0x100;
    constexpr std::int16_t kWrench = 71;

    std::memcpy(ram.data() + kMoby + 0xAA, &kWrench, sizeof(kWrench));
    put_float(ram, kMoby + 0x2C, 1.0f);
    put_float(ram, kMoby + 0xC0, 1.0f);
    put_float(ram, kMoby + 0xD4, 1.0f);
    put_float(ram, kMoby + 0xE8, 1.0f);

    const host::GameProfile& profile = host::game_profile("rac2-ntsc");

    const std::pair<std::int32_t, int> forms[] =
        {{-1, -1}, {0, -1}, {1, 6021}, {2, 6022}, {3, -1}, {4, 6021}, {5, 6022}, {6, -1}};

    // Each pack word, with the class drawn for it (-1 for none).
    for (const auto& [pack, drawn] : forms) {
        put_word(ram, 0x001A72C0, pack);
        check_wrench_form(profile.read_moby(ram, kMoby), drawn);
    }
}

// The boot program's globals of USA v1.01 (game/rac2/profile.cpp kNtsc), with moby_first.
constexpr std::uint32_t kBootRows = 0x001B5570;
constexpr std::uint32_t kBootContext = 0x001B9040;
constexpr std::uint32_t kBootFirst = 0x001B1B60;
constexpr std::uint32_t kBootEnd = 0x001B1B64;

// read_state copies the view context's tangents and focal lengths only inside their ranges, the
// fog and background colours from the low byte of each word over 255, and the camera's rows.
// Pins today's behaviour for the refactor of read_game_state.
void test_view_context_is_read_within_its_ranges() {
    const host::GameProfile& profile = host::game_profile("rac2-ntsc");
    std::vector<std::uint8_t> ram(32u << 20);

    put_float(ram, kBootRows - 0x230, 5.0f);  // the eye
    put_float(ram, kBootRows + 0x04, 2.0f);   // forward's y
    put_float(ram, kBootRows + 0x18, 3.0f);   // left's z
    put_float(ram, kBootRows + 0x20, 4.0f);   // up's x
    put_float(ram, kBootContext + 0xB0, 0.75f);
    put_float(ram, kBootContext + 0xB4, 0.5f);
    put_float(ram, kBootContext + 0xC0, 20.0f);  // 640 once times 32
    put_float(ram, kBootContext + 0xD4, 15.0f);  // 480
    put_word(ram, kBootContext + 0x230, 0x1FF);  // only the low byte counts
    put_word(ram, kBootContext + 0x234, 0x80);
    put_word(ram, kBootContext + 0x238, 0);
    put_float(ram, kBootContext + 0x218, 10.0f);
    put_float(ram, kBootContext + 0x21C, 20.0f);
    put_float(ram, kBootContext + 0x228, 200.0f);
    put_float(ram, kBootContext + 0x22C, 30.0f);
    put_word(ram, kBootContext + 0x23C, 0x33);
    put_word(ram, kBootContext + 0x240, 0x66);
    put_word(ram, kBootContext + 0x244, 0xFF);

    host::GameState state = profile.read_state(ram, -1);

    CHECK(state.camera_position[0] == 5.0f);
    CHECK(state.forward[1] == 2.0f);
    CHECK(state.left[2] == 3.0f);
    CHECK(state.up[0] == 4.0f);
    CHECK(state.tan_half_fov_x == 0.75f);
    CHECK(state.tan_half_fov_y == 0.5f);
    CHECK(state.focal_x == 640.0f);
    CHECK(state.focal_y == 480.0f);
    CHECK(state.fog_colour[0] == 255.0f / 255.0f);
    CHECK(state.fog_colour[1] == 128.0f / 255.0f);
    CHECK(state.fog_colour[2] == 0.0f);
    CHECK(state.fog_near == 10.0f);
    CHECK(state.fog_far == 20.0f);
    CHECK(state.fog_near_f == 200.0f);
    CHECK(state.fog_far_f == 30.0f);
    CHECK(state.background_colour.has_value());

    // The colour is only read when the check above held.
    if (state.background_colour) {
        CHECK((*state.background_colour)[0] == 51.0f / 255.0f);
        CHECK((*state.background_colour)[1] == 102.0f / 255.0f);
        CHECK((*state.background_colour)[2] == 1.0f);
    }

    // A tangent of 10 or more, or a focal length of 4096 or more, leaves the defaults.
    put_float(ram, kBootContext + 0xB0, 10.0f);
    put_float(ram, kBootContext + 0xC0, 128.0f);
    state = profile.read_state(ram, -1);
    CHECK(state.tan_half_fov_x == host::GameState{}.tan_half_fov_x);
    CHECK(state.tan_half_fov_y == host::GameState{}.tan_half_fov_y);
    CHECK(state.focal_x == host::GameState{}.focal_x);
    CHECK(state.focal_y == host::GameState{}.focal_y);
}

// A moby table whose ends are not whole records apart gives no mobys; whole records give the live
// one, from the word before moby_first when that is lower. Pins today's behaviour.
void test_moby_table_bounds_decide_the_live_mobys() {
    const host::GameProfile& profile = host::game_profile("rac2-ntsc");
    std::vector<std::uint8_t> ram(32u << 20);
    constexpr std::uint32_t kTable = 0x00800000;

    put_word(ram, kBootFirst, kTable + 0x100);
    put_word(ram, kBootFirst - 4, kTable);
    put_word(ram, kBootEnd, kTable + 0x280);  // not a whole record past either start
    CHECK(profile.read_state(ram, -1).mobys.empty());

    put_word(ram, kBootEnd, kTable + 0x200);
    put_word(ram, kTable + 0x20, 0x80);   // the first record is dead
    put_word(ram, kTable + 0x120, 0xFF);  // and so is the second
    CHECK(profile.read_state(ram, -1).mobys.empty());
}

// space_shadow_parts takes the slots of the first class 0xFBF moby whose hull slot holds a part
// whose pvars name it back; a part that does not name it is left out, and a controller with no
// hull is passed over. Pins today's behaviour for the refactor of profile.cpp.
void test_space_shadow_parts_belong_to_their_controller() {
    const host::GameProfile& profile = host::game_profile("rac2-ntsc");
    std::vector<std::uint8_t> ram(32u << 20);
    constexpr std::uint32_t kEmpty = 0x00400000;  // a controller with no hull
    constexpr std::uint32_t kShip = 0x00500000;
    constexpr std::uint32_t kVars = 0x00600000;
    constexpr std::uint32_t kHull = 0x00700000;
    constexpr std::uint32_t kWing = 0x00700100;
    constexpr std::uint32_t kStray = 0x00700200;

    put_word(ram, kEmpty + 0x68, 0x00610000);
    put_word(ram, kShip + 0x68, kVars);
    put_word(ram, kVars + 0x40, kHull);
    put_word(ram, kVars + 0x44, kWing);
    put_word(ram, kVars + 0x278, kStray);
    put_word(ram, kHull + 0x68, 0x00710000);
    put_word(ram, 0x00710000, kShip);
    put_word(ram, kWing + 0x68, 0x00710100);
    put_word(ram, 0x00710100, kShip);
    put_word(ram, kStray + 0x68, 0x00710200);
    put_word(ram, 0x00710200, kEmpty);

    host::GameState state;
    host::LiveMoby other;

    other.address = 0x00300000;
    other.class_id = 1;
    host::LiveMoby empty = other;

    empty.address = kEmpty;
    empty.class_id = 0xFBF;
    host::LiveMoby ship = empty;

    ship.address = kShip;
    state.mobys = {other, empty, ship};

    const std::array<std::uint32_t, 14> parts = profile.space_shadow_parts(ram, state);

    CHECK(parts[0] == kHull);
    CHECK(parts[1] == kWing);
    CHECK(parts[13] == 0);  // names the other controller

    // No other slot was filled.
    for (std::size_t n = 2; n < 13; ++n) {
        CHECK(parts[n] == 0);
    }

    state.mobys = {other, empty};
    CHECK(profile.space_shadow_parts(ram, state)[0] == 0);
}

}  // namespace

// Runs the tests in order.
int main() {
    test_wrench_takes_its_loaded_form();
    test_nanotech_keeps_its_position_without_a_mesh();
    test_extra_moby_keeps_its_bangles();
    test_nanotech_sparks_name_their_position_anchor();
    reads_each_programs_view();
    culls_past_the_distance_and_the_cap();
    test_view_context_is_read_within_its_ranges();
    test_moby_table_bounds_decide_the_live_mobys();
    test_space_shadow_parts_belong_to_their_controller();
    test_moby_spawn_id();

    return openrac::test::result();
}
