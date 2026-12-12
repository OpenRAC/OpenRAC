// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mod API's moby visuals, guest text and sprite tint (game/common/mod_play.h): a mod's
// visuals are kept until it drops them or a level loads, bad entries are refused, guest text is a
// copy that a snapshot restore keeps, and the tint returns the one it replaces. The expected values
// are the API's documented results (sdk/include/openrac/openrac_mod.h) and the values the test
// puts in.

#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "check.h"
#include "mod_play.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/memory.h"

// mod_play.cpp asks the game for its play host; there is no game here.
extern "C" {
const openrac_game_play* openrac_game_play_host = nullptr;
}
using namespace openrac;

// The API table is the mod ABI: the reward entries keep their place right after hook_entry.
static_assert(
    offsetof(openrac_api, moby_visuals) == offsetof(openrac_api, hook_entry) + sizeof(void*),
    "reward API entries (1.22) must follow hook_entry (1.21)"
);

namespace {

// Returns the level loads counter the play host reports; the test moves it on to load a level.
std::uint32_t& load_count() {
    static std::uint32_t count = 1;

    return count;
}

// The play host's loads(): the counter above.
std::uint32_t loads() {
    return load_count();
}

// A mod's visuals are kept once, refused when bad, dropped with their mod and cleared on a load.
void test_visuals_are_kept_refused_and_dropped(
    const openrac_api& api, openrac_mod* first, openrac_mod* second
) {
    const openrac_moby_visual bolt{0x10000, 0x46E, 1.0f};

    CHECK(api.moby_visuals(first, &bolt, 1) == OPENRAC_HOOK_OK);
    CHECK(mods::moby_visuals().size() == 1);
    const auto generation = mods::visual_classes_generation();

    CHECK(api.moby_visuals(first, &bolt, 1) == OPENRAC_HOOK_OK);
    CHECK(mods::visual_classes_generation() == generation);
    auto invalid = bolt;

    invalid.height = std::numeric_limits<float>::quiet_NaN();
    CHECK(api.moby_visuals(first, &invalid, 1) == OPENRAC_HOOK_UNKNOWN);
    CHECK(mods::moby_visuals().size() == 1);
    CHECK(api.moby_visuals(first, nullptr, 1) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.moby_visuals(first, &bolt, OPENRAC_MOBY_VISUALS_MAX + 1) == OPENRAC_HOOK_UNKNOWN);
    const openrac_moby_visual bot{0x10100, 0x2EE, 0};

    CHECK(api.moby_visuals(second, &bot, 1) == OPENRAC_HOOK_OK);
    CHECK(mods::moby_visuals().size() == 2);
    mods::drop_figures(first);
    CHECK(mods::moby_visuals().size() == 1 && mods::moby_visuals()[0].oclass == 0x2EE);
    ++load_count();
    CHECK(mods::moby_visuals().empty());
    CHECK(api.moby_visuals(second, nullptr, 0) == OPENRAC_HOOK_OK);
}

// Guest text is a copy of the mod's text, found again by its text, and refused when too long.
// Returns its address.
openrac_gaddr test_guest_text_is_a_copy(const openrac_api& api, openrac_mod* first) {
    std::string text = "Buy Gold Bolt for 500 bolts";
    const auto address = api.guest_text(first, text.c_str());

    CHECK(address != 0);
    text.assign("changed native buffer");
    // NOLINTNEXTLINE(bugprone-assignment-in-if-condition,readability-identifier-naming): C macro
    const gaddr interned = GSTR("Buy Gold Bolt for 500 bolts");

    CHECK(
        std::strcmp(
            reinterpret_cast<const char*>(openrac_guest_base + interned),
            reinterpret_cast<const char*>(openrac_guest_base + address)
        )
        == 0
    );
    CHECK(api.guest_text(first, "Buy Gold Bolt for 500 bolts") == address);
    CHECK(api.guest_text(first, std::string(1024, 'x').c_str()) == 0);

    return address;
}

// A snapshot restore brings guest text at `address` back, and it is found again by its text.
void test_guest_text_survives_a_restore(
    const openrac_api& api, openrac_mod* first, openrac_gaddr address
) {
    auto& memory = runtime::Memory::get();
    std::vector<std::uint8_t> image(runtime::Memory::snapshot_size());

    CHECK(memory.save_snapshot(image));
    openrac_guest_allocation_state allocations{};

    openrac_guest_get_allocation_state(&allocations);
    std::vector<std::uint8_t> metadata(openrac_guest_snapshot_metadata_size());
    std::size_t used = 0;

    CHECK(openrac_guest_snapshot_metadata_save(metadata.data(), metadata.size(), &used) == 0);
    std::strcpy(reinterpret_cast<char*>(openrac_guest_base + address), "changed guest buffer");
    CHECK(memory.restore_snapshot(image, allocations));
    CHECK(openrac_guest_snapshot_metadata_load(metadata.data(), used, &allocations) == 0);
    const auto restored = api.guest_text(first, "Buy Gold Bolt for 500 bolts");

    CHECK(
        restored != 0
        && std::strcmp(
               reinterpret_cast<const char*>(openrac_guest_base + restored),
               "Buy Gold Bolt for 500 bolts"
           ) == 0
    );
}

// The sprite tint call returns the tint it replaces, UINT32_MAX for none.
void test_sprite_tint_returns_the_one_before(const openrac_api& api, openrac_mod* first) {
    CHECK(api.sprite_tint(first, 0x20647Fu) == UINT32_MAX);
    CHECK(mods::sprite_tint() == 0x20647Fu);
    CHECK(api.sprite_tint(first, UINT32_MAX) == 0x20647Fu);
}

}  // namespace

// Fills the mod API with a play host of the test's own, then runs the tests in the order they are
// written.
int main() {
    runtime::Memory::create();
    openrac_api api{};
    openrac_game_play play{};

    play.loads = loads;
    mods::fill_play_api(api, &play, {});
    mods::fill_motion_api(api, mods::Host{});
    // Mods are told apart by their handle alone; these two are never read through.
    auto* first = reinterpret_cast<openrac_mod*>(1);
    auto* second = reinterpret_cast<openrac_mod*>(2);

    test_visuals_are_kept_refused_and_dropped(api, first, second);
    const openrac_gaddr address = test_guest_text_is_a_copy(api, first);

    test_guest_text_survives_a_restore(api, first, address);
    test_sprite_tint_returns_the_one_before(api, first);
    mods::reset_play();

    return test::result();
}
