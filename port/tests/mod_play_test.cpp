// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' play state (game/common/mod_play.h) on a play host of the test's own, with no game: the
// interface members filled, the figures and what reset_play and drop_figures take back, a start or
// travel kept until play_update, and a hit handed to the mod's watcher. These are characterisation
// tests written before the conventions refactor of mod_play.cpp: they pin what the code does
// today, odd ones included; the expected values come from mod_play.h, game_host.h and the code.
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "mod_api/internal.h"
#include "mod_play.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/memory.h"

// mod_play.cpp asks the game for its play host; the test sets its own.
extern "C" const openrac_game_play* openrac_game_play_host = nullptr;

using namespace openrac;

namespace {

// The test game's levels (openrac_game_play.levels).
constexpr int kLevels = 10;
// The address of the first figure's moby, and the step to the next (any free addresses).
constexpr gaddr kFirstMoby = 0x1000;
constexpr gaddr kMobyStep = 0x100;

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): read and written by the play host's members, C function pointers that carry no user pointer (11.4)

// What the test game is doing: its phase, level and level loads.
int g_phase = OPENRAC_GAME_PHASE_PLAYING;
std::int32_t g_level = 2;
std::uint32_t g_loads = 1;
// The figures' mobys the game has, the next one's address, and the calls the mods made.
std::set<gaddr> g_alive;
gaddr g_next = kFirstMoby;
std::vector<std::string> g_calls;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the test game's play host, whose members read and record into the state above.
openrac_game_play make_play() {
    openrac_game_play play{};

    // Each member is a C callback that mod_play.cpp calls on the test's one thread.
    play.levels = kLevels;
    play.phase = [](std::int32_t* level) {
        *level = g_level;
        return g_phase;
    };
    play.loads = [] {
        return g_loads;
    };
    play.figure_spawn = [] {
        const gaddr moby = g_next;

        g_next += kMobyStep;
        g_alive.insert(moby);
        return moby;
    };
    play.figure_alive = [](gaddr moby) {
        return g_alive.contains(moby) ? 1 : 0;
    };
    play.figure_remove = [](gaddr moby) {
        g_alive.erase(moby);
        g_calls.push_back("remove " + std::to_string(moby));
    };
    play.start = [](int level, const std::uint8_t*, std::uint32_t size) {
        g_calls.push_back("start " + std::to_string(level) + " " + std::to_string(size));
        return 1;
    };
    play.travel = [](int level) {
        g_calls.push_back("travel " + std::to_string(level));
        return 1;
    };
    play.save_info = [](const std::uint8_t*,
                        std::uint32_t,
                        std::int32_t*,
                        std::int32_t*,
                        std::int32_t*,
                        std::int32_t*) {
        return 1;
    };
    play.scene_start = [](std::int32_t scene) {
        g_calls.push_back("scene " + std::to_string(scene));
        return 1;
    };
    play.keep_running = [](int on) {
        g_calls.push_back("keep " + std::to_string(on));
    };

    return play;
}

// The test game's play host, and the interface the mods are handed.
const openrac_game_play kPlayHost = make_play();
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the C interface main fills once and every test function calls through
openrac_api g_api{};

// Puts the test game in `phase` and the mods' play state back to none, with no calls recorded.
void start(int phase) {
    mods::reset_play();
    g_phase = phase;
    g_alive.clear();
    g_calls.clear();
}

// The pointer-sized words of `api` that are not null.
int filled(const openrac_api& api) {
    int n = 0;

    // The table is pointers after its leading fields, all zero in a table no fill has touched.
    for (std::size_t at = 0; at + sizeof(void*) <= sizeof api; at += sizeof(void*)) {
        const void* word = nullptr;

        std::memcpy(
            static_cast<void*>(&word), reinterpret_cast<const char*>(&api) + at, sizeof word
        );
        n += word != nullptr ? 1 : 0;
    }

    return n;
}

// fill_play_api sets its 73 members and fill_motion_api its 65 (counted in mod_play.cpp).
void test_the_fills_set_every_member() {
    openrac_api play_api{};

    mods::fill_play_api(play_api, &kPlayHost, {});
    CHECK(filled(play_api) == 73);
    CHECK(play_api.figure_create != nullptr && play_api.hero_stand_in_read != nullptr);
    openrac_api motion_api{};

    mods::fill_motion_api(motion_api, mods::Host{});
    CHECK(filled(motion_api) == 65);
    CHECK(motion_api.hero_set_pose != nullptr && motion_api.moby_uid != nullptr);
}

// drop_figures takes back only that mod's figures, removing the mobys the game still has, and
// frees their ids for the next figure.
void test_drop_figures_takes_back_one_mods_figures() {
    start(OPENRAC_GAME_PHASE_PLAYING);
    openrac_mod a;
    openrac_mod b;

    CHECK(g_api.figure_create(&a) == 0);
    CHECK(g_api.figure_create(&b) == 1);
    CHECK(g_api.figure_create(&a) == 2);
    // The game freed a's second figure already: nothing to remove for it.
    g_alive.erase(kFirstMoby + 2 * kMobyStep);
    mods::drop_figures(&a);
    CHECK(g_calls == std::vector<std::string>{"remove " + std::to_string(kFirstMoby)});
    CHECK(g_api.figure_remove(&a, 0) == OPENRAC_HOOK_UNKNOWN);
    // b's figure is still b's, and id 0 is free again.
    CHECK(g_api.figure_create(&b) == 0);
    CHECK(g_api.figure_remove(&b, 1) == OPENRAC_HOOK_OK);
    mods::reset_play();
}

// drop_figures drops a start or travel only of its own mod.
void test_drop_figures_drops_only_its_mods_request() {
    start(OPENRAC_GAME_PHASE_PLAYING);
    openrac_mod a;
    const openrac_mod b;

    CHECK(g_api.play_travel(&a, 4) == OPENRAC_HOOK_OK);
    mods::drop_figures(&b);
    mods::play_update();
    CHECK(g_calls == std::vector<std::string>{"travel 4"});
    CHECK(g_api.play_travel(&a, 4) == OPENRAC_HOOK_OK);
    mods::drop_figures(&a);
    mods::play_update();
    CHECK(g_calls.size() == 1);
    mods::reset_play();
}

// drop_figures drops the mod's ammo panel offsets and its camera visibility bypass, not another's.
void test_drop_figures_drops_panel_offsets_and_bypass() {
    start(OPENRAC_GAME_PHASE_PLAYING);
    openrac_mod a;
    const openrac_mod b;
    const int panel = 3;  // any panel handle

    CHECK(g_api.rac1_ammo_panel_offset(&a, panel, 10, -20) == OPENRAC_HOOK_OK);
    CHECK(g_api.camera_visibility_bypass(&a, 1) == OPENRAC_HOOK_OK);
    mods::drop_figures(&b);
    int x = 0;
    int y = 0;

    CHECK(mods::ammo_panel_offset(panel, x, y) && x == 10 && y == -20);
    CHECK(mods::camera_visibility_bypassed());
    mods::drop_figures(&a);
    CHECK(!mods::ammo_panel_offset(panel, x, y));
    CHECK(!mods::camera_visibility_bypassed());
    mods::reset_play();
}

// reset_play cancels a scene and stops the level's mobys under the menus (in that order), forgets
// the figures without asking the game to remove their mobys, and drops what the mods set.
void test_reset_play_forgets_everything() {
    start(OPENRAC_GAME_PHASE_PLAYING);
    openrac_mod a;

    CHECK(g_api.figure_create(&a) == 0);
    CHECK(g_api.play_travel(&a, 4) == OPENRAC_HOOK_OK);
    CHECK(g_api.rac1_ammo_panel_offset(&a, 1, 10, 10) == OPENRAC_HOOK_OK);
    CHECK(g_api.camera_visibility_bypass(&a, 1) == OPENRAC_HOOK_OK);
    g_calls.clear();
    mods::reset_play();
    // Pinned as found: the figure's moby is left in the game (no "remove").
    CHECK((g_calls == std::vector<std::string>{"scene -1", "keep 0"}));
    CHECK(g_api.figure_remove(&a, 0) == OPENRAC_HOOK_UNKNOWN);
    int x = 0;
    int y = 0;

    CHECK(!mods::ammo_panel_offset(1, x, y) && !mods::camera_visibility_bypassed());
    g_calls.clear();
    mods::play_update();
    CHECK(g_calls.empty());
    CHECK(openrac_game_moby_update == nullptr && openrac_game_moby_hit == nullptr);
}

// A start is kept until play_update, one request at a time, a save's bytes copied; a request whose
// phase has gone by then is dropped, not kept for later.
void test_play_update_does_a_request_in_its_phase() {
    start(OPENRAC_GAME_PHASE_FRONT_END);
    openrac_mod a;
    const std::uint8_t save[] = {1, 2, 3};

    CHECK(g_api.play_start(&a, 3, save, sizeof save) == OPENRAC_HOOK_OK);
    CHECK(g_api.play_start(&a, 3, nullptr, 0) == OPENRAC_HOOK_TAKEN);
    CHECK(g_api.play_travel(&a, 3) == OPENRAC_HOOK_TAKEN);
    mods::play_update();
    CHECK(g_calls == std::vector<std::string>{"start 3 3"});
    // Asked in the front end, done in a level: nothing, and nothing kept.
    CHECK(g_api.play_start(&a, 1, nullptr, 0) == OPENRAC_HOOK_OK);
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    mods::play_update();
    CHECK(g_api.play_travel(&a, -1) == OPENRAC_HOOK_OK);
    // The travel to the title leaves from the pause menu too.
    g_phase = OPENRAC_GAME_PHASE_MENU;
    mods::play_update();
    CHECK((g_calls == std::vector<std::string>{"start 3 3", "travel -1"}));
    // Asked in a level, done while loading: nothing.
    CHECK(g_api.play_travel(&a, 2) == OPENRAC_HOOK_OK);
    g_phase = OPENRAC_GAME_PHASE_LOADING;
    mods::play_update();
    CHECK(g_calls.size() == 2);
    CHECK(g_api.play_travel(&a, kLevels) == OPENRAC_HOOK_UNKNOWN);
    mods::reset_play();
}

// The hit the game posts, as the mod's watcher last saw it.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): read and written by watch_hits, a C callback that is handed no user pointer here
openrac_hit g_hit{};
// What the watcher answers the game: nonzero takes the hit.
int g_hit_answer = 0;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// A mod's hit watcher: keeps the hit and answers with g_hit_answer.
int watch_hits(void*, const openrac_hit* hit) {
    g_hit = *hit;
    return g_hit_answer;
}

// A hit reaches the watcher taken while its mod loaded, field for field; any nonzero answer takes
// the hit (1); one watcher only, and none once the load is over.
void test_game_moby_hit_reaches_the_watcher() {
    start(OPENRAC_GAME_PHASE_PLAYING);
    openrac_mod a;
    openrac_mod b;

    mods::play_loading(&a);
    CHECK(openrac_game_moby_hit != nullptr);
    CHECK(g_api.on_moby_hit(&a, watch_hits, nullptr) == OPENRAC_HOOK_OK);
    mods::play_loading(&b);
    CHECK(g_api.on_moby_hit(&b, watch_hits, nullptr) == OPENRAC_HOOK_TAKEN);
    mods::play_loading(nullptr);
    CHECK(g_api.on_moby_hit(&a, watch_hits, nullptr) == OPENRAC_HOOK_TOO_LATE);
    const float at[3] = {1.0f, 2.0f, 3.0f};
    const float speed[3] = {4.0f, 5.0f, 6.0f};

    g_hit_answer = 7;  // any nonzero answer
    CHECK(openrac_game_moby_hit(5, -1, 0x10, 2.5f, at, speed) == 1);
    CHECK(g_hit.size == sizeof g_hit && g_hit.victim == 5 && g_hit.attacker == -1);
    CHECK(g_hit.mask == 0x10 && g_hit.damage == 2.5f);
    CHECK(g_hit.position[2] == 3.0f && g_hit.velocity[0] == 4.0f);
    g_hit_answer = 0;
    CHECK(openrac_game_moby_hit(5, -1, 0x10, 2.5f, at, speed) == 0);
    mods::reset_play();
    CHECK(openrac_game_moby_hit == nullptr);
}

}  // namespace

// Runs the tests in order; returns 1 when a check failed.
int main() {
    runtime::Memory::create();
    mods::fill_play_api(g_api, &kPlayHost, {});
    mods::fill_motion_api(g_api, mods::Host{});
    test_the_fills_set_every_member();
    mods::fill_play_api(g_api, &kPlayHost, {});
    test_drop_figures_takes_back_one_mods_figures();
    test_drop_figures_drops_only_its_mods_request();
    test_drop_figures_drops_panel_offsets_and_bypass();
    test_reset_play_forgets_everything();
    test_play_update_does_a_request_in_its_phase();
    test_game_moby_hit_reaches_the_watcher();

    return test::result();
}
