// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mod API's moby visuals, guest text, guest blocks and sprite tint (game/common/mod_play.h): a
// mod's visuals are kept until it drops them or a level loads, bad entries are refused, guest text
// is a copy that a snapshot restore keeps, a guest block outlives a level load, and the tint
// returns the one it replaces. The expected values are the API's documented results
// (sdk/include/openrac/openrac_mod.h) and the values the test puts in.

#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "check.h"
#include "mod_api/internal.h"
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

// A mod's block (guest_block, 1.43) is its own by name, kept over a level load;
// a bad call, and a game not checked for it, get 0.
void test_guest_blocks_are_kept(openrac_game_play& play) {
    using mods::detail::api_guest_block;
    openrac_mod first;
    openrac_mod second;

    first.id = "first";
    second.id = "second";
    CHECK(api_guest_block(&first, "icons", 64, 16) == 0);
    play.mod_blocks = 1;
    const openrac_gaddr icons = api_guest_block(&first, "icons", 64, 16);

    CHECK(icons != 0 && api_guest_block(&second, "icons", 64, 16) != icons);
    std::memset(openrac_guest_base + icons, 0x5A, 64);
    ++load_count();
    CHECK(api_guest_block(&first, "icons", 64, 16) == icons);
    CHECK(openrac_guest_base[icons + 63] == 0x5A);

    // 63 bytes is the longest name and 4096 the largest alignment (openrac_mod.h, guest_block).
    CHECK(api_guest_block(&first, std::string(63, 'n').c_str(), 16, 4096) != 0);
    CHECK(api_guest_block(&first, std::string(64, 'n').c_str(), 16, 16) == 0);
    CHECK(api_guest_block(&first, "aligned", 16, 8192) == 0);
    CHECK(api_guest_block(&first, nullptr, 16, 16) == 0);
    CHECK(api_guest_block(nullptr, "icons", 64, 16) == 0);
    CHECK(api_guest_block(&first, "large", OPENRAC_GUEST_BLOCKS_SIZE + 1, 16) == 0);
}

// The text the mods give for `kind` and `key`, "" for none.
std::string shown(std::uint32_t kind, std::uint32_t key) {
    const openrac_gaddr address = mods::text(kind, key);

    return address != 0 ? reinterpret_cast<const char*>(openrac_guest_base + address) : "";
}

// The mods' texts (text_table, 1.43): a table is checked whole before it replaces the mod's, the
// table set first wins, a text is put in game memory at its first use, and an unloaded mod's go.
void test_texts_are_checked_shown_and_dropped(openrac_mod* first, openrac_mod* second) {
    using mods::detail::api_text_table;
    mods::Host host;
    const openrac_text one[] = {{OPENRAC_TEXT_ID, 1u, "a"}};

    host.game = "rac2";
    mods::detail::g_host = &host;
    CHECK(api_text_table(first, one, 1) == OPENRAC_E_UNKNOWN);
    host.game = "rac1";
    const openrac_text texts[] = {
        {OPENRAC_TEXT_ID, 0x523Eu, "Koup\x94 zlat\x90 \x9Arou\x81\x65k"},
        {OPENRAC_TEXT_LINE, 0x811C9DC5u, "Prvn\x94 \x9F\xE1\x64\x65k"},
        {OPENRAC_TEXT_CAPTION, 3u, "Planeta Novalis"},
    };

    CHECK(api_text_table(first, texts, 3) == OPENRAC_OK);
    CHECK(shown(OPENRAC_TEXT_CAPTION, 3u) == "Planeta Novalis");
    CHECK(mods::text(OPENRAC_TEXT_ID, 3u) == 0);
    CHECK(shown(OPENRAC_TEXT_ID, 0x523Eu) == texts[0].text);
    CHECK(mods::text(OPENRAC_TEXT_ID, 0x523Eu) == mods::text(OPENRAC_TEXT_ID, 0x523Eu));
    CHECK(mods::text(OPENRAC_TEXT_LINE, 0x811C9DC5u) != 0);
    CHECK(mods::text(OPENRAC_TEXT_ID, 0x811C9DC5u) == 0);
    CHECK(mods::text(OPENRAC_TEXT_ID, 0x1234u) == 0);

    // The second mod's text of the same id is hidden by the first's; its own is shown.
    const openrac_text other[] = {
        {OPENRAC_TEXT_ID, 0x523Eu, "other"},
        {OPENRAC_TEXT_ID, 0x526Eu, "own"},
    };

    CHECK(api_text_table(second, other, 2) == OPENRAC_OK);
    CHECK(shown(OPENRAC_TEXT_ID, 0x523Eu) == texts[0].text);
    CHECK(shown(OPENRAC_TEXT_ID, 0x526Eu) == "own");

    // Refusals change nothing: an unknown kind, a null text, one too long, a bad count.
    const std::string long_text(1024, 'x');
    const openrac_text bad_kind[] = {{OPENRAC_TEXT_ID, 1u, "a"}, {7u, 2u, "b"}};
    const openrac_text bad_text[] = {{OPENRAC_TEXT_ID, 1u, nullptr}};
    const openrac_text too_long[] = {{OPENRAC_TEXT_ID, 1u, long_text.c_str()}};

    CHECK(api_text_table(first, bad_kind, 2) == OPENRAC_E_UNKNOWN);
    CHECK(api_text_table(first, bad_text, 1) == OPENRAC_E_UNKNOWN);
    CHECK(api_text_table(first, too_long, 1) == OPENRAC_E_UNKNOWN);
    CHECK(api_text_table(first, nullptr, 1) == OPENRAC_E_UNKNOWN);
    CHECK(api_text_table(first, texts, -1) == OPENRAC_E_UNKNOWN);
    CHECK(api_text_table(nullptr, texts, 2) == OPENRAC_E_UNKNOWN);
    CHECK(mods::text(OPENRAC_TEXT_ID, 1u) == 0 && mods::text(OPENRAC_TEXT_ID, 0x523Eu) != 0);

    // An empty table clears the mod's, and an unloaded mod's goes: the other's shows through.
    CHECK(api_text_table(first, nullptr, 0) == OPENRAC_OK);
    CHECK(shown(OPENRAC_TEXT_ID, 0x523Eu) == "other");
    mods::detail::drop_texts(second);
    CHECK(mods::text(OPENRAC_TEXT_ID, 0x523Eu) == 0 && mods::text(OPENRAC_TEXT_ID, 0x526Eu) == 0);

    // The line key is the FNV-1a the C++ layer and the game's host compute.
    CHECK(openrac_game_text_hash(GSTR("Hello")) == 0xF55C314Bu);
    mods::detail::g_host = nullptr;
}

// Registers a copied variant, rejects cross-mod ids and invalid inputs, and releases ownership on unload.
void test_visual_definitions_are_owned_and_checked() {
    auto first = std::make_unique<openrac_mod>();
    auto second = std::make_unique<openrac_mod>();
    auto* owner = first.get();
    auto* other = second.get();
    mods::detail::g_loaded.push_back(std::move(first));
    mods::detail::g_loaded.push_back(std::move(second));
    openrac_visual_definition style{};
    style.size = sizeof style;
    style.source_class = 7;
    std::fill_n(style.tint, 4, 1.0f);
    // Every frame but the last is the mod's; the last, left zero, keeps the game's framing.
    for (int path = 0; path + 1 < OPENRAC_VISUAL_FRAMES; ++path) {
        style.frames[path].scale = 1;
    }
    std::uint8_t pixel[] = {30, 90, 180, 255};
    style.overlay = {1, 1, pixel, {0, 0, 1, 1}, 63};
    const int id = mods::detail::api_moby_visual_register(owner, &style);
    CHECK(id >= OPENRAC_VISUAL_ID_FIRST);
    auto snapshot = mods::visual_definition(id);
    CHECK(snapshot && snapshot->pixels[0] == 30 && snapshot->style.overlay.rgba == nullptr);
    pixel[0] = 200;
    style.frames[0].x = 99;
    CHECK(snapshot->pixels[0] == 30 && snapshot->style.frames[0].x == 0);
    const openrac_moby_visual visual{0x10000, id, 1};
    CHECK(mods::detail::api_moby_visuals(owner, &visual, 1) == OPENRAC_HOOK_OK);
    CHECK(mods::detail::api_moby_visuals(other, &visual, 1) == OPENRAC_HOOK_UNKNOWN);
    ++load_count();
    CHECK(mods::moby_visuals().empty() && mods::visual_definition(id) == snapshot);
    CHECK(mods::detail::api_moby_visuals(owner, &visual, 1) == OPENRAC_HOOK_OK);
    style.source_class = id;
    CHECK(mods::detail::api_moby_visual_register(owner, &style) == OPENRAC_HOOK_UNKNOWN);
    style.source_class = 7;
    style.overlay.width = OPENRAC_VISUAL_IMAGE_MAX + 1;
    CHECK(mods::detail::api_moby_visual_register(owner, &style) == OPENRAC_HOOK_UNKNOWN);
    style.overlay.width = 1;
    style.frames[0].scale = std::numeric_limits<float>::quiet_NaN();
    CHECK(mods::detail::api_moby_visual_register(owner, &style) == OPENRAC_HOOK_UNKNOWN);
    style.frames[0].scale = -1;
    CHECK(mods::detail::api_moby_visual_register(owner, &style) == OPENRAC_HOOK_UNKNOWN);
    style.frames[0].scale = 1;
    style.colour_count = 2;
    CHECK(mods::detail::api_moby_visual_register(owner, &style) == OPENRAC_HOOK_UNKNOWN);
    style.colour_count = 0;
    for (int n = 1; n < OPENRAC_VISUAL_DEFINITIONS_MAX; ++n) {
        CHECK(mods::detail::api_moby_visual_register(owner, &style) >= OPENRAC_VISUAL_ID_FIRST);
    }
    CHECK(mods::detail::api_moby_visual_register(owner, &style) == OPENRAC_HOOK_UNKNOWN);
    mods::drop_figures(owner);
    const auto classes = mods::visual_classes();
    CHECK(std::find(classes.begin(), classes.end(), id) == classes.end());
    mods::detail::g_loaded.clear();
    CHECK(!mods::visual_definition(id) && snapshot->pixels[0] == 30);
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
    test_guest_blocks_are_kept(play);
    test_texts_are_checked_shown_and_dropped(first, second);
    test_sprite_tint_returns_the_one_before(api, first);
    test_visual_definitions_are_owned_and_checked();
    mods::reset_play();

    return test::result();
}
