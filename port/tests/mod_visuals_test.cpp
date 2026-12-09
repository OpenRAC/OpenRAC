// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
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
extern "C" {
const openrac_game_play* openrac_game_play_host = nullptr;
}
using namespace openrac;
static_assert(
    offsetof(openrac_api, moby_visuals) == offsetof(openrac_api, hook_entry) + sizeof(void*),
    "reward API entries (1.22) must follow hook_entry (1.21)"
);

namespace {
std::uint32_t load = 1;

std::uint32_t loads() {
    return load;
}
}  // namespace

int main() {
    runtime::Memory::create();
    openrac_api api{};
    openrac_game_play play{};
    play.loads = loads;
    mods::fill_play_api(api, &play, {});
    mods::fill_motion_api(api, mods::Host{});
    auto* first = reinterpret_cast<openrac_mod*>(1);
    auto* second = reinterpret_cast<openrac_mod*>(2);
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
    ++load;
    CHECK(mods::moby_visuals().empty());
    CHECK(api.moby_visuals(second, nullptr, 0) == OPENRAC_HOOK_OK);
    std::string text = "Buy Gold Bolt for 500 bolts";
    const auto address = api.guest_text(first, text.c_str());
    CHECK(address != 0);
    text.assign("changed native buffer");
    CHECK(
        std::strcmp(
            reinterpret_cast<const char*>(G(GSTR("Buy Gold Bolt for 500 bolts"))),
            reinterpret_cast<const char*>(G(address))
        )
        == 0
    );
    CHECK(api.guest_text(first, "Buy Gold Bolt for 500 bolts") == address);
    CHECK(api.guest_text(first, std::string(1024, 'x').c_str()) == 0);
    auto& memory = runtime::Memory::get();
    std::vector<std::uint8_t> image(runtime::Memory::snapshot_size());
    CHECK(memory.save_snapshot(image));
    openrac_guest_allocation_state allocations{};
    openrac_guest_get_allocation_state(&allocations);
    std::vector<std::uint8_t> metadata(openrac_guest_snapshot_metadata_size());
    std::size_t used = 0;
    CHECK(openrac_guest_snapshot_metadata_save(metadata.data(), metadata.size(), &used) == 0);
    std::strcpy(reinterpret_cast<char*>(G(address)), "changed guest buffer");
    CHECK(memory.restore_snapshot(image, allocations));
    CHECK(openrac_guest_snapshot_metadata_load(metadata.data(), used, &allocations) == 0);
    const auto restored = api.guest_text(first, "Buy Gold Bolt for 500 bolts");
    CHECK(
        restored != 0
        && std::strcmp(reinterpret_cast<const char*>(G(restored)), "Buy Gold Bolt for 500 bolts")
               == 0
    );
    // The mods' texts (text_table, 1.43): a table is checked whole before it replaces the mod's,
    // the table set first wins, and a text is put in game memory at its first use.
    {
        using mods::detail::api_text_table;
        mods::Host host;
        host.game = "rac2";
        mods::detail::g_host = &host;
        const openrac_text one[] = {{OPENRAC_TEXT_ID, 1u, "a"}};
        CHECK(api_text_table(first, one, 1) == OPENRAC_E_UNKNOWN);
        host.game = "rac1";
        const openrac_text texts[] = {
            {OPENRAC_TEXT_ID, 0x523Eu, "Koup\x94 zlat\x90 \x9Arou\x81\x65k"},
            {OPENRAC_TEXT_LINE, 0x811C9DC5u, "Prvn\x94 \x9F\xE1\x64\x65k"},
            {OPENRAC_TEXT_CAPTION, 3u, "Planeta Novalis"},
        };
        CHECK(api_text_table(first, texts, 3) == OPENRAC_OK);
        CHECK(mods::text(OPENRAC_TEXT_CAPTION, 3u) != 0);
        CHECK(mods::text(OPENRAC_TEXT_ID, 3u) == 0);
        CHECK(mods::text(OPENRAC_TEXT_ID, 0x523Eu) != 0);
        CHECK(
            std::strcmp(
                reinterpret_cast<const char*>(G(mods::text(OPENRAC_TEXT_ID, 0x523Eu))),
                texts[0].text
            )
            == 0
        );
        CHECK(mods::text(OPENRAC_TEXT_ID, 0x523Eu) == mods::text(OPENRAC_TEXT_ID, 0x523Eu));
        CHECK(mods::text(OPENRAC_TEXT_LINE, 0x811C9DC5u) != 0);
        CHECK(mods::text(OPENRAC_TEXT_ID, 0x811C9DC5u) == 0);
        CHECK(mods::text(OPENRAC_TEXT_ID, 0x1234u) == 0);

        // The second mod's text of the same id is hidden by the first's, its own is shown.
        const openrac_text other[] = {
            {OPENRAC_TEXT_ID, 0x523Eu, "other"},
            {OPENRAC_TEXT_ID, 0x526Eu, "own"},
        };
        CHECK(api_text_table(second, other, 2) == OPENRAC_OK);
        CHECK(
            std::strcmp(
                reinterpret_cast<const char*>(G(mods::text(OPENRAC_TEXT_ID, 0x523Eu))),
                texts[0].text
            )
            == 0
        );
        CHECK(
            std::strcmp(
                reinterpret_cast<const char*>(G(mods::text(OPENRAC_TEXT_ID, 0x526Eu))), "own"
            )
            == 0
        );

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
        CHECK(
            std::strcmp(
                reinterpret_cast<const char*>(G(mods::text(OPENRAC_TEXT_ID, 0x523Eu))), "other"
            )
            == 0
        );
        mods::detail::drop_texts(second);
        CHECK(
            mods::text(OPENRAC_TEXT_ID, 0x523Eu) == 0 && mods::text(OPENRAC_TEXT_ID, 0x526Eu) == 0
        );

        // The line key is the FNV-1a the C++ layer and the game's host compute.
        const gaddr line = GSTR("Hello");
        CHECK(openrac_game_text_hash(line) == 0xF55C314Bu);
        mods::detail::g_host = nullptr;
    }
    CHECK(api.sprite_tint(first, 0x20647Fu) == UINT32_MAX);
    CHECK(mods::sprite_tint() == 0x20647Fu);
    CHECK(api.sprite_tint(first, UINT32_MAX) == 0x20647Fu);
    mods::reset_play();
    return test::result();
}
