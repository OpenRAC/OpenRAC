// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mod loader (game/common/mods.h) with real mods: mod_loader_test_mod.c built twice, as
// test-a and test-b, installed into a plugins folder of the test's own with hook points of its own
// (one, Test_Add, written as hostgen's hooks.c writes them). Load, hook chaining in load order,
// settings, frame and pad callbacks, a mod's own refusal, an unknown hook point and a wrong
// signature, status.json, and the slots left null when nothing loads. The test_ functions at the
// end are characterisation tests: they pin the loader's files and lines as they are today.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "check.h"
#include "common/json.h"
#include "mod_api/internal.h"
#include "mod_manifest.h"
#include "mod_menu_rows.h"
#include "mod_play.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/script_binding.h"
#include "polaris/assets/textures/sharp_cells.h"
#include "polaris/features/ui/overlay_images.h"

// mod_play.cpp asks the game for its play host (pickup_animation); there is no game here.
extern "C" {
const openrac_game_play* openrac_game_play_host = nullptr;
}

namespace fs = std::filesystem;
using namespace openrac;

namespace {

// The hook point, as hooks.c writes one.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read it
void* g_slot_add = nullptr;

// The game's own function behind the hook: adds 1.
int add_game(int x) {
    return x + 1;
}

// Calls the hook point as the game would: the mods' chain when one is set, else the game's own.
int add(int x) {
    // A mod set the slot, so its chain runs instead of the game's function.
    if (g_slot_add != nullptr) {
        return reinterpret_cast<int (*)(int)>(g_slot_add)(x);
    }

    return add_game(x);
}

// The test's one hook point, as hooks.c lists them.
const mods::HookPoint kHooks[] = {
    {"Test_Add", "func_00100000", "i32(i32)", &g_slot_add, reinterpret_cast<void*>(add_game)},
};

// The function the mods find by name (api->function): what they report.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read it
std::vector<int> g_records;

// Records `v` as the mods report it.
extern "C" void test_record(int v) {
    g_records.push_back(v);
}

// The handles the "share" test mods gave, in load order.
std::vector<openrac_mod*> g_shared;

// Keeps the handle of a test mod, for the calls it makes about other mods.
extern "C" void test_share(openrac_mod* mod) {
    g_shared.push_back(mod);
}

// The pad hook slot the loader fills for the mods' pad callbacks.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read it
void (*g_pad_hook)(int, unsigned char*, int) = nullptr;

// Writes `text` to `path`, making its folder first.
void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// Returns the whole content of the file at `path`, or an empty string when it cannot be read.
std::string read(const fs::path& path) {
    const std::ifstream in(path, std::ios::binary);
    std::stringstream s;

    s << in.rdbuf();
    return s.str();
}

// Returns the file name a mod's library has on this platform.
const char* library_name() {
#if defined(_WIN32)
    return "test.dll";
#elif defined(__APPLE__)
    return "libtest.dylib";
#else
    return "libtest.so";
#endif
}

// A library is replaced, not written over: macOS kills a process that loads a file it has loaded
// before with other bytes (its code signature is cached by file).
void copy_library(const fs::path& from, const fs::path& to) {
    fs::remove(to);
    fs::copy_file(from, to);
}

// The parts of a test mod's manifest the tests change; the rest is the same for every test mod.
struct Manifest {
    std::string api;    // The interface it is built for.
    std::string extra;  // Text put in after its hooks, as it is.
    std::string games;  // The games it is for.
    std::string hooks;  // The hook points it takes.
};

// The games and hook points of a test mod for the test game.
constexpr const char* kTestGames = R"({"test": ["one"]})";
constexpr const char* kTestHooks = R"(["Test_Add"])";

// Installs test-<which> into `plugins`: its library copied in, and its manifest with `manifest`'s
// parts.
void install_with(
    const fs::path& plugins, const std::string& which, const char* built, const Manifest& manifest
) {
    const fs::path dir = plugins / ("test-" + which);
    const std::string& api = manifest.api;
    const std::string& extra = manifest.extra;
    const std::string& games = manifest.games;
    const std::string& hooks = manifest.hooks;

    fs::create_directories(dir / "lib");
    copy_library(built, dir / "lib" / library_name());
    write(
        dir / "openrac-mod.json",
        R"({"format": 2, "id": "test-)" + which + R"(", "name": "Test", "version": "1.0.0",
        "api": ")"
            + api + R"(", "games": )" + games + R"(, "hooks": )" + hooks + R"(,)" + extra + R"(
        "plugin": {")"
            + std::string(mods::platform_key()) + R"(": "lib/)" + library_name() + R"("},
        "settings": [{"key": "tag", "name": "Tag", "type": "int", "default": 0},
                     {"key": "behaviour", "name": "Behaviour", "type": "choice", "default": "ok",
                      "choices": [{"value": "ok", "name": "OK"}, {"value": "fail", "name": "Fail"},
                                  {"value": "unknown_hook", "name": "Unknown"},
                                  {"value": "bad_signature", "name": "Bad"},
                                  {"value": "input", "name": "Input"},
                                  {"value": "views", "name": "Views"},
                                  {"value": "native_handles", "name": "Native handles"},
                                  {"value": "menu", "name": "Menu"},
                                  {"value": "savestate", "name": "Savestate"},
                                  {"value": "developer_menu", "name": "Developer menu"},
                                  {"value": "rules", "name": "Rules"},
                                  {"value": "twelve", "name": "Twelve"},
                                  {"value": "hud", "name": "Hud"},
                                  {"value": "hud-menu", "name": "Hud over menus"},
                                  {"value": "game_ui", "name": "Game UI"},
                                  {"value": "play", "name": "Play"},
                                  {"value": "world", "name": "World"},
                                  {"value": "z_watchers_fail", "name": "Watchers fail"},
                                  {"value": "hoverboard", "name": "Hoverboard"},
                                  {"value": "kerwan", "name": "Kerwan"},
                                  {"value": "cutscene", "name": "Cutscene"},
                                  {"value": "callback_only", "name": "Callback only"},
                                  {"value": "keep", "name": "Keep"},
                                  {"value": "journal", "name": "Journal"},
                                  {"value": "share", "name": "Share"},
                                  {"value": "service_provider", "name": "Service provider"},
                                  {"value": "service_user", "name": "Service user"}]},
                     {"key": "jump", "name": "Jump", "type": "keybind", "default": "Space"}]})"
    );
}

// Installs test-<which> into `plugins` for the test game, built for interface `api`, with `extra`
// put in its manifest as it is.
void install(
    const fs::path& plugins,
    const std::string& which,
    const char* built,
    const std::string& api = "1.19",
    const std::string& extra = ""
) {
    install_with(plugins, which, built, Manifest{api, extra, kTestGames, kTestHooks});
}

// Installs test-<which> into `plugins` for the `games` given, taking the hook points `hooks`.
void install_for_games(
    const fs::path& plugins,
    const std::string& which,
    const char* built,
    const std::string& games,
    const std::string& hooks
) {
    install_with(plugins, which, built, Manifest{"1.19", "", games, hooks});
}

// Returns the host the loader is given: the test game, its hook point and the plugins list in
// `plugins`.
mods::Host host(const fs::path& plugins) {
    mods::Host h;

    h.game = "test";
    h.version = "one";
    h.openrac_version = "0.0.0";
    h.hooks = kHooks;
    h.hook_count = 1;
    h.list = plugins / "plugins.json";
    h.pad_hook = &g_pad_hook;
    h.now = "2026-10-21T00:00:00+00:00";

    return h;
}

// Returns the test host as Going Commando, with no hook points and no scripts.
mods::Host rac2_host(const fs::path& plugins) {
    mods::Host h = host(plugins);

    h.game = "rac2";
    h.version = "ntsc";
    h.hooks = nullptr;
    h.hook_count = 0;
    h.scripts = nullptr;

    return h;
}

// The test's game play (interface 1.9, game_host.h): the phase and the level loads the test sets,
// five levels, a hero in state 7, figures alive until the next load (the loader checks), saves in
// <cards>/SAVES whose first byte is 'S' and second the level, and what the game was asked to do.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read them
int g_phase = OPENRAC_GAME_PHASE_FRONT_END;
int g_live_picture = -1;
std::uint32_t g_loads = 1;
std::vector<std::string> g_played;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
// The names of the five levels.
const char* const kLevelNames[] = {"Veldin", "Novalis", "Aridia", "Kerwan", "Eudora"};

// The fake level of the world calls: slots 0 to 2 live (keys 0, 1 and none; the first two placed),
// a moby at 0x3000 + 0x100 * slot, a spawn making slot 3, the hero's moby in slot 9, and the bolts.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read them
bool g_live[8] = {true, true, true, false, false, false, false, false};
int g_bolts = 100;
// The class the game reads at the moby at 0x3F00, which the level's list does not hold (interface 1.33).
std::int32_t g_address_class = 511;
// The level's scene playing (-1 none): a scene asked for plays at once, at frame 42.
std::int32_t g_scene = -1;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
// The keys of slots 0 to 2: two keyed mobys and one with none.
constexpr std::int32_t kKeys[] = {0, 1, -1};

// Puts the fake level back as it starts: slots 0 to 2 live, 100 bolts, no scene playing.
void reset_world() {
    std::fill(std::begin(g_live), std::end(g_live), false);
    std::fill(g_live, g_live + 3, true);
    g_bolts = 100;
    g_scene = -1;
}

// Returns the slot of the fake moby at `moby`.
std::int32_t slot_at(gaddr moby) {
    return static_cast<std::int32_t>((moby - 0x3000) / 0x100);
}

// What the game was asked of hero_place: the position's x, the yaw, the flags.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read them
std::array<float, 3> g_placed{};
// What the game was asked of hero_revive: the position's x (-1 none), the flags.
std::array<float, 2> g_revived{};

// The game's camera scripts: starts and ends still to tell, a script running, what was asked, and
// what a mod heard.
int g_script_events = 0;
int g_script_on = 0;
std::int32_t g_script_asked = -9;
float g_script_shown = 0.0f;
std::vector<std::pair<int, int>> g_script_heard;

// The particle kinds the port hands the game (interface 1.33), in order.
std::vector<int> g_particles;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The game play the loader is given: each entry answers from the fake state above.
const openrac_game_play kPlay = {
    5,
    kLevelNames,
    [](std::int32_t* level) {
        *level = g_phase == OPENRAC_GAME_PHASE_PLAYING ? 2 : -1;
        return g_phase;
    },
    [] { return g_loads; },
    [](openrac_game_pose* out) {
        out->state = 7;
        return g_phase == OPENRAC_GAME_PHASE_PLAYING ? 1 : 0;
    },
    [] { return gaddr{0x2000}; },
    [](gaddr moby) { return moby == 0x2000 ? 1 : 0; },
    [](gaddr, const openrac_game_pose* pose) {
        g_played.push_back("pose " + std::to_string(pose->state));
    },
    [](gaddr) { g_played.push_back("remove"); },
    [](int level, const std::uint8_t*, std::uint32_t size) {
        g_played.push_back("start " + std::to_string(level) + " " + std::to_string(size));
        return 1;
    },
    [](int level) {
        g_played.push_back("travel " + std::to_string(level));
        return 1;
    },
    [](std::uint8_t*, std::uint32_t) { return std::uint32_t{0}; },
    "SAVES",
    "save%d.bin",
    2,
    [](const std::uint8_t* save,
       std::uint32_t size,
       std::int32_t* level,
       std::int32_t* bolts,
       std::int32_t* gold,
       std::int32_t* seconds) {
        // A save is at least two bytes and starts with 'S'.
        if (size < 2 || save[0] != 'S') {
            return 0;
        }

        *level = save[1];
        *bolts = *gold = *seconds = 0;
        return 1;
    },
    [](openrac_game_moby_state* out, int max) {
        int n = 0;

        // Each live slot of the fake level.
        for (int slot = 0; slot < 8; ++slot) {
            // A dead slot is not listed.
            if (!g_live[slot]) {
                continue;
            }

            // The slot is counted even when `out` has no room left for it.
            if (n < max) {
                out[n] = {};
                out[n].slot = slot;
                out[n].key = slot < 3 ? kKeys[slot] : -1;
                out[n].flags = slot < 2 ? 0x1u | 0x4u : 0x1u;
            }

            ++n;
        }

        return n;
    },
    [](std::int32_t key) {
        // Only slots 0 to 2 have keys.
        for (int slot = 0; slot < 3; ++slot) {
            // The live slot with the key asked for.
            if (g_live[slot] && kKeys[slot] == key) {
                return slot;
            }
        }

        return -1;
    },
    [](std::int32_t slot) {
        return slot >= 0 && slot < 8 && g_live[slot] ? gaddr(0x3000 + 0x100 * slot) : gaddr{0};
    },
    [](gaddr moby) { return moby >= 0x3000 ? slot_at(moby) : -1; },
    [](gaddr moby, const openrac_game_pose* pose) {
        g_played.push_back(
            "moby_pose " + std::to_string(slot_at(moby)) + " "
            + std::to_string(static_cast<int>(pose->position[0])) + " "
            + std::to_string(static_cast<int>(pose->scale))
        );
    },
    [](gaddr moby) {
        g_played.push_back("moby_kill " + std::to_string(slot_at(moby)));
        g_live[slot_at(moby)] = false;
    },
    [](std::int32_t oclass) {
        g_played.push_back("moby_spawn " + std::to_string(oclass));
        g_live[3] = true;
        return 3;
    },
    [] { return 9; },
    [](const float position[3], gaddr moby) {
        g_played.push_back(
            "stand_in " + std::to_string(static_cast<int>(position[0])) + " "
            + std::to_string(static_cast<int>(position[2])) + " " + std::to_string(moby)
        );
    },
    [](gaddr victim, gaddr attacker, std::uint32_t mask, float damage, const float*, const float*) {
        g_played.push_back(
            "post_hit " + std::to_string(slot_at(victim)) + " " + std::to_string(slot_at(attacker))
            + " " + std::to_string(mask) + " " + std::to_string(static_cast<int>(damage))
        );
    },
    [](const float*, int count) { g_played.push_back("eyes " + std::to_string(count)); },
    [](std::int32_t add) { return g_bolts += add; },
    [](int on) { g_played.push_back("keep " + std::to_string(on)); },
    // What the hero holds (two pieces) and his shots (one of item 15), the figure's.
    [](openrac_game_held* out) {
        *out = {};
        out->count = 2;
        return g_phase == OPENRAC_GAME_PHASE_PLAYING ? 1 : 0;
    },
    [](gaddr, const openrac_game_held* held) {
        g_played.push_back("held " + std::to_string(held->count));
    },
    [](openrac_game_shot* out, int max) {
        // The game has room for no shot.
        if (max < 1) {
            return 0;
        }

        out[0] = {};
        out[0].item = 15;
        return 1;
    },
    [](gaddr, const openrac_game_shot* shot) {
        g_played.push_back("shot " + std::to_string(shot->item));
        return shot->item == 15 ? 1 : 0;
    },
    [](std::int32_t* frame) {
        *frame = 42;
        return g_scene;
    },
    [](std::int32_t scene) {
        g_played.push_back("scene_start " + std::to_string(scene));

        // A negative scene asks for none, so the one playing stays.
        if (scene >= 0) {
            g_scene = scene;
        }

        return 1;
    },
    // A moby hidden or shown; a deletion seen of slot 2 only (a mod's, in slot 4's update); the
    // camera at x 7.
    [](gaddr moby, int hidden) {
        g_played.push_back(
            "moby_hide " + std::to_string(slot_at(moby)) + " " + std::to_string(hidden)
        );
    },
    [](std::int32_t slot, openrac_game_moby_deletion* out) {
        // Only slot 2 has a deletion to tell.
        if (slot != 2) {
            return 0;
        }

        *out = {4, 120, 1, 300, 1};
        return 1;
    },
    [](float out[3]) {
        out[0] = 7.0f;
        out[1] = out[2] = 0.0f;
        return 1;
    },
    nullptr,
    nullptr,
    nullptr,
    "test-world-1",
    [](int level) { return level == 4 ? 0xABCDu : 0u; },
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    [](int on) { g_live_picture = on; },
    [](const float position[3], float yaw, std::uint32_t flags) {
        g_placed = {position[0], yaw, static_cast<float>(flags)};
        return position[0] < 100.0f ? 1 : 0;
    },
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    [](const float position[3], std::uint32_t flags) {
        g_revived = {position != nullptr ? position[0] : -1.0f, static_cast<float>(flags)};
        return flags != OPENRAC_REVIVE_HOLD + 8u ? 1 : 0;
    },
    [](std::int32_t slot) { return slot == 7 ? 3 : -1; },
    [](std::int32_t* id, std::int32_t* started) {
        // No camera script start or end is left to tell.
        if (g_script_events == 0) {
            return 0;
        }

        *id = 737;
        *started = --g_script_events;
        return 1;
    },
    [](float eye[3], float rotation[3], float where[3], std::int32_t* stand_in) {
        eye[0] = rotation[0] = where[0] = 2.0f;
        *stand_in = 1;
        return g_script_on;
    },
    [](std::int32_t id) {
        g_script_asked = id;
        return id != 0 ? 1 : 0;
    },
    [](const float eye[3], const float[3]) {
        g_script_shown = eye[0];
        return 1;
    },
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    [](const float from[3], const float to[3], int* blocked) {
        *blocked = from[0] < to[0] ? 1 : 0;
        return from[1] != 0.0f ? 0 : 1;
    },
    // The 35 calls from save_slot_current to moby_uid: none in the test's game.
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    0,
};

// The state status.json gives a mod, and its reason.
std::pair<std::string, std::string> status_of(const fs::path& plugins, const std::string& id) {
    json::Value v;
    std::string error;

    // A file that does not parse names its error as the state.
    if (!json::parse(read(plugins / "status.json"), v, error)) {
        return {"unreadable: " + error, ""};
    }

    // Looks through the mods' entries for the one of `id`.
    for (const auto& m : v["mods"].items()) {
        // The entry of `id` gives its state and reason.
        if (m["id"].string() == id) {
            return {m["state"].string(), m["reason"].is_string() ? m["reason"].string() : ""};
        }
    }

    return {"absent", ""};
}

// Checks that two mods' hooks chain in load order and each gets its settings and callbacks.
void two_mods_chain_in_load_order(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"tag": 1}},
        {"id": "test-b", "enabled": true, "settings": {"tag": 2}}]})");
    g_records.clear();
    const std::string line = mods::load(host(plugins));

    CHECK(line == "test-a 1.0.0, test-b 1.0.0");
    CHECK(mods::loaded_count() == 2);
    // b loaded last, so it runs first: b(a(game)) = ((0 + 1) * 10 + 1) * 10 + 2.
    CHECK(add(0) == 112);
    CHECK(status_of(plugins, "test-a").first == "loaded");
    CHECK(status_of(plugins, "test-b").first == "loaded");
    CHECK(
        read(plugins / "status.json").find("\"hook_points\": [\"Test_Add\"]") != std::string::npos
    );
    // Frame callbacks in load order; a hook taken in one (after load) is refused (1000 + 3).
    CHECK(mods::g_frame_callbacks);
    mods::frame();
    CHECK((g_records == std::vector<int>{1, 1003, 2, 1003}));
    // Pad callbacks, in load order, on the report.
    CHECK(g_pad_hook != nullptr);
    unsigned char report[18] = {10};

    g_pad_hook(0, report, 18);
    CHECK(report[0] == 13);
    mods::reset();
    CHECK(
        g_slot_add == nullptr && add(0) == 1 && g_pad_hook == nullptr && !mods::g_frame_callbacks
    );
}

// Interface 1.21: a hook point's entry, which the game calls by the point's symbol: the mods'
// replacements, then the game's own. Another signature (i32 and u32 are one) and an unknown point
// get none.
void a_hook_point_is_called_as_the_game_calls_it(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"tag": 1}},
        {"id": "test-b", "enabled": true, "settings": {"tag": 2}}]})");
    // The program's table names the entry by the point's symbol, as hostgen's functions.c does.
    const openrac_fn_entry entries[] = {
        {0x00100000u, reinterpret_cast<openrac_host_fn>(add), "func_00100000"},
    };
    openrac_guest_register(OPENRAC_OVERLAY_EXE, entries, 1);
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0, test-b 1.0.0");
    const openrac_api& api = mods::api_for_tests();

    CHECK(api.api_minor >= 21);
    void* entry = api.hook_entry("Test_Add", "i32(i32)");

    CHECK(entry == reinterpret_cast<void*>(add));
    // b(a(game)), as two_mods_chain_in_load_order has the game call it.
    CHECK(entry != nullptr && reinterpret_cast<int (*)(int)>(entry)(0) == 112);
    CHECK(api.hook_entry("Test_Add", "u32(u32)") == entry);
    CHECK(api.hook_entry("Test_Add", "f32(i32)") == nullptr);
    CHECK(api.hook_entry("Test_Nothing", "i32(i32)") == nullptr);
    CHECK(api.hook_entry(nullptr, "i32(i32)") == nullptr);
    CHECK(api.hook_entry("Test_Add", nullptr) == nullptr);
    mods::reset();
    CHECK(add(0) == 1);
}

// menu_option_set: the newest call for an option wins, one mod's DEFAULT or unload gives back what
// another mod set, and bad calls change nothing. Two handles of the test's own stand for mods.
void menu_options_follow_the_newest_call(const fs::path& plugins) {
    write(
        plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-a", "enabled": true}]})"
    );
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    const openrac_api& api = mods::api_for_tests();
    openrac_mod mod_a;

    mod_a.id = "a";
    openrac_mod mod_b;

    mod_b.id = "b";
    mod_b.manifest.name = "Mod B";
    openrac_mod* a = &mod_a;
    openrac_mod* b = &mod_b;

    CHECK(api.menu_option_set(a, "frame_rate", OPENRAC_MENU_OPTION_ON) == OPENRAC_OK);
    CHECK(mods::menu_option("frame_rate") == OPENRAC_MENU_OPTION_ON);
    CHECK(api.menu_option_set(b, "frame_rate", OPENRAC_MENU_OPTION_OFF) == OPENRAC_OK);
    CHECK(mods::menu_option("frame_rate") == OPENRAC_MENU_OPTION_OFF);
    CHECK(mods::menu_option_state("frame_rate").by == "Mod B");  // the manifest's name
    CHECK(api.menu_option_set(b, "frame_rate", OPENRAC_MENU_OPTION_DEFAULT) == OPENRAC_OK);
    CHECK(mods::menu_option("frame_rate") == OPENRAC_MENU_OPTION_ON);
    CHECK(api.menu_option_set(a, "frame_rate", OPENRAC_MENU_OPTION_OFF) == OPENRAC_OK);
    CHECK(mods::menu_option("frame_rate") == OPENRAC_MENU_OPTION_OFF);
    CHECK(mods::menu_option_state("frame_rate").by == "a");  // no name: the id
    CHECK(api.menu_option_set(a, "", OPENRAC_MENU_OPTION_ON) == OPENRAC_E_UNKNOWN);
    CHECK(api.menu_option_set(a, nullptr, OPENRAC_MENU_OPTION_ON) == OPENRAC_E_UNKNOWN);
    CHECK(api.menu_option_set(nullptr, "vsync", OPENRAC_MENU_OPTION_ON) == OPENRAC_E_UNKNOWN);
    CHECK(api.menu_option_set(a, "frame_rate", 3) == OPENRAC_E_UNKNOWN);
    CHECK(api.menu_option_set(a, "frame_rate", -1) == OPENRAC_E_UNKNOWN);
    CHECK(mods::menu_option("frame_rate") == OPENRAC_MENU_OPTION_OFF);
    CHECK(mods::menu_option("vsync") == OPENRAC_MENU_OPTION_DEFAULT);
    mods::reset();
    CHECK(mods::menu_option("frame_rate") == OPENRAC_MENU_OPTION_DEFAULT);
}

// Every call of the table is filled: each member from `log` on is a function, and a mod built for
// this minor finds none of them null (mod_api/<area>.cpp, sdk/api/members.tsv).
void every_call_of_the_table_is_filled(const fs::path& plugins) {
    write(
        plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-a", "enabled": true}]})"
    );
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    const openrac_api& api = mods::api_for_tests();

    CHECK(api.size == sizeof(openrac_api));
    const auto* bytes = reinterpret_cast<const unsigned char*>(&api);

    // Each pointer-sized member from `log` to the table's end.
    for (std::size_t at = offsetof(openrac_api, log); at < sizeof(openrac_api);
         at += sizeof(void*)) {
        const void* call = nullptr;

        std::memcpy(static_cast<void*>(&call), bytes + at, sizeof call);

        // A null member is named so the failure says which one.
        if (call == nullptr) {
            std::fprintf(stderr, "openrac_api member at offset %zu is null\n", at);
        }

        CHECK(call != nullptr);
    }

    mods::reset();
}

// Checks that a mod which failed to load by `behaviour` has the reason that way of failing writes.
void check_failure_reason(const std::string& behaviour, const std::string& reason) {
    // Each way of failing writes its own reason.
    if (behaviour == "fail") {
        CHECK(reason == "this mod refuses on purpose");
    } else if (behaviour == "unknown_hook") {
        CHECK(reason.find("no hook point Test_Nothing") != std::string::npos);
    } else {
        CHECK(reason.find("is i32(i32) here, not void(i32)") != std::string::npos);
    }
}

// Checks that a mod that refuses, names an unknown hook or has a wrong signature is unloaded.
void a_mod_that_fails_is_taken_back(const fs::path& plugins) {
    // The three ways the second mod fails to load.
    for (const char* behaviour : {"fail", "unknown_hook", "bad_signature"}) {
        write(
            plugins / "plugins.json",
            std::string(R"({"format": 1, "mods": [
            {"id": "test-a", "settings": {"tag": 1}},
            {"id": "test-b", "settings": {"tag": 2, "behaviour": ")")
                + behaviour + R"("}}]})"
        );
        g_records.clear();
        const std::string line = mods::load(host(plugins));
        CHECK(line == "test-a 1.0.0 (1 not loaded: plugins/status.json)");
        CHECK(add(0) == 11);  // a's only: (0 + 1) * 10 + 1
        const auto [state, reason] = status_of(plugins, "test-b");
        CHECK(state == "failed");

        check_failure_reason(behaviour, reason);

        mods::frame();
        CHECK((g_records == std::vector<int>{1, 1003}));  // a's callback only
        mods::reset();
        CHECK(g_slot_add == nullptr);
    }
}

// Checks that a mod turned off, one for a newer interface and one not installed are never opened.
void refused_before_opening(const fs::path& plugins) {
    install(plugins, "b", OPENRAC_TEST_MOD_B, "2.0");
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": false}, {"id": "test-b"}, {"id": "test-c"}]})");
    CHECK(mods::load(host(plugins)) == "none (2 not loaded: plugins/status.json)");
    CHECK(g_slot_add == nullptr);
    CHECK(status_of(plugins, "test-a").first == "absent");  // off: not written
    CHECK(status_of(plugins, "test-b").second.find("needs interface 2.0") != std::string::npos);
    CHECK(status_of(plugins, "test-c").second.find("not installed") != std::string::npos);
    mods::reset();
    install(plugins, "b", OPENRAC_TEST_MOD_B);
}

// Checks that purist mode and a missing list load no mod.
void purist_and_no_list(const fs::path& plugins) {
    mods::Host h = host(plugins);

    h.purist = true;
    CHECK(mods::load(h) == "none (purist mode)");
    CHECK(g_slot_add == nullptr);
    mods::reset();
    h = host(plugins / "nowhere");
    CHECK(mods::load(h) == "none");
    mods::reset();
}

// The library's id must be its manifest's.
void a_library_of_another_id(const fs::path& plugins) {
    copy_library(OPENRAC_TEST_MOD_A, plugins / "test-b" / "lib" / library_name());
    write(plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-b"}]})");
    CHECK(mods::load(host(plugins)) == "none (1 not loaded: plugins/status.json)");
    CHECK(
        status_of(plugins, "test-b").second.find("its library is mod \"test-a\"")
        != std::string::npos
    );
    mods::reset();
    install(plugins, "b", OPENRAC_TEST_MOD_B);
}

// A player's install, with no checkout anywhere: the launcher's per-user install folder
// (~/OpenRAC by default), the game's set-up folder in it, a mod as the launcher installs one from its
// .zip (the SDK's layout, lib/<platform>/<file>), the list named on the command line as the launcher
// names it, and the program started in an unrelated folder. Nothing is looked for beside the program
// or in a source tree: an installed launcher's own folder (an AppImage, an .app) is read-only.
void an_installed_launchers_layout(const fs::path& root) {
    const fs::path data = root / "home" / "OpenRAC" / "active" / "test" / "data";
    const fs::path plugins = data / "plugins";
    const fs::path mod = plugins / "test-a";
    const fs::path lib = fs::path("lib") / mods::platform_key() / library_name();

    fs::create_directories(mod / lib.parent_path());
    copy_library(OPENRAC_TEST_MOD_A, mod / lib);
    write(
        mod / "openrac-mod.json",
        R"({"format": 2, "id": "test-a", "name": "Test", "version": "1.0.0",
        "api": "1.19", "games": {"test": ["one"]}, "hooks": ["Test_Add"],
        "plugin": {")"
            + std::string(mods::platform_key()) + R"(": ")" + lib.generic_string() + R"("},
        "settings": [{"key": "tag", "name": "Tag", "type": "int", "default": 0}]})"
    );
    write(
        plugins / "plugins.json",
        R"({"format": 1, "mods": [{"id": "test-a", "enabled": true, "settings": {"tag": 4}}]})"
    );
    const fs::path elsewhere = root / "somewhere-else";
    fs::create_directories(elsewhere);
    const fs::path before = fs::current_path();
    fs::current_path(elsewhere);
    const std::string line = mods::load(host(plugins));
    fs::current_path(before);
    CHECK(line == "test-a 1.0.0");
    CHECK(add(0) == 14);
    CHECK(status_of(plugins, "test-a").first == "loaded");
    // Only status.json is written, beside the list; nothing in the folder the program ran in.
    CHECK(fs::is_empty(elsewhere));
    mods::reset();
}

// The keyboard and mouse (interface 1.2): the mod takes the keyboard during load, reads the
// state the host gives for the tick, and asks for the cursor (let go while the overlay is open).
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read them
openrac_input g_input{};
std::uint32_t g_taken = 0;
int g_captures = 0;
bool g_captured = false;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Checks that the mod takes the keyboard, reads the tick's input and asks for the cursor.
void input_reaches_the_mod(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "input", "jump": "KeyQ"}}]})");
    mods::Host h = host(plugins);

    g_input = openrac_input{};
    g_input.size = sizeof g_input;
    g_taken = 0;
    g_captures = 0;
    h.input = [] {
        return static_cast<const openrac_input*>(&g_input);
    };
    h.take_input = [](std::uint32_t devices) {
        g_taken |= devices;
    };
    h.capture_mouse = [](bool capture) {
        ++g_captures;
        g_captured = capture;
    };
    CHECK(mods::load(h) == "test-a 1.0.0");
    CHECK(g_taken == OPENRAC_INPUT_KEYBOARD);
    CHECK(g_captures == 1 && g_captured);
    g_input.keys[26] = OPENRAC_KEY_HELD;
    g_input.mouse_dx = 7.0f;
    g_input.overlay = 1;
    unsigned char report[18] = {0};

    CHECK(g_pad_hook != nullptr);
    g_pad_hook(0, report, 18);
    CHECK(report[1] == 0x57 && report[2] == 7);
    CHECK(g_captures == 2 && !g_captured);  // the overlay is open: it lets the cursor go
    mods::reset();

    // Without a host's input (a test, no window) the state is all released, never null.
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "input"}}]})");
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    unsigned char quiet[18] = {0, 9, 9};

    g_pad_hook(0, quiet, 18);
    CHECK(quiet[1] == 0 && quiet[2] == 0);
    mods::reset();
}

// The views and the Vulkan device (interface 1.4): one mod has them, given to the host once load
// is over, taken back at reset; a second mod asking is refused; the graphics are none without a
// window; and the mods load before the window only for a manifest with "vulkan_device".
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read them
const openrac_view_source* g_views = nullptr;
int g_views_given = 0;
const openrac_vulkan_setup* g_vulkan = nullptr;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// A mod's menu entry and page (interface 1.5): its label listed, its page's drawing sent to the
// host's menu_rect and menu_text while its callback runs (and only then), closed on what the mod
// returns; an entry after load is refused; reset takes the entries back.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read it
std::vector<std::string> g_drawn;

// Checks that a mod's menu entry is listed and its page draws through the host only in its
// callback.
void a_menu_page_draws_through_the_host(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "menu"}}]})");
    mods::Host h = host(plugins);

    g_drawn.clear();
    g_records.clear();
    h.menu_rect = [](int x, int y, int width, int height, std::uint32_t rgba) {
        g_drawn.push_back(std::format("rect {} {} {} {} {:08x}", x, y, width, height, rgba));
    };
    h.menu_text = [](int x, int y, int size, std::uint32_t rgba, const char* text) {
        g_drawn.push_back(std::format("text {} {} {} {:08x} {}", x, y, size, rgba, text));
    };
    CHECK(mods::load(h) == "test-a 1.0.0");
    CHECK(mods::menu_entry_count() == 1 && mods::menu_entry_label(0) == "Join the fun");
    CHECK(mods::menu_entry_label(1).empty());
    openrac_menu_frame frame{};

    frame.size = sizeof frame;
    frame.opened = 1;
    CHECK(!mods::run_menu_page(0, frame));
    CHECK(g_drawn.size() == 2);
    CHECK(g_drawn.size() == 2 && g_drawn[0] == "rect 10 20 30 40 ffffffff");
    CHECK(g_drawn.size() == 2 && g_drawn[1] == "text 1 2 3 ff0000ff HELLO");
    frame.opened = 0;
    frame.pressed = OPENRAC_PAD_CROSS;
    CHECK(mods::run_menu_page(0, frame));
    CHECK(g_drawn.size() == 4 && g_drawn[3] == "text 1 2 3 ff0000ff AGAIN");
    // Outside its page a mod draws nothing, and an entry after load is refused.
    mods::frame();
    CHECK(g_drawn.size() == 4);
    CHECK(std::find(g_records.begin(), g_records.end(), 1100 + 3) != g_records.end());
    CHECK(mods::run_menu_page(1, frame));  // no such page: closed
    mods::reset();
    CHECK(mods::menu_entry_count() == 0);
}

// The mods a party has to agree on (interface 1.14): the mods loaded and their settings as read this
// run, the rules a mod publishes and the host's it takes, the replay switch.
void a_party_reads_the_mods(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "rules", "tag": 7}},
        {"id": "test-b", "enabled": true}]})");
    g_records.clear();
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0, test-b 1.0.0");
    const openrac_api& api = mods::api_for_tests();

    CHECK(api.api_minor >= 14 && api.mod_count() == 2);
    openrac_mod_entry entry{};

    entry.size = sizeof entry;
    CHECK(api.mod_entry(0, &entry) == OPENRAC_HOOK_OK);
    CHECK(std::string(entry.id) == "test-a" && std::string(entry.version) == "1.0.0");
    CHECK(entry.party == OPENRAC_PARTY_MOD_GAMEPLAY && entry.settings == 3);
    CHECK(api.mod_entry(2, &entry) == OPENRAC_HOOK_UNKNOWN);
    openrac_mod_setting setting{};

    setting.size = sizeof setting;
    CHECK(api.mod_setting(0, 0, &setting) == OPENRAC_HOOK_OK);
    CHECK(
        std::string(setting.key) == "tag" && std::string(setting.value) == "7"
        && !setting.is_default
    );
    CHECK(api.mod_setting(0, 1, &setting) == OPENRAC_HOOK_OK);
    CHECK(std::string(setting.value) == "rules" && std::string(setting.shown) == "Rules");
    CHECK(api.mod_setting(1, 0, &setting) == OPENRAC_HOOK_OK);
    CHECK(std::string(setting.value) == "0" && setting.is_default);
    CHECK(api.mod_setting(0, 3, &setting) == OPENRAC_HOOK_UNKNOWN);

    // What it published (a blob too big is refused, what was there stays); nothing from the other.
    char blob[8] = {};
    std::uint32_t version = 0;

    CHECK(api.party_rules_read(0, blob, sizeof blob, &version) == 3);
    CHECK(std::string(blob) == "abc" && version == 1);
    CHECK(std::string(api.party_rules_text(0)) == "Bolts x2");
    CHECK(api.party_rules_read(1, blob, sizeof blob, &version) == -1);

    // The host's reach the one that listens, and only it.
    CHECK(api.party_rules_deliver(0, "xy", 2) == OPENRAC_HOOK_OK);
    CHECK(api.party_rules_deliver(0, nullptr, 0) == OPENRAC_HOOK_OK);
    CHECK(api.party_rules_deliver(1, "xy", 2) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.party_rules_deliver(7, "xy", 2) == OPENRAC_HOOK_UNKNOWN);
    CHECK(std::count(g_records.begin(), g_records.end(), 7000 + 20 + ('x' - 'a')) == 1);
    CHECK(std::count(g_records.begin(), g_records.end(), 7000) == 1);

    CHECK(api.party_replaying() == 0);
    api.party_replay(1);
    CHECK(api.party_replaying() == 1);
    api.party_replay(0);
    mods::reset();
}

// A mod's own settings (interface 1.15): set for the run and written into the launcher's list,
// every other mod and setting kept; a key the manifest does not declare, a setting of another type
// and a value it refuses are refused. The launcher's change is heard once the list is read again
// (about a second of ticks), the mod's own write is not.
// Interface 1.16: a mod's data goes beside each save the game writes (none for a blank slot), comes
// back when the game plays a save it read whole (the mod told), and a new game starts with none.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read it
int g_save_slot = -1;

// Returns how many times the mods reported `record` since the records were cleared.
std::ptrdiff_t times_seen(int record) {
    return std::count(g_records.begin(), g_records.end(), record);
}

// Loads the journal mod with the game's current save slot, playing, and checks that it set its
// data, had a too big one refused and read it back.
void load_the_journal_mod(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "journal"}}]})");
    mods::Host h = host(plugins);
    static openrac_game_play play = kPlay;

    play.save_slot_current = [] {
        return g_save_slot;
    };
    h.play = &play;
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    g_save_slot = -1;
    g_records.clear();
    CHECK(mods::load(h) == "test-a 1.0.0");
    // Set; too big, refused; read back.
    CHECK(times_seen(13000) == 1 && times_seen(13011) == 1 && times_seen(13023) == 1);
    CHECK(openrac_game_save_written != nullptr && openrac_game_save_read != nullptr);
}

// Checks that a save written carries the mod's data beside it, and a blank slot keeps none.
void check_a_written_save(const fs::path& card) {
    // A save written: the mod's data beside it, by its id and version, as base64 ("abc").
    const fs::path save2 = card / "save2.bin";

    write(save2, "S2");
    openrac_game_save_written(save2.string().c_str(), 1);
    std::ifstream in(save2.string() + ".moddata", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    in.close();
    CHECK(
        text.find("\"test-a\": {\"version\": \"1.0.0\", \"data\": \"YWJj\"}") != std::string::npos
    );
    CHECK(!fs::exists(card / ".save2.bin.moddata.tmp"));
    // A blank slot keeps none.
    openrac_game_save_written(save2.string().c_str(), 0);
    CHECK(!fs::exists(save2.string() + ".moddata"));
}

// Checks that a save read whole keeps its data aside until the game plays it, then the mod is told.
void check_a_read_save_is_played(const fs::path& card) {
    // Another save read whole: its data kept aside until the game plays it, then the mod's ("xyz",
    // 3 bytes), the mod told once.
    const fs::path save3 = card / "save3.bin";

    write(save3, "S3");
    write(
        fs::path(save3.string() + ".moddata"),
        R"({"format": 1, "mods": {"test-a": {"version": "0.9.0", "data": "eHl6"}, "gone": {"data": "AA=="}}})"
    );
    openrac_game_save_read(save3.string().c_str(), 3);
    g_records.clear();
    mods::frame();
    CHECK(times_seen(13103) == 0);
    g_save_slot = 3;
    mods::frame();
    mods::frame();
    CHECK(times_seen(13103) == 1 && times_seen(13200 + 'x') == 1 && times_seen(13301) == 1);
}

// Checks that nothing changes while the level loads, and a new game starts with no data.
void check_a_new_game_starts_with_none() {
    // While the level loads nothing changes; a new game (no save for it) starts with none.
    g_records.clear();
    g_save_slot = -1;
    g_phase = OPENRAC_GAME_PHASE_LOADING;
    mods::frame();
    CHECK(std::none_of(g_records.begin(), g_records.end(), [](int r) {
        return r >= 13100 && r < 13400;
    }));
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    mods::frame();
    mods::frame();
    CHECK(times_seen(13100) == 1 && times_seen(13200) == 1);
}

// Checks that a new game after a played save writes its first save with none of the old data.
void check_a_new_game_after_a_save(const fs::path& card) {
    const fs::path save3 = card / "save3.bin";

    // A save played, then a new game the host announces (rac1: NewGameInit), which writes its first
    // save at once into a slot the player chose: that save takes none of the old game's data, and
    // the mod is told at the next tick, whatever the phase.
    openrac_game_save_read(save3.string().c_str(), 3);
    g_save_slot = 3;
    mods::frame();
    CHECK(openrac_game_new_game != nullptr);
    openrac_game_new_game();
    const fs::path save4 = card / "save4.bin";

    write(save4, "S4");
    openrac_game_save_written(save4.string().c_str(), 1);
    CHECK(!fs::exists(save4.string() + ".moddata"));
    g_records.clear();
    g_save_slot = 4;
    g_phase = OPENRAC_GAME_PHASE_LOADING;
    mods::frame();
    CHECK(times_seen(13100) == 1 && times_seen(13200) == 1);
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    mods::frame();
    CHECK(times_seen(13100) == 1);
}

// Checks that a loaded save the game writes again before it plays it keeps its mods' data, which the
// mod then gets, and that a blank slot written there still loses it.
void test_a_loaded_save_written_again_keeps_its_data(const fs::path& card) {
    const fs::path save5 = card / "save5.bin";
    const fs::path data5 = save5.string() + ".moddata";

    const std::string kept =
        R"({"format": 1, "mods": {"test-a": {"version": "1.0.0", "data": "eHl6"}}})";

    write(save5, "S5");
    write(data5, kept);
    g_phase = OPENRAC_GAME_PHASE_LOADING;
    openrac_game_save_read(save5.string().c_str(), 5);
    openrac_game_save_written(save5.string().c_str(), 1);
    std::ifstream in(data5, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    in.close();
    CHECK(text == kept);

    // The game plays the save: the mod is told of its 3 bytes, "xyz".
    g_records.clear();
    g_save_slot = 5;
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    mods::frame();
    CHECK(times_seen(13103) == 1 && times_seen(13200 + 'x') == 1);

    // A blank slot has no game for the data to belong to.
    openrac_game_save_read(save5.string().c_str(), 5);
    openrac_game_save_written(save5.string().c_str(), 0);
    CHECK(!fs::exists(data5));

    // The next check starts from a new game, with no data and no save read.
    openrac_game_new_game();
    mods::frame();
}

// Checks that a save written without the mod's data removes its data file, and unloads the mod.
void check_a_save_without_data(const fs::path& card) {
    const fs::path save3 = card / "save3.bin";

    // Saved without the mod's data now: the save's file goes.
    write(fs::path(save3.string() + ".moddata"), "{}");
    openrac_game_save_written(save3.string().c_str(), 1);
    CHECK(!fs::exists(save3.string() + ".moddata"));
    g_phase = OPENRAC_GAME_PHASE_FRONT_END;
    mods::reset();
}

// Checks that a mod's data is saved and loaded with the game's saves.
void a_mods_data_goes_with_the_saves(const fs::path& plugins, const fs::path& dir) {
    load_the_journal_mod(plugins);
    const fs::path card = dir / "card";

    fs::create_directories(card);
    check_a_written_save(card);
    check_a_read_save_is_played(card);
    check_a_new_game_starts_with_none();
    check_a_new_game_after_a_save(card);
    test_a_loaded_save_written_again_keeps_its_data(card);
    check_a_save_without_data(card);
}

// Loads test-a with the game's segment query: a wall at x = 10 and a moby (slot 7) at x = 5.
void load_with_the_collision_line(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true}]})");
    mods::Host h = host(plugins);
    static openrac_game_play play = kPlay;

    play.moby_at = [](std::int32_t slot) {
        return slot == 7 ? gaddr{0x3000} : gaddr{0};
    };
    play.slot_of = [](gaddr moby) {
        return moby == 0x3000 ? std::int32_t{7} : std::int32_t{-1};
    };
    play.collision_line = [](const float from[3],
                             const float to[3],
                             int level,
                             int mobys,
                             std::uint32_t ignore,
                             float point[3],
                             float normal[3],
                             std::int32_t* surface,
                             std::uint32_t* moby) {
        const bool on_moby = mobys != 0 && ignore != 0x3000 && from[0] < 5.0f && to[0] >= 5.0f;
        const bool on_wall = level != 0 && from[0] < 10.0f && to[0] >= 10.0f;

        // A line that crosses neither the moby nor the wall hits nothing.
        if (!on_moby && !on_wall) {
            return 0;
        }

        point[0] = on_moby ? 5.0f : 10.0f;
        point[1] = point[2] = 0.0f;
        normal[0] = -1.0f;
        normal[1] = normal[2] = 0.0f;
        *surface = on_moby ? -1 : 3;
        *moby = on_moby ? 0x3000u : 0u;
        return 1;
    };
    h.play = &play;
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    CHECK(mods::load(h) == "test-a 1.0.0");
}

// Checks what the mod's line queries hit: the moby by its slot, the wall past an ignored moby,
// nothing when short, and a refusal for no flags, a point that is not a number or a small struct.
void check_the_line_queries() {
    const openrac_api& api = mods::api_for_tests();
    const float from[3] = {0.0f, 0.0f, 0.0f};
    const float to[3] = {20.0f, 0.0f, 0.0f};
    const float short_to[3] = {3.0f, 0.0f, 0.0f};
    openrac_line_hit hit{};

    hit.size = sizeof hit;
    CHECK(
        api.collision_line(from, to, OPENRAC_LINE_LEVEL | OPENRAC_LINE_MOBYS, -1, &hit)
        == OPENRAC_HOOK_OK
    );
    CHECK(hit.hit == 1 && hit.moby == 7 && hit.point[0] == 5.0f && hit.surface == -1);
    CHECK(
        api.collision_line(from, to, OPENRAC_LINE_LEVEL | OPENRAC_LINE_MOBYS, 7, &hit)
        == OPENRAC_HOOK_OK
    );
    CHECK(hit.hit == 1 && hit.moby == -1 && hit.point[0] == 10.0f && hit.surface == 3);
    CHECK(
        api.collision_line(from, to, OPENRAC_LINE_MOBYS, 7, &hit) == OPENRAC_HOOK_OK && hit.hit == 0
    );
    CHECK(api.collision_line(from, short_to, OPENRAC_LINE_LEVEL, -1, &hit) == OPENRAC_HOOK_OK);
    CHECK(hit.hit == 0 && hit.moby == -1);
    // No flags, a size too small, a point that is not a number: refused.
    CHECK(api.collision_line(from, to, 0, -1, &hit) == OPENRAC_HOOK_UNKNOWN);
    const float nan_to[3] = {std::nanf(""), 0.0f, 0.0f};

    CHECK(api.collision_line(from, nan_to, OPENRAC_LINE_LEVEL, -1, &hit) == OPENRAC_HOOK_UNKNOWN);
    hit.size = 4;
    CHECK(api.collision_line(from, to, OPENRAC_LINE_LEVEL, -1, &hit) == OPENRAC_HOOK_UNKNOWN);
}

// Interface 1.17: the game's own segment query, asked by a mod. The test's game has a wall at x = 10
// and a moby (slot 7) at x = 5; the moby hit comes back by its slot, one passed over is not hit.
void a_mod_asks_the_games_collision(const fs::path& plugins) {
    load_with_the_collision_line(plugins);
    check_the_line_queries();
    g_phase = OPENRAC_GAME_PHASE_FRONT_END;
    mods::reset();
}

// Checks that a mod sets its own settings, and hears the launcher's change once.
void a_mod_sets_its_own_settings(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "keep"}},
        {"id": "test-b", "enabled": true, "settings": {"tag": 3}}]})");
    g_records.clear();
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0, test-b 1.0.0");
    const auto seen = [](int record) {
        return std::count(g_records.begin(), g_records.end(), record);
    };

    // Set; no such key; a bool for an int; not a choice; a keybind; no such key name; a float for
    // an int; the tag read back; the keybind read back.
    for (const int record : {12000, 12011, 12021, 12031, 12040, 12051, 12061, 12342, 12201}) {
        CHECK(seen(record) == 1);
    }

    std::vector<mods::ListEntry> list;
    std::string error;

    CHECK(mods::parse_list(read(plugins / "plugins.json"), list, error) && list.size() == 2);
    CHECK(list[0].id == "test-a" && list[0].settings["tag"].number() == 42);
    CHECK(list[0].settings["behaviour"].string() == "keep");
    CHECK(list[0].settings["jump"].string() == "KeyW,ArrowUp");
    CHECK(list[1].id == "test-b" && list[1].settings["tag"].number() == 3 && list[1].enabled);
    CHECK(!fs::exists(plugins / "plugins.json.port.tmp"));

    // The mod's own write: not heard, however many ticks.
    for (int i = 0; i < 150; ++i) {
        mods::frame();
    }

    CHECK(std::none_of(g_records.begin(), g_records.end(), [](int r) {
        return r >= 12100 && r < 12200;
    }));

    // The launcher's: heard once, the new value read.
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "keep", "tag": 7}},
        {"id": "test-b", "enabled": true, "settings": {"tag": 3}}]})");
    fs::last_write_time(
        plugins / "plugins.json",
        fs::last_write_time(plugins / "plugins.json") + std::chrono::seconds(5)
    );

    // Frames enough for the loader to read the list again.
    for (int i = 0; i < 150; ++i) {
        mods::frame();
    }

    CHECK(seen(12107) == 1);
    mods::reset();
}

// Loads test-a and the mod built for this interface as "share" (each gives its handle and hears its
// settings change), and test-b, which never looks at its settings again. Returns the two handles.
std::pair<openrac_mod*, openrac_mod*> load_the_sharing_mods(
    const fs::path& plugins, const openrac_game_play* play = nullptr
) {
    mods::Host h = host(plugins);

    h.play = play;
    install(
        plugins,
        "current",
        OPENRAC_TEST_MOD_CURRENT,
        std::format("{}.{}", OPENRAC_MOD_API_MAJOR, OPENRAC_MOD_API_MINOR)
    );
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "share"}},
        {"id": "test-b", "enabled": true, "settings": {"tag": 3}},
        {"id": "test-current", "enabled": true, "settings": {"behaviour": "share"}}]})");
    g_records.clear();
    g_shared.clear();
    CHECK(mods::load(h) == "test-a 1.0.0, test-b 1.0.0, test-current 1.0.0");
    CHECK(g_shared.size() == 2);

    return g_shared.size() == 2 ? std::pair{g_shared[0], g_shared[1]}
                                : std::pair<openrac_mod*, openrac_mod*>{};
}

// Returns the text openrac_api.mod_setting gives of setting `setting` of mod `index`.
std::string setting_now(int index, int setting) {
    openrac_mod_setting s{};

    s.size = sizeof s;
    return mods::api_for_tests().mod_setting(index, setting, &s) == OPENRAC_OK ? s.value : "";
}

// What the mods recorded of settings that changed, in order: 12100 + its tag for a mod told of its
// own, 16000 + 10 * the mod + the setting for one that listens to every mod's.
std::vector<int> settings_told() {
    std::vector<int> told;

    std::copy_if(g_records.begin(), g_records.end(), std::back_inserter(told), [](int r) {
        return (r >= 12100 && r < 12200) || r >= 16000;
    });
    return told;
}

// Checks what each setting takes, as another mod reads it (mod_setting_info, mod_setting_choice).
void check_the_settings_info(openrac_mod* mod) {
    const openrac_api& api = mods::api_for_tests();
    openrac_mod_setting_info info{};

    info.size = sizeof info;
    CHECK(api.mod_setting_info(mod, 0, 0, &info) == OPENRAC_OK);
    CHECK(info.type == OPENRAC_SETTING_INT && info.flags == OPENRAC_SETTING_LIVE);
    CHECK(info.choices == 0 && std::string(info.fallback) == "0");
    CHECK(api.mod_setting_info(mod, 0, 1, &info) == OPENRAC_OK);
    CHECK(info.type == OPENRAC_SETTING_CHOICE && info.choices > 2);
    CHECK(std::string(info.fallback) == "ok" && std::string(info.section).empty());
    CHECK(api.mod_setting_info(mod, 1, 2, &info) == OPENRAC_OK);
    CHECK(info.type == OPENRAC_SETTING_KEYBIND && info.flags == 0 && info.binds == 2);
    // Its own mod locked "tag", and only it.
    CHECK(api.mod_setting_info(mod, 2, 0, &info) == OPENRAC_OK);
    CHECK(info.flags == (OPENRAC_SETTING_LIVE | OPENRAC_SETTING_LOCKED));
    CHECK(api.mod_setting_info(mod, 2, 2, &info) == OPENRAC_OK);
    CHECK(info.flags == OPENRAC_SETTING_LIVE);
    CHECK(api.mod_setting_info(mod, 0, 3, &info) == OPENRAC_E_UNKNOWN);
    info.size = 8;
    CHECK(api.mod_setting_info(mod, 0, 0, &info) == OPENRAC_E_UNKNOWN);

    const char* value = nullptr;
    const char* name = nullptr;

    CHECK(api.mod_setting_choice(mod, 0, 1, 1, &value, &name) == OPENRAC_OK);
    CHECK(std::string(value) == "fail" && std::string(name) == "Fail");
    CHECK(api.mod_setting_choice(mod, 0, 1, 99, &value, &name) == OPENRAC_E_UNKNOWN);
    CHECK(api.mod_setting_choice(mod, 0, 0, 0, &value, &name) == OPENRAC_E_UNKNOWN);
}

// Another mod's settings (interface 1.43): what they take, a value set that is checked, applied and
// written, its mod and the mods that listen told once after the tick, a lock, and a mod that only
// reads its settings at its start.
void a_mod_sets_another_mods_settings(const fs::path& plugins) {
    const auto [first, current] = load_the_sharing_mods(plugins);
    const openrac_api& api = mods::api_for_tests();

    check_the_settings_info(current);
    openrac_mod_setting before{};

    before.size = sizeof before;
    CHECK(api.mod_setting(0, 0, &before) == OPENRAC_OK);

    // Checked as the launcher checks it: not a number, not a choice, no such key, no such mod.
    CHECK(api.mod_setting_set(current, 0, "tag", "x") == OPENRAC_E_UNKNOWN);
    CHECK(api.mod_setting_set(current, 0, "tag", "1.5") == OPENRAC_E_UNKNOWN);
    CHECK(api.mod_setting_set(current, 0, "behaviour", "nope") == OPENRAC_E_UNKNOWN);
    CHECK(api.mod_setting_set(current, 0, "missing", "1") == OPENRAC_E_UNKNOWN);
    CHECK(api.mod_setting_set(current, 9, "tag", "1") == OPENRAC_E_UNKNOWN);
    mods::frame();
    CHECK(settings_told().empty());

    // Set twice in a tick: the last counts, and each hears it once, after the tick.
    CHECK(api.mod_setting_set(current, 0, "tag", "5") == OPENRAC_OK);
    CHECK(api.mod_setting_set(current, 0, "tag", "8") == OPENRAC_OK);
    CHECK(setting_now(0, 0) == "8" && std::string(before.value) == "0");
    CHECK(settings_told().empty());
    mods::frame();
    CHECK((settings_told() == std::vector<int>{12108, 16000}));
    mods::frame();
    CHECK(settings_told().size() == 2);
    // The value it has already is no change.
    CHECK(api.mod_setting_set(current, 0, "tag", "8") == OPENRAC_OK);
    mods::frame();
    CHECK(settings_told().size() == 2);

    // Locked for another mod, not for its own; its own call tells the listeners alone.
    CHECK(api.mod_setting_set(first, 2, "tag", "4") == OPENRAC_HOOK_REFUSED);
    CHECK(api.mod_setting_set(current, 2, "tag", "4") == OPENRAC_OK);
    mods::frame();
    CHECK((settings_told() == std::vector<int>{12108, 16000, 16020}));

    // test-b reads its settings at its start: the list has the value, this run the old one.
    CHECK(api.mod_setting_set(current, 1, "jump", "KeyW") == OPENRAC_OK);
    CHECK(setting_now(1, 2) == "Space");
    std::vector<mods::ListEntry> list;
    std::string error;

    CHECK(mods::parse_list(read(plugins / "plugins.json"), list, error) && list.size() == 3);
    CHECK(list[0].settings["tag"].number() == 8 && list[2].settings["tag"].number() == 4);
    CHECK(list[1].settings["jump"].string() == "KeyW" && list[1].settings["tag"].number() == 3);

    // Taken during a mod's load only.
    CHECK(api.mod_settings_lock(current, nullptr) == OPENRAC_E_TOO_LATE);
    CHECK(api.on_mod_settings(current, [](void*, int, int) {}, nullptr) == OPENRAC_E_TOO_LATE);
    mods::reset();
}

// The calls of interface 1.14 are in the table, and with no game behind them each answers "unknown"
// to a mod that loads against the real table (the test mod's "twelve" checks every one).
void the_1_14_calls_answer_unknown_without_a_game(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "twelve"}},
        {"id": "test-b", "enabled": false}]})");
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    const openrac_api& api = mods::api_for_tests();

    CHECK(api.api_minor >= 14 && api.size >= offsetof(openrac_api, card_note_read) + sizeof(void*));
    mods::reset();
}

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read it
std::vector<std::string> g_copied;

// Loads test-a with a stack of three layers and checks the two gameplay packs it reads, by index,
// for a caller that knows `name` and one from before it. Returns the stack's digest.
std::uint32_t check_the_gameplay_packs(const fs::path& plugins) {
    const fs::path stack = plugins / "stack.json";
    write(stack, R"({"format": 1, "version": "pal", "layers": [
        {"id": "packed", "name": "your packed levels", "gameplay": true, "digest": "00000002ffff"},
        {"id": "looks", "name": "HD textures", "gameplay": false},
        {"id": "walls", "name": "New walls", "gameplay": true, "version": "1.2", "digest": "abcdef01aa"}],
        "files": {}})");
    write(
        plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-a", "enabled": true}]})"
    );
    mods::Host h = host(plugins);

    h.stack = stack;
    CHECK(mods::load(h) == "test-a 1.0.0");
    const openrac_api& api = mods::api_for_tests();
    openrac_packs_info info{};

    info.size = sizeof info;
    CHECK(api.packs_info(&info) == OPENRAC_HOOK_OK && info.count == 2);
    const std::uint32_t digest = info.digest;
    openrac_pack_entry entry{};

    entry.size = sizeof entry;
    CHECK(api.packs_entry(0, &entry) == OPENRAC_HOOK_OK);
    CHECK(
        std::string(entry.id) == "packed" && std::string(entry.name) == "your packed levels"
        && entry.digest == 2
    );
    CHECK(api.packs_entry(1, &entry) == OPENRAC_HOOK_OK);
    CHECK(
        std::string(entry.id) == "walls" && std::string(entry.version) == "1.2"
        && entry.digest == 0xABCDEF01u
    );
    CHECK(api.packs_entry(2, &entry) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.packs_entry(-1, &entry) == OPENRAC_HOOK_UNKNOWN);
    // A caller from before `name` still gets the rest.
    entry = {};
    entry.size = offsetof(openrac_pack_entry, name);
    CHECK(
        api.packs_entry(1, &entry) == OPENRAC_HOOK_OK && entry.name == nullptr
        && entry.digest == 0xABCDEF01u
    );
    mods::reset();

    return digest;
}

// Checks that another stack gives another digest (`digest` is the first stack's), and a stack that
// does not parse gives no packs.
void check_another_stack_and_a_broken_one(const fs::path& plugins, std::uint32_t digest) {
    openrac_packs_info info{};

    mods::Host other = host(plugins);

    write(
        plugins / "stack2.json",
        R"({"layers": [{"id": "walls", "name": "New walls", "gameplay": true,
        "version": "1.2", "digest": "abcdef01aa"}]})"
    );
    other.stack = plugins / "stack2.json";
    CHECK(mods::load(other) == "test-a 1.0.0");
    info.size = sizeof info;
    CHECK(
        mods::api_for_tests().packs_info(&info) == OPENRAC_HOOK_OK && info.count == 1
        && info.digest != digest
    );
    mods::reset();

    write(plugins / "stack3.json", "{ not json");
    other.stack = plugins / "stack3.json";
    CHECK(mods::load(other) == "test-a 1.0.0");
    info = {};
    info.size = sizeof info;
    CHECK(mods::api_for_tests().packs_info(&info) == OPENRAC_HOOK_OK && info.count == 0);
    mods::reset();
}

// A party's check of data packs (interface 1.14): only those stack.json says change the game, the
// strings kept, one number for the same packs; a stack that is gone or broken lists none.
void a_party_reads_the_data_packs(const fs::path& plugins) {
    check_another_stack_and_a_broken_one(plugins, check_the_gameplay_packs(plugins));
}

// The clipboard and the launcher's key (interface 1.14).
void a_mod_copies_and_knows_the_key(const fs::path& plugins) {
    write(
        plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-a", "enabled": true}]})"
    );
    mods::Host h = host(plugins);

    CHECK(mods::load(h) == "test-a 1.0.0");
    CHECK(mods::api_for_tests().clipboard_set("K7M2-9QXR") == OPENRAC_HOOK_UNKNOWN);
    mods::reset();

    h.set_clipboard = [](const char* text) {
        g_copied.emplace_back(text);
        return true;
    };
    CHECK(mods::load(h) == "test-a 1.0.0");
    const openrac_api& api = mods::api_for_tests();

    CHECK(api.clipboard_set(nullptr) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.clipboard_set("K7M2-9QXR") == OPENRAC_HOOK_OK);
    CHECK(g_copied.size() == 1 && g_copied[0] == "K7M2-9QXR");

    char key[33] = {};

    // From the test's environment (CMakeLists.txt): the port's variables are read once (common/env.h).
    CHECK(
        api.identity_key(key, sizeof key) == 32
        && std::string(key) == "0123456789abcdef0123456789abcdef"
    );
    // Cut short it would be another key.
    CHECK(api.identity_key(key, 8) == 0);
    mods::reset();
}

// Loads the developer menu mod and checks its Savestates menu, its press items and their actions
// at the tick boundary.
void check_the_savestates_menu(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "developer_menu"}}]})");
    g_records.clear();
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    const auto& menus = mods::developer_menus();

    CHECK(menus.size() == 1 && menus[0].title == "Savestates");
    CHECK(menus[0].items.size() == 4);
    CHECK(menus[0].items[0].label == "Empty" && menus[0].items[0].group == "Save");
    CHECK(menus[0].items[0].shortcut == "Shift+Num0" && menus[0].items[0].action == 1);
    CHECK(menus[0].items[1].label == "Empty" && menus[0].items[1].group == "Load");
    CHECK(menus[0].items[1].shortcut == "Ctrl+Num0" && menus[0].items[1].action == 2);

    // Action retrieval and label changes are restricted to the tick-boundary callback.
    mods::frame();
    CHECK(std::find(g_records.begin(), g_records.end(), 1601) != g_records.end());
    CHECK(std::find(g_records.begin(), g_records.end(), 1701) != g_records.end());

    mods::queue_developer_menu_action(menus[0].mod, 1);
    mods::queue_developer_menu_action(menus[0].mod, 99);
    mods::tick_boundary(1);
    CHECK(std::find(g_records.begin(), g_records.end(), 9001) != g_records.end());
    CHECK(std::find(g_records.begin(), g_records.end(), 9100) != g_records.end());
    CHECK(menus[0].items[0].label == "Saved: Veldin");
    CHECK(menus[0].items[1].label == "Empty");
}

// Checks the menu's switch, choice and row looks, and what the menu's changes queue.
void check_the_switch_and_choice() {
    const auto& menus = mods::developer_menus();

    // A switch and a choice (interface 1.19): made while loading, set only then or at the tick
    // boundary, turned over and moved by the menu at once, which queues their action.
    const auto& items = menus[0].items;

    CHECK(items[0].kind == mods::MenuItemKind::Press);
    // On while loading; the mod turned it off at the last tick boundary (it does at each action).
    CHECK(items[2].kind == mods::MenuItemKind::Switch && items[2].value == 0);
    CHECK(items[3].kind == mods::MenuItemKind::Choice && items[3].value == 1);
    CHECK(items[3].values == std::vector<std::string>({"x1", "x2", "x4"}));
    // A row's look (interface 1.28): item 2 a locked row to read, its progress cut to 1; item 1
    // set and cleared again. A locked row and a row to read queue nothing.
    CHECK(items[1].info && items[1].locked && items[1].look_value == "24/40");
    CHECK(items[1].progress == 1.0f && items[1].icon == "trophy");
    CHECK(!items[0].info && !items[0].locked && items[0].look_value.empty());
    CHECK(items[0].progress < 0.0f && items[0].icon.empty());
    mods::queue_developer_menu_action(menus[0].mod, 2);
    CHECK(menus[0].actions.empty());
    CHECK(std::find(g_records.begin(), g_records.end(), 1801) != g_records.end());
    mods::set_developer_menu_value(menus[0].mod, 3, 1);
    CHECK(items[2].value == 1);
    // Values the item cannot have, and a plain item, are neither set nor queued.
    mods::set_developer_menu_value(menus[0].mod, 3, 2);
    mods::set_developer_menu_value(menus[0].mod, 4, 3);
    mods::set_developer_menu_value(menus[0].mod, 1, 1);
    CHECK(items[2].value == 1 && items[3].value == 1);
    CHECK(menus[0].actions.size() == 1);
    g_records.clear();
    mods::tick_boundary(2);
    CHECK(g_records == std::vector<int>({9003, 9100, 9201, 9300}));
    CHECK(items[2].value == 0);
    mods::set_developer_menu_value(menus[0].mod, 4, 2);
    g_records.clear();
    mods::tick_boundary(3);
    CHECK(g_records == std::vector<int>({9004, 9100, 9202, 9300}));
    CHECK(items[3].value == 2 && items[3].label == "Saved: Veldin");
}

// A mod-provided desktop menu (interface 1.10): copied strings, queued actions handled at the
// owning mod's tick boundary, labels changed there, and cleanup when mods reset.
void a_mod_provides_a_desktop_menu(const fs::path& plugins) {
    check_the_savestates_menu(plugins);
    check_the_switch_and_choice();
    mods::reset();
    CHECK(mods::developer_menus().empty());
}

// Loads the play mod with its saves in `dir`, the game saving into slot 3.
void load_the_play_mod(const fs::path& plugins, const fs::path& dir) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "play"}}]})");
    write(dir / "cards" / "SAVES" / "save0.bin", std::string("S\x01xyz"));
    mods::Host h = host(plugins);
    // The game saves into slot 3 (1.11), and the mods' folders go in mod-data.
    static openrac_game_play play = kPlay;

    play.save_slot_current = [] {
        return 3;
    };
    h.play = &play;
    h.cards = dir / "cards";
    h.mod_data = dir / "mod-data";
    g_phase = OPENRAC_GAME_PHASE_FRONT_END;
    g_loads = 1;
    g_played.clear();
    CHECK(mods::load(h) == "test-a 1.0.0");
}

// Checks the front end: no figure, save 0 read and started with, the save slot and the mod's
// folder in `dir`.
void check_play_on_the_front_end(const fs::path& dir) {
    g_records.clear();
    // The front end: no figure, save 0 read and started with, one request at a time; the slot the
    // game saves into, and the mod's folder, made.
    mods::frame();
    CHECK(
        (g_records == std::vector<int>{7001, 7101, 7211, 7210, 7305, 7400, 7404, 7404, 7503, 7601})
    );
    CHECK(fs::is_directory(dir / "mod-data" / "test-a"));
    CHECK(g_played.empty());
    mods::play_update();
    CHECK((g_played == std::vector<std::string>{"start -1 5"}));
    mods::play_update();  // nothing pending
    CHECK(g_played.size() == 1);
}

// Checks a level: a figure posed, the hero's pose, a travel, the figure gone with a new load, and a
// travel from the pause menu.
void check_play_in_a_level() {
    // A level: a figure, posed (not another's id), the hero's pose, a travel, the names.
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    g_records.clear();
    mods::frame();
    CHECK((
        g_records
        == std::vector<int>{
            7003, 7500, 7601, 7600, 7707, 7722, 7730, 7731, 7771, 7760, 7761, 7800, 7903, 7976, 7980
        }
    ));
    mods::play_update();
    CHECK(
        (g_played
         == std::vector<std::string>{
             "start -1 5", "pose 42", "held 2", "shot 15", "shot 3", "travel 4"
         })
    );
    // The level loaded again: the figure is gone.
    g_loads = 2;
    g_records.clear();
    mods::frame();
    CHECK((g_records == std::vector<int>{7003, 7601, 7731, 7601}));
    CHECK(g_played.size() == 6);
    // In the level's pause menu (1.9): a travel leaves from there too.
    g_phase = OPENRAC_GAME_PHASE_MENU;
    g_records.clear();
    mods::frame();
    CHECK((g_records == std::vector<int>{7005, 7810}));
    mods::play_update();
    CHECK(g_played.back() == "travel 3");
    mods::reset();
}

// Play (interface 1.8): the phase and level, figures only in a level and gone with it, a pose
// reaching the game, what the hero holds and his shots and a figure's (1.9), the saves on the card
// read through the game's save_info, a start and a travel kept until play_update (one at a time),
// and the levels' names.
void play_reaches_the_game(const fs::path& plugins, const fs::path& dir) {
    load_the_play_mod(plugins, dir);
    check_play_on_the_front_end(dir);
    check_play_in_a_level();
}

// Loads the world mod on the fake level, with slot 1's spawn id and copies of the level's enemies,
// and checks the game's calls into it are there only after load.
void load_the_world_mod(const fs::path& plugins, const fs::path& dir) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "world"}}]})");
    mods::Host h = host(plugins);
    static openrac_game_play play = kPlay;

    // Slot 1's record carries spawn id 1006 (moby_uid).
    play.moby_uid = [](std::int32_t slot) {
        return slot == 1 ? 1006 : -1;
    };
    // Copies of the level's enemies (1.25): slot 1 may be copied, the others are listed; a copy of
    // slot 1 goes to slot 6.
    play.moby_copy_check = [](gaddr moby) {
        return slot_at(moby) == 1 ? OPENRAC_COPY_OK : OPENRAC_COPY_LISTED;
    };
    play.moby_copy = [](gaddr moby, int index) -> std::int32_t {
        g_played.push_back(
            "moby_copy " + std::to_string(slot_at(moby)) + " " + std::to_string(index)
        );
        return 6;
    };
    h.play = &play;
    h.cards = dir / "cards";
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    g_loads = 1;
    g_played.clear();
    reset_world();
    // Nothing asks the mods before they load.
    CHECK(openrac_game_moby_update == nullptr && openrac_game_moby_hit == nullptr);
    CHECK(mods::load(h) == "test-a 1.0.0");
    CHECK(openrac_game_moby_update != nullptr && openrac_game_moby_hit != nullptr);
}

// What the world mod reports in its first tick on the fake level, in order (a record each).
constexpr std::array<int, 54> kWorldTickRecords = {
    // The list: 3 mobys, keys 1, 2 (0 and 1 +1) and none, flags placed+updates / updates;
    // a list of 2 still counts 3; the slot of key 1; no slot for key 7; slot 1's spawn
    // id, none for slot 5.
    8000 + 3,
    8011,
    8025,
    8012,
    8025,
    8010,
    8021,
    8033,
    8041,
    8050,
    8057,
    // Drive slot 0 on and off, slot 1 on; a dead slot refused; slot 1 shown driven.
    8060,
    8060,
    8060,
    8071,
    8082,
    // A pose, a pose of a dead slot; a kill, a kill of a dead slot; a spawn in slot 3
    // (driven: the list ends with it driven, 3 live after the kill).
    8100,
    8111,
    8120,
    8131,
    8143,
    8163,
    8172,
    // Copies: slot 1 allowed, slot 0 listed; slot 1's copy in slot 6, none of dead slot 7.
    8150,
    8159,
    8256,
    8259,
    // The hero's slot; no figure 0; eyes (the count clamped to 8 in the game); bolts +5.
    8189,
    8190,
    8200,
    8210,
    8220,
    8305,
    // The world kept running under the game's menus; a skip asked for; no scene playing
    // (its frame left 0), scene 3 started and playing at frame 42, a request dropped.
    8320,
    8330,
    8340,
    8350,
    8360,
    8373,
    8381,
    8390,
    // A moby hidden, a dead one refused; slot 2's deletion (by slot 4, a mod's), none of
    // slot 1; the camera.
    8600,
    8611,
    8620,
    8634,
    8641,
    8651,
    8660,
    8677,
    // A stand-in outside the gate; a hit posted, a hit to a dead slot; the gate and the
    // watcher after load.
    8401,
    8500,
    8501,
    8903,
    8913,
};

// Checks the world mod's first tick: what it read and did, as records, and what the game was asked.
void check_the_world_tick() {
    g_records.clear();
    mods::frame();
    CHECK((g_records == std::vector<int>(kWorldTickRecords.begin(), kWorldTickRecords.end())));
    CHECK(
        (g_played
         == std::vector<std::string>{
             "moby_pose 1 4 2",
             "moby_kill 2",
             "moby_spawn 77",
             "moby_pose 3 4 2",
             "moby_copy 1 2",
             "eyes 2",
             "eyes 8",
             "eyes 0",
             "keep 1",
             "scene_start 3",
             "scene_start -1",
             "moby_hide 1 1",
             "post_hit 1 0 4 3",
         })
    );
}

// Checks the game's gate on a moby's update, and the hit watcher deciding the take-back.
void check_the_game_gate() {
    // The game's gate: a driven moby (slot 1, 3) is skipped without asking the mod; others ask it,
    // which has the hero stand in before the update (not after) and skips slot 2.
    g_records.clear();
    g_played.clear();
    CHECK(openrac_game_moby_update(1, OPENRAC_MOBY_BEFORE) == 1);
    CHECK(openrac_game_moby_update(1, OPENRAC_MOBY_AFTER) == 0);
    CHECK(openrac_game_moby_update(3, OPENRAC_MOBY_BEFORE) == 1);
    CHECK(g_records.empty() && g_played.empty());
    CHECK(openrac_game_moby_update(0, OPENRAC_MOBY_BEFORE) == 0);
    CHECK(openrac_game_moby_update(0, OPENRAC_MOBY_AFTER) == 0);
    CHECK(openrac_game_moby_update(2, OPENRAC_MOBY_BEFORE) == 1);
    CHECK((g_records == std::vector<int>{8700, 8710, 8720, 8702, 8710}));
    CHECK((g_played == std::vector<std::string>{"stand_in 1 3 0", "stand_in 1 3 0"}));
    // The game's hit: the watcher is told and decides (more than 5 damage: taken back).
    const float at[3] = {0, 0, 0};

    g_records.clear();
    CHECK(openrac_game_moby_hit(1, -1, 4, 3.0f, at, at) == 0);
    CHECK(openrac_game_moby_hit(1, 0, 4, 9.0f, at, at) == 1);
    CHECK((g_records == std::vector<int>{8810, 8811}));
}

// Checks that a new load of the level drops the drives, and that the mod's skip is pressed.
void check_a_new_load_drops_the_drives() {
    // The level loaded again: the drives are gone with it (and the fake level is whole again).
    g_loads = 2;
    reset_world();
    g_records.clear();
    mods::frame();
    CHECK((g_records == std::vector<int>{8603, 8610}));
    CHECK(openrac_game_moby_update(1, OPENRAC_MOBY_BEFORE) == 0);
    // The skip the mod asked for is pressed over the next pad reads, then no more; reset forgets it,
    // and the mod's line over the picture.
    CHECK(mods::play_skipping() && mods::play_skipping());
}

// Checks the world the disc belongs to and the level's sim digest, through `api`.
void check_the_world_family(const openrac_api& api) {
    // The world the disc belongs to, and what a level's games must agree on.
    char family[32] = {};

    CHECK(api.world_family(family, sizeof family) == 12 && std::string(family) == "test-world-1");
    CHECK(api.world_family(family, 12) == 0);
    std::uint32_t digest = 0;

    CHECK(api.sim_digest(4, &digest) == OPENRAC_HOOK_OK && digest == 0xABCDu);
    CHECK(api.sim_digest(5, &digest) == OPENRAC_HOOK_UNKNOWN);
}

// Checks that the hero is placed and brought back only at a place a game could use, for `mod`.
void check_the_hero_place(const openrac_api& api, openrac_mod* mod) {
    // The hero placed: passed on, a refusal said, and a place no game could use not asked.
    const float place[3] = {3.0f, 4.0f, 5.0f};
    const float far_away[3] = {200.0f, 0.0f, 0.0f};
    const float nowhere[3] = {NAN, 0.0f, 0.0f};

    CHECK(api.hero_place(mod, place, 1.5f, OPENRAC_PLACE_BESIDE) == OPENRAC_HOOK_OK);
    CHECK(g_placed[0] == 3.0f && g_placed[1] == 1.5f && g_placed[2] == OPENRAC_PLACE_BESIDE);
    CHECK(api.hero_place(mod, far_away, 0.0f, 0) == OPENRAC_HOOK_UNKNOWN);
    g_placed = {};
    CHECK(api.hero_place(mod, nowhere, 0.0f, 0) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.hero_place(mod, place, INFINITY, 0) == OPENRAC_HOOK_UNKNOWN);
    CHECK(g_placed[0] == 0.0f);
    // The hero brought back: passed on, a place no game could use not asked, a refusal said.
    CHECK(api.hero_revive(mod, nullptr, 0) == OPENRAC_HOOK_OK && g_revived[0] == -1.0f);
    CHECK(api.hero_revive(mod, place, OPENRAC_REVIVE_RESPAWN) == OPENRAC_HOOK_OK);
    CHECK(g_revived[0] == 3.0f && g_revived[1] == OPENRAC_REVIVE_RESPAWN);
    g_revived = {};
    CHECK(api.hero_revive(mod, nowhere, 0) == OPENRAC_HOOK_UNKNOWN && g_revived[0] == 0.0f);
    CHECK(api.hero_revive(mod, nullptr, OPENRAC_REVIVE_HOLD + 8u) == OPENRAC_HOOK_UNKNOWN);
}

// Checks that a dig asked outside a load comes too late, and each moby's mission in the list.
void check_a_late_dig_and_the_missions(const openrac_api& api, openrac_mod* mod) {
    // A mod's call to a dig outside its load comes too late.
    CHECK(
        api.on_metal_detect(
            mod, [](void*, int, int) { return 1; }, nullptr
        )
        == OPENRAC_HOOK_TOO_LATE
    );
    // A moby's mission beside what moby_list says.
    std::vector<openrac_moby2> mobys(8);
    const int listed = api.moby_list2(mobys.data(), 8);

    // Each moby listed, at most the eight there is room for.
    for (int i = 0; i < std::min(listed, 8); ++i) {
        CHECK(mobys[static_cast<std::size_t>(i)].size == sizeof(openrac_moby2));
        CHECK(
            mobys[static_cast<std::size_t>(i)].mission
            == (mobys[static_cast<std::size_t>(i)].slot == 7 ? 3 : -1)
        );
    }
}

// Checks the camera scripts: heard once a tick, a view only with one running, and a script shown
// only by the mod that asked.
void check_the_camera_scripts(const openrac_api& api, openrac_mod* mod) {
    // Camera scripts: heard once a tick, one a mod and only at load; a view only with one
    // running; a script shown only by the mod that asked, and no bad number passed on.
    const auto heard = [](void*, int id, int started) {
        g_script_heard.emplace_back(id, started);
    };
    CHECK(api.on_camera_script(mod, heard, nullptr) == OPENRAC_HOOK_TOO_LATE);
    mods::play_loading(reinterpret_cast<const openrac_mod*>(mod));
    CHECK(api.on_camera_script(mod, heard, nullptr) == OPENRAC_HOOK_OK);
    CHECK(api.on_camera_script(mod, heard, nullptr) == OPENRAC_HOOK_TAKEN);
    mods::play_loading(nullptr);
    g_script_events = 2;
    mods::play_update();
    CHECK((g_script_heard == std::vector<std::pair<int, int>>{{737, 1}, {737, 0}}));
    float eye[3];
    float turned[3];
    float moby[3];
    int standing = 0;

    CHECK(api.camera_script_view(eye, turned, moby, &standing) == OPENRAC_HOOK_UNKNOWN);
    g_script_on = 1;
    CHECK(api.camera_script_view(eye, turned, moby, &standing) == OPENRAC_HOOK_OK);
    CHECK(eye[0] == 2.0f && moby[0] == 2.0f && standing == 1);
    const float seen[3] = {7.0f, 0.0f, 0.0f};
    const float none[3] = {NAN, 0.0f, 0.0f};

    CHECK(api.camera_script_show(mod, seen, seen) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.camera_script_play(mod, -3) == OPENRAC_HOOK_UNKNOWN && g_script_asked == -9);
    CHECK(api.camera_script_play(mod, 0) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.camera_script_play(mod, 737) == OPENRAC_HOOK_OK && g_script_asked == 737);
    CHECK(api.camera_script_show(mod, none, seen) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.camera_script_show(mod, seen, seen) == OPENRAC_HOOK_OK && g_script_shown == 7.0f);
    CHECK(api.camera_script_play(mod, OPENRAC_CAMERA_SCRIPT_CUT) == OPENRAC_HOOK_OK);
    CHECK(g_script_asked == OPENRAC_GAME_CAMERA_END_CUT);
    CHECK(api.camera_script_show(mod, seen, seen) == OPENRAC_HOOK_UNKNOWN);
}

// Checks the level's line of sight, through `api`.
void check_the_level_line(const openrac_api& api) {
    const float seen[3] = {7.0f, 0.0f, 0.0f};
    const float line_at[3] = {0.0f, 0.0f, 0.0f};
    const float line_out[3] = {0.0f, 1.0f, 0.0f};
    int blocked = 0;

    CHECK(api.level_line(line_at, seen, &blocked) == OPENRAC_HOOK_OK && blocked == 1);
    CHECK(api.level_line(seen, line_at, &blocked) == OPENRAC_HOOK_OK && blocked == 0);
    CHECK(api.level_line(line_out, seen, &blocked) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.level_line(line_at, seen, nullptr) == OPENRAC_HOOK_UNKNOWN);
}

// Checks that a mod's skip is pressed only while the scene it was asked in plays.
void check_a_skip_in_its_scene(const openrac_api& api, openrac_mod* mod) {
    g_phase = OPENRAC_GAME_PHASE_SCENE;
    g_scene = 3;
    CHECK(api.play_skip(mod) == OPENRAC_HOOK_OK);
    CHECK(mods::play_skipping());
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    g_scene = -1;
    CHECK(!mods::play_skipping());
    g_phase = OPENRAC_GAME_PHASE_SCENE;
    g_scene = 4;
    CHECK(!mods::play_skipping());
    CHECK(api.play_skip(mod) == OPENRAC_HOOK_OK);
    g_scene = 5;
    CHECK(!mods::play_skipping());
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    g_scene = -1;
}

// Checks the play calls a mod gets from the port's play table, on the test's game.
void check_the_play_api(const fs::path& dir) {
    openrac_api api{};
    int owner = 0;

    mods::fill_play_api(api, &kPlay, dir / "cards");
    auto* mod = reinterpret_cast<openrac_mod*>(&owner);

    check_the_world_family(api);
    check_the_hero_place(api, mod);
    check_a_late_dig_and_the_missions(api, mod);
    check_the_camera_scripts(api, mod);
    check_the_level_line(api);
    // Only while what it was asked in plays: out of a scene, or the next one, is pressed nothing.
    check_a_skip_in_its_scene(api, mod);
}

// Checks a mod's cards: shown, updated in place (the overlay takes the latest), refused when it
// cannot be read, and taken away. `card_mod` outlives the call, until the mods reset.
void check_a_mods_cards(openrac_mod& card_mod) {
    using mods::detail::api_play_card;
    openrac_card card{};

    card.size = sizeof card;
    card.title = "Turbo Ratchet";
    card.text = "Ratchet runs half again as fast";
    card.icon = OPENRAC_CARD_BOLT;
    card.progress = 0.5f;
    CHECK(api_play_card(&card_mod, "event", &card) == OPENRAC_OK);
    card.progress = 0.25f;
    CHECK(api_play_card(&card_mod, "event", &card) == OPENRAC_OK);
    CHECK(mods::mod_cards_pending());
    std::vector<mods::ModCard> cards = mods::take_mod_cards();

    CHECK(
        cards.size() == 1 && cards[0].id == "mod.chaos.event" && cards[0].title == "Turbo Ratchet"
        && cards[0].text == "Ratchet runs half again as fast" && cards[0].icon == OPENRAC_CARD_BOLT
        && cards[0].seconds == 0.0 && cards[0].progress == 0.25f
    );
    CHECK(!mods::mod_cards_pending());
    // No key, an icon this port lacks, a card of a size it cannot read.
    CHECK(api_play_card(&card_mod, "", &card) == OPENRAC_E_UNKNOWN);
    card.icon = OPENRAC_CARD_BOLT + 1;
    CHECK(api_play_card(&card_mod, "event", &card) == OPENRAC_E_UNKNOWN);
    card.icon = OPENRAC_CARD_DONE;
    card.size = 8;
    CHECK(api_play_card(&card_mod, "event", &card) == OPENRAC_E_UNKNOWN);
    CHECK(!mods::mod_cards_pending());
    // Taken away; one not up changes nothing.
    CHECK(api_play_card(&card_mod, "event", nullptr) == OPENRAC_OK);
    CHECK(api_play_card(&card_mod, "other", nullptr) == OPENRAC_OK);
    cards = mods::take_mod_cards();
    CHECK(cards.size() == 1 && cards[0].id == "mod.chaos.event" && cards[0].title.empty());
    // A timed card, up when the mods reset.
    card.size = sizeof card;
    card.title = "Back to normal";
    card.text = nullptr;
    card.seconds = 4.0f;
    card.progress = -1.0f;
    CHECK(api_play_card(&card_mod, "event", &card) == OPENRAC_OK);
    cards = mods::take_mod_cards();
    CHECK(cards.size() == 1 && cards[0].text.empty() && cards[0].seconds == 4.0);
}

// The world (interface 1.9) on the test's fake level: the list and its flags, slots by key, drives
// (refused for a dead slot, shown in the list, gone with the level), poses, kills, a spawn, the
// hero's slot, eyes, bolts and a hit posted; the game's calls into the gate (a driven moby's update
// is skipped without asking the mod, the mod's skip honoured, a stand-in accepted only before an
// update) and the hit watcher (its answer decides the take-back); the gate and the watcher only
// during load; and mods::reset clearing the game's pointers.
void the_world_reaches_the_game(const fs::path& plugins, const fs::path& dir) {
    load_the_world_mod(plugins, dir);
    check_the_world_tick();
    check_the_game_gate();
    check_a_new_load_drops_the_drives();
    check_the_play_api(dir);
    CHECK(mods::play_notice() == "Waiting for the other players to arrive");
    openrac_mod card_mod;

    card_mod.id = "chaos";
    check_a_mods_cards(card_mod);
    g_played.clear();
    mods::reset();
    CHECK(!mods::play_skipping());
    CHECK(mods::play_notice().empty());
    // Reset takes the mods' cards away.
    {
        const std::vector<mods::ModCard> cards = mods::take_mod_cards();
        CHECK(cards.size() == 1 && cards[0].id == "mod.chaos.event" && cards[0].title.empty());
    }
    CHECK(openrac_game_moby_update == nullptr && openrac_game_moby_hit == nullptr);
    // Reset lets the world stop under menus again, and drops a scene still to start.
    CHECK((g_played == std::vector<std::string>{"scene_start -1", "keep 0"}));
}

// Loads the game UI mod and checks its main-menu item and its pause menu's Options items.
void check_the_ui_items(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "game_ui"}}]})");
    g_records.clear();
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    CHECK(mods::ui_page_count() == 3 && mods::ui_main_item_count() == 1);
    const mods::UiMainItem* item = mods::ui_main_item(0);

    CHECK(
        item != nullptr && item->after == OPENRAC_UI_LOAD_GAME && item->label == "Multiplayer"
        && item->page == 0
    );
    CHECK(mods::ui_main_item(1) == nullptr && mods::ui_page(3) == nullptr);
    // The pause menu's Options items (interface 1.9), in the order added.
    CHECK(mods::ui_pause_item_count() == 2);
    CHECK(
        mods::ui_pause_item(0) != nullptr && mods::ui_pause_item(0)->label == "Multiplayer"
        && mods::ui_pause_item(0)->page == 0
    );
    CHECK(
        mods::ui_pause_item(1) != nullptr && mods::ui_pause_item(1)->label == "Party"
        && mods::ui_pause_item(1)->page == 1
    );
    CHECK(mods::ui_pause_item(2) == nullptr && mods::ui_pause_item(-1) == nullptr);
    // The Specials items (interface 1.43), as many as there is room for, the first of a list page,
    // which kept all twenty items of its content where another page kept OPENRAC_UI_ITEMS_MAX (and
    // then its own four again).
    CHECK(mods::ui_specials_item_count() == OPENRAC_UI_SPECIALS_ITEMS_MAX);
    CHECK(
        mods::ui_specials_item(0) != nullptr && mods::ui_specials_item(0)->label == "Found items"
        && mods::ui_specials_item(0)->page == 2
    );
    CHECK(mods::ui_specials_item(1) != nullptr && mods::ui_specials_item(1)->label == "Second");
    CHECK(mods::ui_specials_item(OPENRAC_UI_SPECIALS_ITEMS_MAX) == nullptr);
    CHECK(mods::ui_page(2)->flags == OPENRAC_UI_LIST && mods::ui_page(2)->items.size() == 20);
}

// Checks the mod's home page as it set it, and the cursor kept off a text line and a disabled item.
void check_the_home_page() {
    const mods::UiPage* home = mods::ui_page(0);

    CHECK(home != nullptr && home->title == "Multiplayer" && home->items.size() == 4);
    CHECK(
        home->items[2].kind == OPENRAC_UI_CHOICE && home->items[2].choices.size() == 3
        && home->items[2].choice == 2
    );
    CHECK(home->items[3].kind == OPENRAC_UI_TEXT);
    CHECK(home->footer.size() == 1 && home->footer[0] == "Connected");
    CHECK(mods::ui_page(1)->flags == OPENRAC_UI_OWN_BACK);
    // The cursor skips the line of text, down then up.
    mods::ui_set_cursor(0, 1);
    CHECK(home->cursor == 2);
    mods::ui_set_cursor(0, 3);
    CHECK(home->cursor == 2);
    // Nor on a disabled item.
    mods::UiItem disabled = home->items[0];

    CHECK(mods::takes_cursor(disabled));
    disabled.flags |= OPENRAC_UI_DISABLED;
    CHECK(!mods::takes_cursor(disabled));
    mods::ui_set_choice(0, 2, 0);
    CHECK(home->items[2].choice == 0);
}

// Checks when a mod's ui_open is kept for the front end: only from its page on the screen, or from
// the title's main menu for its main-menu item's page.
void check_the_ui_open_requests() {
    // Cross on Find match: with no page on the screen the mod's ui_open is refused, with its page
    // on the screen it is kept for the front end.
    openrac_ui_event e{};

    e.kind = OPENRAC_UI_CHOOSE;
    e.item = 0;
    mods::ui_send(0, e);
    CHECK(std::find(g_records.begin(), g_records.end(), 5900 + 1) != g_records.end());
    CHECK(!mods::take_ui_requests().open);
    // From the title's main menu (no page of the mod's on the screen), interface 1.9: its main-menu
    // item's page opens, not another of its pages; with the main menu gone, neither.
    mods::ui_set_main_menu(true);
    g_records.clear();
    mods::ui_send(0, e);
    CHECK(std::find(g_records.begin(), g_records.end(), 5900 + 1) != g_records.end());
    CHECK(!mods::take_ui_requests().open);
    openrac_ui_event own = e;

    own.item = 1;
    mods::ui_send(0, own);
    CHECK(std::find(g_records.begin(), g_records.end(), 5800) != g_records.end());
    const mods::UiRequests main = mods::take_ui_requests();

    CHECK(main.open && main.page == 0);
    mods::ui_set_main_menu(false);
    g_records.clear();
    mods::ui_send(0, own);
    CHECK(std::find(g_records.begin(), g_records.end(), 5800 + 1) != g_records.end());
    CHECK(!mods::take_ui_requests().open);
    mods::ui_set_shown(0, false);
    mods::ui_send(0, e);
    CHECK(std::find(g_records.begin(), g_records.end(), 5000 + 20 + 1) != g_records.end());
    const mods::UiRequests r = mods::take_ui_requests();

    CHECK(r.open && r.page == 1);
}

// Checks that the second page's question and sound are kept, a second question refused while one is
// open, and the answer reaching the mod.
void check_the_page_question() {
    openrac_ui_event e{};

    // The second page shows: its question and sound are kept; a second question is refused while
    // one is open.
    mods::ui_set_shown(1, false);
    e.kind = OPENRAC_UI_SHOW;
    e.item = -1;
    mods::ui_send(1, e);
    const mods::UiRequests r = mods::take_ui_requests();

    CHECK(r.confirm && r.confirm_page == 1 && r.question == "Leave the party?" && r.tag == 7);
    CHECK(r.sounds.size() == 1 && r.sounds[0] == OPENRAC_UI_SOUND_SELECT);
    mods::ui_set_shown(1, true);
    mods::ui_send(1, e);
    CHECK(!mods::take_ui_requests().confirm);
    e.kind = OPENRAC_UI_ANSWER;
    e.value = 1;
    e.tag = 7;
    mods::ui_send(1, e);
    CHECK(std::find(g_records.begin(), g_records.end(), 6000 + 10 + 7) != g_records.end());
}

// The pages of the game's own menus (interface 1.7): the pages and the main-menu item listed, a
// page's content kept as the mod set it (a choice without choices a line of text), the cursor kept
// off a line, the events reaching the mod, what it asks for kept for the front end only while one
// of its pages is on the screen, refusals after load; reset takes them back.
void game_ui_pages_reach_the_front_end(const fs::path& plugins) {
    check_the_ui_items(plugins);
    check_the_home_page();
    check_the_ui_open_requests();
    check_the_page_question();
    // After load: a page and an item refused.
    mods::frame();
    CHECK(std::find(g_records.begin(), g_records.end(), 1400 + 3) != g_records.end());
    CHECK(std::find(g_records.begin(), g_records.end(), 1500 + 3) != g_records.end());
    CHECK(std::find(g_records.begin(), g_records.end(), 1600 + 3) != g_records.end());
    CHECK(std::find(g_records.begin(), g_records.end(), 1700 + 3) != g_records.end());
    // The answer event the page question ended on, sent to a page that is not there.
    openrac_ui_event e{};

    e.kind = OPENRAC_UI_ANSWER;
    e.item = -1;
    e.value = 1;
    e.tag = 7;
    mods::ui_send(7, e);  // no such page: nothing
    mods::reset();
    CHECK(mods::ui_page_count() == 0 && mods::ui_main_item_count() == 0);
    CHECK(mods::ui_pause_item_count() == 0 && mods::ui_specials_item_count() == 0);
}

// RAC2 has no game hook catalogue or script binding yet, but a native mod that only uses
// common callbacks still loads. A native mod that tries to take a game hook is refused cleanly.
void rac2_callback_only_native_mod(const fs::path& plugins) {
    install_for_games(plugins, "a", OPENRAC_TEST_MOD_A, R"({"rac2": ["ntsc"]})", "[]");
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true,
         "settings": {"tag": 4, "behaviour": "callback_only"}}]})");
    g_records.clear();
    CHECK(mods::load(rac2_host(plugins)) == "test-a 1.0.0");
    CHECK(status_of(plugins, "test-a").first == "loaded");
    CHECK(g_pad_hook != nullptr);
    unsigned char report[18] = {10};

    g_pad_hook(0, report, 18);
    CHECK(report[0] == 14);
    mods::tick_boundary(7);
    CHECK(std::find(g_records.begin(), g_records.end(), 3007) != g_records.end());
    mods::reset();

    install_for_games(plugins, "a", OPENRAC_TEST_MOD_A, R"({"rac2": ["ntsc"]})", R"(["Test_Add"])");
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"tag": 1}}]})");
    CHECK(mods::load(rac2_host(plugins)) == "none (1 not loaded: plugins/status.json)");
    const auto [state, reason] = status_of(plugins, "test-a");
    CHECK(state == "failed");
    CHECK(reason.find("no hook point Test_Add") != std::string::npos);
    mods::reset();

    // Restore the ordinary test target for the remaining cases in this executable.
    install(plugins, "a", OPENRAC_TEST_MOD_A);
}

// The tick boundary and the snapshot calls (interface 1.6): the boundary taken during load only,
// its callback run by mods::tick_boundary with the tick, the snapshot calls refused for a game
// without a snapshot (the test's) and outside the boundary; reset takes the callback back.
void the_tick_boundary_reaches_the_mod(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "savestate"}}]})");
    g_records.clear();
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    mods::tick_boundary(7);
    CHECK((g_records == std::vector<int>{3007, 3100, 3201, 3301}));
    g_records.clear();
    mods::frame();
    CHECK(std::find(g_records.begin(), g_records.end(), 1200 + 3) != g_records.end());
    CHECK(std::find(g_records.begin(), g_records.end(), 1300 + 1) != g_records.end());
    mods::reset();
    g_records.clear();
    mods::tick_boundary(8);
    CHECK(g_records.empty());
}

// A mod built for 1.5, before the snapshot calls (OPENRAC_MOD_TARGET_MINOR 5, its manifest's "api"),
// loads on this port of 1.6 and runs as before.
void a_mod_for_1_5_still_loads(const fs::path& plugins) {
    install(plugins, "old", OPENRAC_TEST_MOD_OLD, "1.5");
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-old", "enabled": true, "settings": {"tag": 3}}]})");
    CHECK(mods::load(host(plugins)) == "test-old 1.0.0");
    CHECK(status_of(plugins, "test-old").first == "loaded");
    CHECK(add(0) == 13);  // (0 + 1) * 10 + 3
    mods::reset();
}

// A library another user of the computer could swap is not loaded (POSIX desktops); one of this
// user's own that all may write in (Steam may start the launcher with umask 0) is closed and loads.
void a_library_others_can_change_is_refused(const fs::path& plugins) {
#if !defined(_WIN32) && !defined(__ANDROID__)
    install(plugins, "a", OPENRAC_TEST_MOD_A);
    write(
        plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-a", "enabled": true}]})"
    );
    const fs::path lib = plugins / "test-a" / "lib" / library_name();
    const fs::path folder = plugins / "test-a" / "lib";

    fs::permissions(lib, fs::perms::others_write, fs::perm_options::add);
    fs::permissions(folder, fs::perms::others_all, fs::perm_options::add);
    mods::load(host(plugins));
    CHECK(status_of(plugins, "test-a").first == "loaded");
    CHECK((fs::status(lib).permissions() & fs::perms::others_write) == fs::perms::none);
    CHECK((fs::status(folder).permissions() & fs::perms::others_write) == fs::perms::none);
    mods::reset();

    // Another user's library or folder is refused.
    if (geteuid() == 0) {
        CHECK(chown(lib.c_str(), 4321, 4321) == 0);
        mods::load(host(plugins));
        auto [state, reason] = status_of(plugins, "test-a");
        CHECK(state == "failed");
        CHECK(reason.find("another user") != std::string::npos);
        mods::reset();
        CHECK(chown(lib.c_str(), 0, 0) == 0);
        CHECK(chown(folder.c_str(), 4321, 4321) == 0);
        mods::load(host(plugins));
        std::tie(state, reason) = status_of(plugins, "test-a");
        CHECK(state == "failed");
        CHECK(reason.find("its folder") != std::string::npos);
        mods::reset();
        CHECK(chown(folder.c_str(), 0, 0) == 0);
        // A link is followed: the file it leads to is the one checked.
        const fs::path elsewhere = plugins / "elsewhere";

        fs::create_directories(elsewhere);
        fs::rename(lib, elsewhere / library_name());
        fs::create_symlink(elsewhere / library_name(), lib);
        CHECK(chown(elsewhere.c_str(), 4321, 4321) == 0);
        mods::load(host(plugins));
        std::tie(state, reason) = status_of(plugins, "test-a");
        CHECK(state == "failed");
        CHECK(reason.find("elsewhere") != std::string::npos);
        mods::reset();
        fs::remove(lib);
        fs::rename(elsewhere / library_name(), lib);
    }
#else
    (void)plugins;
#endif
}

// Checks that one mod gets the views and the Vulkan setup, handed to the host and taken back at
// reset.
void views_reach_the_host(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "views"}},
        {"id": "test-b", "enabled": true, "settings": {"behaviour": "views"}}]})");
    mods::Host h = host(plugins);

    g_views_given = 0;
    g_records.clear();
    h.set_views = [](const openrac_view_source* source) {
        g_views = source;
        ++g_views_given;
    };
    h.set_vulkan_setup = [](const openrac_vulkan_setup* setup) {
        g_vulkan = setup;
    };
    CHECK(mods::load(h) == "test-a 1.0.0 (1 not loaded: plugins/status.json)");
    CHECK(status_of(plugins, "test-b").second == "its load returned 6");  // the views were a's
    CHECK(g_views_given == 1 && g_views != nullptr && g_vulkan != nullptr);
    CHECK(
        g_views->size == sizeof(openrac_view_source)
        && g_vulkan->size == sizeof(openrac_vulkan_setup)
    );
    CHECK(g_vulkan->create_instance != nullptr && g_vulkan->physical_device == nullptr);

    // A frame as the frontend draws it: begin, then end once it is submitted, then the closing.
    openrac_view views[OPENRAC_VIEW_MAX] = {};

    CHECK(g_views->begin(g_views->user, views, OPENRAC_VIEW_MAX) == 1);
    CHECK(mods::vulkan_needs_game_thread());
    CHECK(views[0].width == 64 && views[0].height == 48 && views[0].kind == OPENRAC_VIEW_FULL);
    g_views->end(g_views->user, views, 1);
    g_views->closing(g_views->user);
    CHECK((g_records == std::vector<int>{2001, 4000}));
    mods::reset();
    CHECK(g_views == nullptr && g_vulkan == nullptr);

    // Without "vulkan_device" the mods load after the window, as always; with it, before.
    CHECK(!mods::vulkan_startup(plugins / "plugins.json", false).creates_device);
    install(plugins, "a", OPENRAC_TEST_MOD_A, "1.19", R"( "vulkan_device": true,)");
    CHECK(mods::vulkan_startup(plugins / "plugins.json", false).creates_device);
    CHECK(!mods::vulkan_startup(plugins / "plugins.json", true).creates_device);
    CHECK(!mods::vulkan_startup(plugins / "nowhere.json", false).creates_device);
    install(plugins, "a", OPENRAC_TEST_MOD_A);
}

// Checks that a mod gets the native Vulkan handles only when its manifest declares it.
void native_vulkan_access_requires_a_declaration(const fs::path& plugins) {
    const auto list = plugins / "plugins.json";
    write(list, R"({"format": 1, "mods": [{"id": "test-current", "enabled": true,
        "settings": {"behaviour": "native_handles"}}]})");
    auto h = host(plugins);

    h.graphics = []() -> const openrac_graphics* {
        static openrac_graphics graphics{};
        graphics.size = sizeof(openrac_graphics);
        graphics.backend = OPENRAC_GRAPHICS_VULKAN;
        graphics.vk_device = &graphics;
        graphics.vk_queue = &graphics;
        graphics.vk_queue_index = 1;
        return &graphics;
    };

    // The same mod without, then with, the declaration.
    for (const bool declared : {false, true}) {
        install(
            plugins,
            "current",
            OPENRAC_TEST_MOD_CURRENT,
            // The interface it is built for: this header's.
            std::format("{}.{}", OPENRAC_MOD_API_MAJOR, OPENRAC_MOD_API_MINOR),
            declared ? R"("vulkan_queue": true,)" : ""
        );
        const auto startup = mods::vulkan_startup(list, false);

        CHECK(!startup.creates_device);
        CHECK(startup.uses_queue == declared);
        CHECK(!mods::vulkan_startup(list, true).uses_queue);
        g_records.clear();
        CHECK(mods::load(h) == "test-current 1.0.0");
        CHECK(mods::vulkan_needs_game_thread() == declared);
        CHECK(g_records == std::vector<int>{declared ? 14001 : 14000});
        mods::reset();
        CHECK(!mods::vulkan_needs_game_thread());
    }
}

}  // namespace

// A hook point renamed after a mod was written (docs/port/MODS.md, section 4): the decompilation now
// calls the function Test_Add_Renamed, and the game's binding keeps Test_Add as an alias of its
// permanent id, test.add. The mod still asks for Test_Add, and binds; status.json names the id.
void an_old_name_still_binds(const fs::path& plugins) {
    static const mods::HookPoint renamed[] = {
        {"Test_Add_Renamed",
         "func_00100000",
         "i32(i32)",
         &g_slot_add,
         reinterpret_cast<void*>(add_game)},
    };
    static const openrac_script_alias aliases[] = {
        {"Test_Add", "test.add"},
        {"Test_Add_Renamed", "test.add"},
        {"func_00100000", "test.add"},
    };
    static const char* const discs[] = {"one"};
    static const openrac_script_binding binding =
        {"test", 1, discs, 0, nullptr, 0, nullptr, nullptr, 3, aliases};
    CHECK(std::string(openrac_script_hook_id(&binding, "Test_Add")) == "test.add");
    CHECK(std::string(openrac_script_hook_id(&binding, "func_00100000")) == "test.add");
    CHECK(std::string(openrac_script_hook_id(&binding, "test.add")) == "test.add");
    CHECK(std::string(openrac_script_hook_id(&binding, "Unknown")) == "Unknown");
    CHECK(std::string(openrac_script_hook_id(nullptr, "Test_Add")) == "Test_Add");
    write(
        plugins / "plugins.json",
        R"({"format": 1, "mods": [{"id": "test-a", "enabled": true, "settings": {"tag": 5}}]})"
    );
    mods::Host h = host(plugins);

    h.hooks = renamed;
    h.scripts = &binding;
    CHECK(mods::load(h) == "test-a 1.0.0");
    CHECK(add(0) == 15);
    CHECK(status_of(plugins, "test-a").first == "loaded");
    const std::string status = read(plugins / "status.json");

    CHECK(status.find("\"hooks\": [\"test.add\"]") != std::string::npos);
    CHECK(status.find("\"hook_points\": [\"test.add\"]") != std::string::npos);
    mods::reset();
}

// Drawing over the game (interface 1.14): the mod's callback only with a level in play, through
// what the port hands it, and none from a mod taken back. A mod's link: a code's, nothing else.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read them
std::vector<std::string> g_opened;
float g_overlay_rect[4];

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns whether a mod asked to draw over the frame in the phase read at the tick's capture.
bool overlay_wanted_now() {
    return mods::overlay_wanted(mods::overlay_phase());
}

// Returns the overlay the port hands the mods in a level: a projection ten times the world's x and
// y, rectangles recorded in g_overlay_rect, and text half as wide as it is high.
openrac_overlay test_overlay() {
    openrac_overlay overlay{};

    overlay.size = sizeof overlay;
    overlay.phase = OPENRAC_OVERLAY_PLAYING;
    overlay.project = [](void*, const float world[3], float* x, float* y) {
        *x = world[0] * 10.0f;
        *y = world[1] * 10.0f;
        return 1;
    };
    overlay.rect = [](void*, float x, float y, float w, float h, std::uint32_t) {
        g_overlay_rect[0] = x;
        g_overlay_rect[1] = y;
        g_overlay_rect[2] = w;
        g_overlay_rect[3] = h;
    };
    overlay.text_width = [](void*, float height, const char*) {
        return height / 2.0f;
    };

    return overlay;
}

// Checks that the hud mod draws over a level only, never under the HUD nor in a menu, and is gone
// with the mods. `h` is the host it is loaded with.
void check_the_level_overlay(const fs::path& plugins, const mods::Host& h) {
    write(
        plugins / "plugins.json",
        R"({"format": 1, "mods": [{"id": "test-a", "enabled": true, "settings": {"behaviour": "hud"}}]})"
    );
    CHECK(!overlay_wanted_now());  // nobody asked yet
    CHECK(mods::load(h) == "test-a 1.0.0");
    CHECK(g_live_picture == 0);  // play_live_picture reaches the game
    // The frame's phase is the one read when its tick was captured, whatever the game is in now.
    g_phase = OPENRAC_GAME_PHASE_FRONT_END;
    CHECK(mods::overlay_phase() == OPENRAC_OVERLAY_TITLE && !overlay_wanted_now());
    g_phase = OPENRAC_GAME_PHASE_LOADING;
    CHECK(mods::overlay_phase() == 0 && !overlay_wanted_now());
    g_phase = OPENRAC_GAME_PHASE_MENU;
    CHECK(mods::overlay_phase() == OPENRAC_OVERLAY_MENU && !overlay_wanted_now());
    g_phase = OPENRAC_GAME_PHASE_SCENE;
    CHECK(mods::overlay_phase() == OPENRAC_OVERLAY_SCENE && !overlay_wanted_now());
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    CHECK(mods::overlay_phase() == OPENRAC_OVERLAY_PLAYING && overlay_wanted_now());
    openrac_overlay overlay = test_overlay();

    mods::run_overlays(overlay);
    CHECK(g_overlay_rect[0] == 10.0f && g_overlay_rect[1] == 20.0f);
    CHECK(g_overlay_rect[2] == 4.0f && g_overlay_rect[3] == 8.0f);
    // on_overlay's mod draws over the finished frame only, never under the HUD (1.41).
    CHECK(!mods::overlay_wanted_under_hud(OPENRAC_OVERLAY_PLAYING));
    g_overlay_rect[0] = 0.0f;
    overlay.layer = OPENRAC_OVERLAY_LAYER_UNDER_HUD;
    mods::run_overlays(overlay);
    CHECK(g_overlay_rect[0] == 0.0f);
    overlay.layer = OPENRAC_OVERLAY_LAYER_TOP;
    // A frame of a menu is not on_overlay's.
    g_overlay_rect[0] = 0.0f;
    overlay.phase = OPENRAC_OVERLAY_MENU;
    mods::run_overlays(overlay);
    CHECK(g_overlay_rect[0] == 0.0f);
    mods::reset();
    CHECK(!mods::overlay_wanted(OPENRAC_OVERLAY_PLAYING));  // gone with the mods
}

// Checks that a mod built for this interface draws over the menus too, above and under the HUD,
// never over scenes. `h` is the host it is loaded with.
void check_the_menu_overlay(const fs::path& plugins, const mods::Host& h) {
    // Interface 1.31: the phases a mod asks for (on_overlay_phases), the menus' here, not scenes'.
    // A mod built for this interface (test-current): the call is past an older one's table.
    write(
        plugins / "plugins.json",
        R"({"format": 1, "mods": [{"id": "test-current", "enabled": true, "settings": {"behaviour": "hud-menu"}}]})"
    );
    install(
        plugins,
        "current",
        OPENRAC_TEST_MOD_CURRENT,
        std::format("{}.{}", OPENRAC_MOD_API_MAJOR, OPENRAC_MOD_API_MINOR)
    );
    CHECK(mods::load(h) == "test-current 1.0.0");
    openrac_overlay overlay = test_overlay();

    g_phase = OPENRAC_GAME_PHASE_MENU;
    CHECK(overlay_wanted_now());
    g_phase = OPENRAC_GAME_PHASE_SCENE;
    CHECK(!overlay_wanted_now());
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    CHECK(overlay_wanted_now());
    g_overlay_rect[0] = 0.0f;
    overlay.phase = OPENRAC_OVERLAY_MENU;
    mods::run_overlays(overlay);
    CHECK(g_overlay_rect[0] == 10.0f);
    // Interface 1.41: it asked to draw under the HUD too, in the same phases.
    CHECK(mods::overlay_wanted_under_hud(OPENRAC_OVERLAY_MENU));
    CHECK(!mods::overlay_wanted_under_hud(OPENRAC_OVERLAY_SCENE));
    g_overlay_rect[0] = 0.0f;
    overlay.layer = OPENRAC_OVERLAY_LAYER_UNDER_HUD;
    mods::run_overlays(overlay);
    CHECK(g_overlay_rect[0] == 10.0f);
    overlay.layer = OPENRAC_OVERLAY_LAYER_TOP;
    g_overlay_rect[0] = 0.0f;
    overlay.phase = OPENRAC_OVERLAY_SCENE;
    mods::run_overlays(overlay);
    CHECK(g_overlay_rect[0] == 0.0f);
    mods::reset();
    g_phase = OPENRAC_GAME_PHASE_FRONT_END;
}

// Checks that a mod draws over the level only while one is in play, and that only a code's link
// opens.
void a_mod_draws_over_the_level(const fs::path& plugins, const fs::path& dir) {
    mods::Host h = host(plugins);

    h.play = &kPlay;
    h.cards = dir / "cards";
    check_the_level_overlay(plugins, h);
    check_the_menu_overlay(plugins, h);
}

// The rows OpenRAC draws in the game's menus (interface 1.43): read while their menu is drawn, and
// left to a mod that takes them only where that mod's overlay is drawn.
void a_mod_draws_the_menu_rows(const fs::path& plugins) {
    const auto [first, current] = load_the_sharing_mods(plugins, &kPlay);
    const openrac_api& api = mods::api_for_tests();
    namespace rows = mods::menu_rows;

    const auto video = [] {
        rows::Shown shown;

        shown.title = "Video";
        shown.first = 2;
        shown.total = 9;
        shown.rows.push_back({.label = "VSync", .value = "On", .kind = OPENRAC_MENU_ROW_CHOICE});
        shown.rows.push_back(
            {.label = "HDR",
             .value = "Off",
             .kind = OPENRAC_MENU_ROW_CHOICE,
             .flags = OPENRAC_MENU_ROW_SELECTED | OPENRAC_MENU_ROW_DISABLED,
             .item = 3}
        );
        return shown;
    };

    openrac_menu_view view{};
    openrac_menu_row row{};

    view.size = sizeof view;
    row.size = sizeof row;
    CHECK(api.menu_view(current, OPENRAC_MENU_PAGES, &view) == OPENRAC_E_UNKNOWN);

    g_phase = OPENRAC_GAME_PHASE_MENU;
    CHECK(!rows::publish(OPENRAC_MENU_PAGES, video()));
    CHECK(api.menu_view(first, OPENRAC_MENU_PAGES, &view) == OPENRAC_OK);
    CHECK(std::string(view.title) == "Video" && std::string(view.question).empty());
    CHECK(view.rows == 2 && view.total == 9 && view.first == 2);
    CHECK(api.menu_row(first, OPENRAC_MENU_PAGES, 1, &row) == OPENRAC_OK);
    CHECK(std::string(row.label) == "HDR" && std::string(row.value) == "Off" && row.item == 3);
    CHECK(row.kind == OPENRAC_MENU_ROW_CHOICE);
    CHECK(row.flags == (OPENRAC_MENU_ROW_SELECTED | OPENRAC_MENU_ROW_DISABLED));
    CHECK(api.menu_row(first, OPENRAC_MENU_PAGES, 2, &row) == OPENRAC_E_UNKNOWN);
    CHECK(api.menu_view(first, OPENRAC_MENU_SAVE_MARKS, &view) == OPENRAC_E_UNKNOWN);

    // The game's menus keep the 4:3 middle of a wide picture, and so does a row's box.
    rows::Shown placed;
    openrac_overlay wide{};
    rows::Row box;

    box.flags = OPENRAC_MENU_ROW_PLACED;
    box.x = 56.0f;
    box.y = 100.0f;
    box.width = 400.0f;
    box.height = 18.0f;
    placed.rows.push_back(box);
    rows::publish(OPENRAC_MENU_PAGES, placed);
    CHECK(api.menu_row(first, OPENRAC_MENU_PAGES, 0, &row) == OPENRAC_OK);
    CHECK(row.x == 56.0f && row.y == 100.0f && row.width == 400.0f && row.height == 18.0f);
    wide.size = sizeof wide;
    wide.aspect = 8.0f / 3.0f;
    mods::run_overlays(wide);
    CHECK(api.menu_row(first, OPENRAC_MENU_PAGES, 0, &row) == OPENRAC_OK);
    CHECK(row.x == 156.0f && row.y == 100.0f && row.width == 200.0f && row.height == 18.0f);

    // One mod a menu, with an overlay to draw it; no bit but the menus'.
    CHECK(api.menu_rows_take(first, OPENRAC_MENU_PAGES) == OPENRAC_E_UNKNOWN);
    CHECK(api.menu_rows_take(current, 0x80u) == OPENRAC_E_UNKNOWN);
    CHECK(api.menu_rows_take(current, OPENRAC_MENU_PAGES) == OPENRAC_OK);
    CHECK(rows::publish(OPENRAC_MENU_PAGES, video()));
    CHECK(!rows::publish(OPENRAC_MENU_SAVE_MARKS, {}));
    CHECK(rows::take(first, OPENRAC_MENU_PAGES | OPENRAC_MENU_SAVE_MARKS) == OPENRAC_E_TAKEN);
    CHECK(!rows::taken(OPENRAC_MENU_SAVE_MARKS));  // all of them or none
    // Its overlay is not drawn in a scene: OpenRAC draws the rows there.
    g_phase = OPENRAC_GAME_PHASE_SCENE;
    CHECK(!rows::taken(OPENRAC_MENU_PAGES));
    g_phase = OPENRAC_GAME_PHASE_FRONT_END;
    CHECK(rows::taken(OPENRAC_MENU_PAGES));
    CHECK(api.menu_rows_take(current, 0) == OPENRAC_OK && !rows::taken(OPENRAC_MENU_PAGES));

    // A menu no longer drawn is gone after two ticks.
    mods::frame();
    CHECK(api.menu_view(current, OPENRAC_MENU_PAGES, &view) == OPENRAC_OK);
    mods::frame();
    CHECK(api.menu_view(current, OPENRAC_MENU_PAGES, &view) == OPENRAC_E_UNKNOWN);

    // A mod taken back draws nothing more.
    CHECK(api.menu_rows_take(current, OPENRAC_MENU_PAGES) == OPENRAC_OK);
    mods::reset();
    CHECK(!rows::taken(OPENRAC_MENU_PAGES));
}

// Checks that a mod's link opens only for a code.
void only_a_mod_codes_link_opens(const fs::path& plugins) {
    CHECK(mods::is_mod_code_link("openrac://modset/K7M2-9QXR"));
    CHECK(mods::is_mod_code_link("openrac://modset/ORMS1.eJxLTEpOAQAE_Qc-"));
    CHECK(!mods::is_mod_code_link("openrac://modset/"));
    CHECK(!mods::is_mod_code_link("openrac://join/K7M29QXR"));
    CHECK(!mods::is_mod_code_link("https://example.com/"));
    CHECK(!mods::is_mod_code_link("file:///etc/passwd"));
    CHECK(!mods::is_mod_code_link("OPENRAC://modset/K7M2-9QXR"));
    CHECK(!mods::is_mod_code_link("openrac://modset/../../x"));
    CHECK(!mods::is_mod_code_link("openrac://modset/K7M2 9QXR"));
    CHECK(!mods::is_mod_code_link("openrac://modset/K7M2?x=y"));
    CHECK(!mods::is_mod_code_link("openrac://modset/K7M2\n"));
    CHECK(!mods::is_mod_code_link("openrac://modset/" + std::string(std::size_t{17} * 1024, 'A')));

    write(
        plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-a", "enabled": true}]})"
    );
    mods::Host h = host(plugins);

    h.open_url = [](const char* url) {
        g_opened.emplace_back(url);
        return true;
    };
    CHECK(mods::load(h) == "test-a 1.0.0");
    const openrac_api& api = mods::api_for_tests();

    CHECK(api.open_link("https://example.com/") == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.open_link(nullptr) == OPENRAC_HOOK_UNKNOWN);
    CHECK(g_opened.empty());
    CHECK(api.open_link("openrac://modset/K7M2-9QXR") == OPENRAC_HOOK_OK);
    CHECK(g_opened.size() == 1 && g_opened[0] == "openrac://modset/K7M2-9QXR");
    char folder[1024] = {};

    CHECK(api.plugins_folder(folder, sizeof folder) == static_cast<int>(plugins.string().size()));
    CHECK(plugins.string() == folder);
    char small[2] = {};

    CHECK(api.plugins_folder(small, sizeof small) == 0);
    mods::reset();
}

// Interface 1.14: a mod reads the edited levels' pack (pack_folder) and loads a file of it with a
// "pack:" path, never one outside it, none with no pack; and the game's language as a code.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read them
const char* g_pack = nullptr;
std::vector<std::string> g_pack_sounds;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Checks that a mod reads files of the edited levels' pack and nothing outside it.
void a_mod_reads_the_pack(const fs::path& plugins, const fs::path& dir) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "kerwan"}}]})");
    const fs::path pack = dir / "pack";

    write(pack / "level_03" / "cutscenes" / "line.wav", "RIFF");
    write(dir / "escape.wav", "RIFF");
    static std::string pack_text;

    pack_text = pack.string();
    mods::Host h = host(plugins);

    h.sound_load = [](const fs::path& file) {
        g_pack_sounds.push_back(file.filename().string());
        return 4;
    };
    h.pack_folder = [] {
        return g_pack;
    };
    h.language = [] {
        return 2;
    };

    // With a pack: its folder, its file, nothing outside it; German.
    g_pack = pack_text.c_str();
    g_records.clear();
    CHECK(mods::load(h) == "test-a 1.0.0");
    CHECK(
        (g_records
         == std::vector<int>{9701, 9700, 9710, 9721, 9721, 9721, 9742, 'd' * 256 + 'e', 9750})
    );
    CHECK((g_pack_sounds == std::vector<std::string>{"line.wav"}));
    char folder[1024] = {};
    const openrac_api& api = mods::api_for_tests();

    CHECK(api.pack_folder(folder, sizeof folder) == static_cast<int>(pack_text.size()));
    CHECK(pack_text == folder);
    CHECK(api.pack_folder(nullptr, 10) == 0);
    mods::reset();

    // Without one (a game with no edited levels) and without a language (English).
    g_pack = nullptr;
    h.language = nullptr;
    g_records.clear();
    g_pack_sounds.clear();
    CHECK(mods::load(h) == "test-a 1.0.0");
    CHECK(
        (g_records
         == std::vector<int>{9700, 9700, 9709, 9721, 9721, 9721, 9742, 'e' * 256 + 'n', 9750})
    );
    CHECK(g_pack_sounds.empty());
    mods::reset();
}

// Interface 1.12 on the test's game: the hero's pose set only by the mod holding the hook point the
// game names for his update, the collision triangles as the game gives them, a prop of a .glb in the
// mod's folder (none outside it, none missing) drawn at its pose and gone with its level, and a
// sound of the mod's through the host's sound calls.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read them
std::vector<std::string> g_motion;
// The game's camera shakes the stub was asked for (interface 1.33): "channel amplitude*100 frames".
std::vector<std::string> g_shakes;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Sets the hero's calls of the motion test's `play`: its update hook, the moby in slot 3 with
// attach point 1 on joint 12, its pose, and three made-up collision triangles.
void set_hero_calls(openrac_game_play& play) {
    play.hero_update_hook = "Test_Add";
    // The moby in slot 3, and the hero's attach point 1 on joint 12 (interface 1.18, prop_attach).
    play.moby_at = [](std::int32_t slot) {
        // Slot 3 is the hero's moby.
        if (slot == 3) {
            return gaddr{0x2000};
        }

        return slot == 1 && g_live[slot] ? gaddr{0x3100} : gaddr{0};
    };
    play.attach_point_joint = [](std::uint32_t moby, int point) {
        return moby == 0x2000 && point == 1 ? 12 : -1;
    };
    play.hero_set_pose = [](const openrac_game_pose* pose) {
        g_motion.push_back("hero " + std::to_string(static_cast<int>(pose->position[0])));
        return 1;
    };
    play.collision_triangles = [](const float*, const float*, void* out, int max) {
        auto* t = static_cast<openrac_collision_triangle*>(out);

        // Up to three made-up triangles, each of its own type.
        for (int i = 0; i < max && i < 3; ++i) {
            t[i] = {};
            t[i].type = static_cast<std::uint32_t>(i);
            t[i].moby = -1;
        }

        return 3;
    };
}

// Sets the camera, hero sound and particle calls of the motion test's `play`, each recorded in
// g_motion, g_shakes or g_particles.
void set_camera_and_particle_calls(openrac_game_play& play) {
    play.camera_set = [](const float eye[3], const float rows[9]) {
        g_motion.push_back(
            eye != nullptr ? "camera " + std::to_string(static_cast<int>(eye[0] + rows[0]))
                           : std::string("camera off")
        );
        return 1;
    };
    play.camera_view = [](float eye[3], float rows[9]) {
        std::fill(eye, eye + 3, 2.0f);
        std::fill(rows, rows + 9, 0.0f);
        return 1;
    };
    play.camera_shake = [](int channel, float amplitude, int frames) {
        g_shakes.push_back(
            std::to_string(channel) + " " + std::to_string(static_cast<int>(amplitude * 100)) + " "
            + std::to_string(frames)
        );
        return 1;
    };
    play.moby_class_at = [](gaddr moby) {
        return moby == 0x3F00 ? g_address_class : std::int32_t{-1};
    };
    play.hero_sound_play = [](int sound, int loop) {
        g_motion.push_back("hero sound " + std::to_string(sound) + " " + std::to_string(loop));
        return loop != 0 ? 5 : 3;
    };
    play.hero_moby = [] {
        return std::uint32_t{0x1000};
    };
    play.hero_sound_stop = [](int voice) {
        g_motion.push_back("hero stop " + std::to_string(voice));
    };
    play.particle_spawn_ex = [](const openrac_game_particle_spawn* spawn) {
        g_particles.push_back(
            static_cast<int>(spawn->kind) * 100000 + static_cast<int>(spawn->texture) * 1000
            + static_cast<int>(spawn->blend)
        );
        return 1;
    };
    // Interface 1.33: the same content is the same id (128 on), other content the next one.
    play.particle_texture_register = [](const uint8_t* indices, const uint8_t* clut) {
        static std::vector<std::string> contents;
        const std::string key = std::string(reinterpret_cast<const char*>(indices), 1024)
                                + std::string(reinterpret_cast<const char*>(clut), 1024);

        // Content seen before keeps the id it was given.
        for (std::size_t i = 0; i < contents.size(); ++i) {
            // The same indices and colours are the same texture.
            if (contents[i] == key) {
                return 128 + static_cast<int>(i);
            }
        }

        contents.push_back(key);
        return 128 + static_cast<int>(contents.size() - 1);
    };
}

// Sets the motion test's sound and joint calls of `h`, each recorded in g_motion; voice 7 plays
// until it is stopped.
void set_motion_host_calls(mods::Host& h) {
    h.sound_load = [](const fs::path& file) {
        g_motion.push_back("load " + file.filename().string());
        return 4;
    };
    h.sound_play = [](int sound, float volume, float pitch, bool loop) {
        g_motion.push_back(
            "play " + std::to_string(sound) + " " + std::to_string(static_cast<int>(volume * 10))
            + " " + std::to_string(static_cast<int>(pitch)) + " " + std::to_string(loop)
        );
        return std::uint32_t{7};
    };
    h.joint_offsets = [](std::uint32_t moby, const openrac_joint_offset* joints, int count) {
        std::string line = "joints " + std::to_string(moby) + " " + std::to_string(count);

        // Each joint the mod moved, in order.
        for (int i = 0; i < count; ++i) {
            line += " " + std::to_string(joints[i].joint);
        }

        g_motion.push_back(line);
    };
    static bool playing = false;

    playing = true;
    h.sound_set = [](std::uint32_t voice, float, float) {
        return voice == 7 && playing ? 1 : 0;
    };
    h.sound_stop = [](std::uint32_t voice) {
        g_motion.push_back("stop " + std::to_string(voice));
        playing = false;
    };
}

// Checks what reached the game and the host in the first frame: one particle kind, one shake, the
// camera's bypass and the hero's motion, sounds and camera.
void check_the_first_motion_frame() {
    // Only the 1.33 smoke with its texture 1 and blend 0x44 reached the game (kind 0, texture 1000, blend 68).
    CHECK((g_particles == std::vector<int>{1068}));
    // Only the good shake reached the host: channel 0, 0.15 (as 15), 30 ticks.
    CHECK((g_shakes == std::vector<std::string>{"0 15 30"}));
    CHECK(mods::camera_visibility_bypassed());  // asked for in the level in play, and left on
    CHECK(
        (g_motion
         == std::vector<std::string>{
             "hero 5",
             "load beep.wav",
             "play 4 5 2 1",
             "stop 7",
             "camera 7",
             "hero sound 26 0",
             "hero sound 0 1"
         })
    );
}

// Checks the props: the mesh asked for once (`generation` is the meshes' count before), their
// poses, skin and attachment, and where the renderer drew the fixed one.
void check_the_props(unsigned generation) {
    // The prop: its mesh asked for once (the level read again with it), drawn where it was posed.
    CHECK(mods::prop_meshes().size() == 1 && mods::prop_meshes()[0].filename() == "board.glb");
    CHECK(mods::prop_meshes_generation() == generation + 1);
    const std::vector<mods::PropDraw> drawn = mods::props_drawn();

    CHECK(drawn.size() == 2);
    CHECK(
        drawn.size() == 2 && drawn[0].matrix[0] == 2.0f && drawn[0].matrix[5] == 2.0f
        && drawn[0].matrix[12] == 1.0f && drawn[0].matrix[13] == 2.0f && drawn[0].matrix[14] == 3.0f
        && drawn[0].attached_moby == 0
    );
    CHECK(
        drawn.size() == 2 && drawn[0].animation == 2 && drawn[0].seconds == 1.5f && drawn[0].loop
    );
    // Its skin (interface 1.33): the two joints' matrices as the last good call gave them, copied
    // (the first, the bind pose; the second, 3 along x). The refused calls changed nothing.
    CHECK(
        drawn.size() == 2 && drawn[0].skin != nullptr && drawn[0].skin->size() == 2
        && (*drawn[0].skin)[0][0] == 1.0f && (*drawn[0].skin)[0][12] == 0.0f
        && (*drawn[0].skin)[1][12] == 3.0f && (*drawn[0].skin)[1][15] == 1.0f
    );
    // The second, fixed to the hero's attach point 1 (joint 12) of the moby in slot 3, its offset
    // kept (the refused calls after it change nothing).
    CHECK(
        drawn.size() == 2 && drawn[1].attached_moby == 0x2000 && drawn[1].attached_joint == 12
        && drawn[1].matrix[12] == 0.5f && drawn[1].matrix[0] == 1.0f
    );
    // The renderer tells where it drew the fixed one (prop_frame answers it from then on); a prop
    // that is not fixed keeps its pose.
    {
        std::array<float, 16> placed{};
        placed[12] = 7.0f;
        mods::prop_placed(drawn.size() == 2 ? drawn[1].id : -1, placed);
        mods::prop_placed(drawn.size() == 2 ? drawn[0].id : -1, placed);
        mods::prop_placed(99999, placed);
        CHECK(mods::props_drawn().size() == 2 && mods::props_drawn()[0].matrix[12] == 1.0f);
    }
}

// Checks the mobys the mod drew with its model, by slot, address and class, and when each goes.
void check_the_moby_models() {
    // The moby the mod drew with its model (interface 1.33): slot 1's moby (0x3100, class 0) with the
    // mesh of the model, moved 2 along x; the same mesh as the
    // prop's, so the list of meshes did not grow.
    // The class 511 override (interface 1.33, WORLD) of the same mod is listed too, after the slot's.
    const std::vector<mods::MobyModelDraw> models = mods::moby_models_drawn();

    CHECK(
        models.size() == 3 && models[0].address == 0x3100 && models[0].oclass == 0
        && models[0].scope == 0 && models[0].mesh.filename() == "board.glb"
        && models[0].matrix[0] == 1.0f && models[0].matrix[12] == 2.0f
    );
    // The mobys the level's list does not hold, by address (interface 1.33): the one at 0x3F00, class 511.
    CHECK(
        models[1].address == 0x3F00 && models[1].oclass == 511 && models[1].scope == 0
        && models[1].hidden && models[1].mesh.empty() && models[1].matrix[0] == 1.0f
        && models[1].matrix[15] == 1.0f
    );
    CHECK(
        models[2].address == 0 && models[2].oclass == 511 && models[2].scope == OPENRAC_MODEL_WORLD
        && models[2].mesh.filename() == "board.glb" && models[2].matrix[13] == 3.0f
    );
    // The override is the moby's: freed in its slot, it is no one's (the address's and the class's stay).
    g_live[1] = false;
    mods::play_update();
    CHECK(
        mods::moby_models_drawn().size() == 2 && mods::moby_models_drawn()[0].address == 0x3F00
        && mods::moby_models_drawn()[1].scope == OPENRAC_MODEL_WORLD
    );
    g_live[1] = true;
    // The address's override goes when the class the game reads there changes (interface 1.33); the
    // class's stays.
    g_address_class = 512;
    mods::play_update();
    CHECK(
        mods::moby_models_drawn().size() == 1
        && mods::moby_models_drawn()[0].scope == OPENRAC_MODEL_WORLD
    );
    g_address_class = 511;
}

// Checks the heat haze and the HUD's line, each shown while its level is.
void check_the_haze_and_hud() {
    // The heat haze, drawn while its level is.
    const std::vector<mods::HazeDraw> haze = mods::haze_drawn();

    CHECK(haze.size() == 2 && haze[0].position[0] == 4.0f && haze[0].radius == 1.0f);
    // The HUD's line, shown while its level is.
    const std::vector<openrac_hud_text> hud = mods::hud_texts();

    CHECK(hud.size() == 1 && std::string(hud[0].text) == "KICKFLIP" && hud[0].y == 0.8f);
}

// Checks the next level load with another hook point as the hero's update: the pose needs the
// hook, the joints do not, and what the old level drew is gone. `generation` as for the props.
void check_the_next_load(openrac_game_play& play, unsigned generation) {
    // Another hook point is the hero's update now, and the level was loaded again.
    play.hero_update_hook = "Test_Other";
    g_loads = 2;
    g_records.clear();
    g_motion.clear();
    mods::frame();
    CHECK(!mods::camera_visibility_bypassed());  // it went with its level
    // The pose needs the hook; the joints do not (two, too many, none).
    CHECK((g_records == std::vector<int>{9501, 9551, 9661, 9640, 9641, 9650, 9660, 9731, 9741}));
    CHECK((g_motion == std::vector<std::string>{"joints 4096 2 1 2", "joints 4096 0"}));
    // The new level load's list holds the mesh again (the old load's was dropped, a change of the
    // list as the push of the first mesh was), and a load none was made in has none.
    CHECK(mods::prop_meshes().size() == 1 && mods::prop_meshes()[0].filename() == "board.glb");
    CHECK(mods::prop_meshes_generation() == generation + 3);
    g_loads = 3;
    CHECK(mods::prop_meshes().empty());
    CHECK(mods::prop_meshes_generation() == generation + 3);
    g_loads = 2;
    CHECK(mods::props_drawn().empty());
    CHECK(mods::moby_models_drawn().empty());
    CHECK(mods::haze_drawn().empty());
    CHECK(mods::hud_texts().empty());
    // The looping hero sound went with its level: nothing left to stop.
    g_motion.clear();
    mods::reset();
    CHECK((g_motion == std::vector<std::string>{"camera off"}));
}

// Checks that a mod's hero motion, props, sounds and particles reach the game.
void motion_reaches_the_game(const fs::path& plugins, const fs::path& dir) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "hoverboard"}}]})");
    write(plugins / "test-a" / "board.glb", "glTF");
    write(plugins / "test-a" / "beep.wav", "RIFF");
    write(plugins / "test-b" / "board.glb", "glTF");
    mods::Host h = host(plugins);
    static openrac_game_play play = kPlay;

    set_hero_calls(play);
    set_camera_and_particle_calls(play);
    h.play = &play;
    h.cards = dir / "cards";
    set_motion_host_calls(h);
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    g_loads = 1;
    g_motion.clear();
    CHECK(mods::load(h) == "test-a 1.0.0");
    g_records.clear();
    g_shakes.clear();
    CHECK(mods::prop_meshes().empty());
    const unsigned generation = mods::prop_meshes_generation();

    mods::frame();
    CHECK((g_records == std::vector<int>{9500, 9523, 9540, 9541, 9541, 9550, 9551, 9660, 9661, 9670,
                                         9671, 9680, 9681, 9681, 9660, 9661, 9661, 9661, 9661, 9660,
                                         9660, 9560, 9561, 9577, 9581, 9580, 9581, 9591, 9590, 9591,
                                         9591, 9590, 9602, 9671, 9671, 9671, 9670, 9821, 9820, 9820,
                                         9820, 9831, 9841, 9840, 9840, 9856, 9611, 9610, 9623, 9635,
                                         9700, 9710, 9721, 9721, 9730, 9731, 9731, 9731, 9731, 9731,
                                         9731, 9734, 9730, 9730, 9730, 9740, 9741, 9741, 9741, 9741,
                                         9741, 9741, 9744, 9740, 9740, 9744, 9760, 9761, 9761, 9761,
                                         9761, 9770, 9771, 9771, 9771, 9771, 9771, 9771, 9770, 9790,
                                         9790, 9791, 9801, 9801}));
    check_the_first_motion_frame();
    check_the_props(generation);
    check_the_moby_models();
    check_the_haze_and_hud();
    check_the_next_load(play, generation);
}

// What a scene needs, on the test's game: the field of view only with the camera and
// gone with it and the level, the HUD hidden for the level, the music ducked through the host and
// given back when the mods go, joints on a moby of the level, a joint's place and a moby's sound.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read it
std::vector<std::string> g_cutscene_calls;

// Sets the scene test's camera, moby sound and music calls of `play`, each recorded in
// g_cutscene_calls.
void set_scene_play_calls(openrac_game_play& play) {
    play.camera_set = [](const float eye[3], const float*) {
        g_cutscene_calls.push_back(eye != nullptr ? "camera" : "camera off");
        return 1;
    };
    play.moby_sound_play = [](gaddr moby, int sound, int loop) {
        g_cutscene_calls.push_back(
            "sound " + std::to_string(moby) + " " + std::to_string(sound) + " "
            + std::to_string(loop)
        );
        return 5;
    };
    play.moby_sound_stop = [](gaddr moby, int voice) {
        g_cutscene_calls.push_back("stop " + std::to_string(moby) + " " + std::to_string(voice));
    };
    play.music_group = [] {
        return 2;
    };
}

// Sets the scene test's music and joint calls of `h`: the music's gain and the joints recorded in
// g_cutscene_calls, each joint placed at the moby's address plus its number.
void set_scene_host_calls(mods::Host& h) {
    h.music_gain = [](int group, float gain) {
        g_cutscene_calls.push_back(
            "music " + std::to_string(group) + " " + std::to_string(static_cast<int>(gain * 100))
        );
    };
    h.joint_offsets = [](std::uint32_t moby, const openrac_joint_offset* joints, int count) {
        g_cutscene_calls.push_back(
            "joints " + std::to_string(moby) + " " + std::to_string(count)
            + (count > 0 ? " " + std::to_string(joints[0].joint) : std::string())
        );
    };
    h.joint_frame = [](std::uint32_t moby, int joint, float* out) {
        std::fill(out, out + 12, 0.0f);
        out[0] = out[4] = out[8] = 1.0f;
        out[9] = static_cast<float>(moby + static_cast<std::uint32_t>(joint));
        return 1;
    };
}

// Checks the scene mod's first frame: its records, the game's and host's calls, the field of view,
// the hidden HUD, a menu option, the air, the slow motion and the hidden ties.
void check_the_scene_frame() {
    mods::frame();
    CHECK((g_records == std::vector<int>{9801, 9800,       9811, 9811, 9810, 9820, 9820, 9821,
                                         9831, 9830,       9840, 9841, 9841, 9840, 9841, 9840,
                                         9850, 0x3100 + 3, 9851, 9850, 1,    9865, 9869, 9881,
                                         9880, 9891,       9890, 9901, 9900, 9900}));
    CHECK(
        (g_cutscene_calls
         == std::vector<std::string>{
             "camera",
             "music 2 25",
             "joints 12544 1 3",
             "joints 12544 1 2147483652",
             "joints 12544 1 3",
             "sound 12544 12 1",
             "stop 12544 5"
         })
    );
    CHECK(mods::camera_fov() == 40.0f);
    CHECK(mods::hud_hidden());
    // A menu option turned on stays (it is not of the level load); a bad state sets nothing.
    CHECK(mods::menu_option("rumble_strength") == OPENRAC_MENU_OPTION_ON);
    CHECK(mods::menu_option("vsync") == OPENRAC_MENU_OPTION_DEFAULT);
    const auto air = mods::scene_air();

    CHECK(air && air->fog_far == 50.0f && air->background[0] == 1.0f && air->weight == 1.0f);
    CHECK(mods::time_stretch() == 2.0f);
    CHECK((mods::hidden_ties() == std::vector<int>{3, 7}));
}

// Checks that a new level load takes the scene's state, and the next frame gives the music back
// and drops the moby's joints once the hero is loaded. `play` is the scene test's.
void check_the_scene_after_a_load(openrac_game_play& play) {
    // The level loaded again: the field of view, the hidden HUD, the air, the slow motion and the
    // hidden ties went with it.
    g_loads = 2;
    CHECK(mods::camera_fov() == 0.0f);
    CHECK(!mods::hud_hidden());
    CHECK(!mods::scene_air());
    CHECK(mods::time_stretch() == 1.0f);
    CHECK(mods::hidden_ties().empty());
    // At the next frame the music is back at full, and the moby's joints are gone too (its
    // address may hold another moby now), though not while the hero is still loading.
    g_cutscene_calls.clear();
    mods::play_update();
    CHECK((g_cutscene_calls == std::vector<std::string>{"music 2 100"}));
    g_cutscene_calls.clear();
    play.hero_moby = [] {
        return std::uint32_t{0x1000};
    };
    mods::play_update();
    CHECK((g_cutscene_calls == std::vector<std::string>{"joints 12544 0"}));
    play.hero_moby = nullptr;
    CHECK(mods::menu_option("rumble_strength") == OPENRAC_MENU_OPTION_ON);
    mods::reset();
    CHECK(mods::menu_option("rumble_strength") == OPENRAC_MENU_OPTION_DEFAULT);
    g_loads = 1;
}

// Checks the field of view, the HUD, the music, the joints and the sounds a scene needs.
void a_scene_reaches_the_game(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "enabled": true, "settings": {"behaviour": "cutscene"}}]})");
    mods::Host h = host(plugins);
    static openrac_game_play play = kPlay;

    set_scene_play_calls(play);
    h.play = &play;
    set_scene_host_calls(h);
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    g_loads = 1;
    g_cutscene_calls.clear();
    CHECK(mods::load(h) == "test-a 1.0.0");
    g_records.clear();
    CHECK(mods::camera_fov() == 0.0f);
    CHECK(!mods::hud_hidden());
    CHECK(mods::menu_option("rumble_strength") == OPENRAC_MENU_OPTION_DEFAULT);
    check_the_scene_frame();
    check_the_scene_after_a_load(play);
}

// The 4 x 2 texture the sharper cell tests use, and the one cell and page a mod gives for it.
// Never copied: the cell and the page point into it.
struct SharpTexture {
    std::vector<std::uint8_t> texels;  // Texel (x, y) is (x, y, 9), four bytes each.
    std::vector<std::uint8_t> rgb;     // The cell's colours, as the texels make them.
    std::vector<std::uint8_t> white;   // The cell's sharper picture, white, twice as big.
    openrac_sharp_cell cell{};         // The cell at (0, 0), 2 x 2.
    openrac_sharp_page page{};         // The page of the one cell, twice as big.
};

// Fills `t`: its texels, and the cell at (0, 0), 2 x 2, drawn white twice as big.
void make_sharp_texture(SharpTexture& t) {
    // Each texel of the 4 x 2 texture.
    for (int y = 0; y < 2; ++y) {
        // Each texel of the row.
        for (int x = 0; x < 4; ++x) {
            t.texels.insert(
                t.texels.end(), {static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(y), 9, 255}
            );
        }
    }

    t.rgb = {0, 0, 9, 1, 0, 9, 0, 1, 9, 1, 1, 9};
    t.white = std::vector<std::uint8_t>(std::size_t{4} * 4 * 3, 255);
    t.cell = {sizeof(openrac_sharp_cell), 0, 0, 2, 2, t.rgb.data(), t.white.data()};
    t.page = {sizeof(openrac_sharp_page), 4, 2, 2, &t.cell, 1};
}

// Checks that no picture is drawn before the mod gives its page, and the cell's after.
void check_a_sharp_page_draws(const SharpTexture& t, const openrac_api& api, openrac_mod* mod) {
    namespace sharp = renderer::sharp_cells;

    sharp::Picture big;

    CHECK(!sharp::picture(4, 2, t.texels.data(), big));
    CHECK(api.sharp_cells(mod, &t.page, 1) == OPENRAC_HOOK_OK);
    CHECK(sharp::picture(4, 2, t.texels.data(), big));
    CHECK(big.width == 8 && big.height == 4 && big.pixels[0] == 255 && big.pixels[3] == 255);
}

// Checks what sharp_cells refuses, leaving the mod's pages as they were.
void check_the_refused_sharp_calls(
    const SharpTexture& t, const openrac_api& api, openrac_mod* mod
) {
    namespace sharp = renderer::sharp_cells;

    sharp::Picture big;

    // Refused: no mod, a count out of range or without pages, a struct too short; then each value
    // of a page and a cell out of range, or null data. The mod's pages stay as they were.
    CHECK(api.sharp_cells(nullptr, &t.page, 1) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.sharp_cells(mod, &t.page, -1) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.sharp_cells(mod, &t.page, 65) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.sharp_cells(mod, nullptr, 1) == OPENRAC_HOOK_UNKNOWN);
    const auto refused_page = [&](auto change) {
        openrac_sharp_page p = t.page;
        change(p);
        return api.sharp_cells(mod, &p, 1) == OPENRAC_HOOK_UNKNOWN;
    };
    CHECK(refused_page([](openrac_sharp_page& p) { p.size = 4; }));
    CHECK(refused_page([](openrac_sharp_page& p) { p.width = 0; }));
    CHECK(refused_page([](openrac_sharp_page& p) { p.height = 1025; }));
    CHECK(refused_page([](openrac_sharp_page& p) { p.scale = 0; }));
    CHECK(refused_page([](openrac_sharp_page& p) { p.scale = 17; }));
    CHECK(refused_page([](openrac_sharp_page& p) {
        p.width = 512;
        p.scale = 9;
    }));
    CHECK(refused_page([](openrac_sharp_page& p) { p.count = 0; }));
    CHECK(refused_page([](openrac_sharp_page& p) { p.cells = nullptr; }));
    const auto refused_cell = [&](auto change) {
        openrac_sharp_cell c = t.cell;
        change(c);
        openrac_sharp_page p = t.page;
        p.cells = &c;
        return api.sharp_cells(mod, &p, 1) == OPENRAC_HOOK_UNKNOWN;
    };
    CHECK(refused_cell([](openrac_sharp_cell& c) { c.size = 8; }));
    CHECK(refused_cell([](openrac_sharp_cell& c) { c.x = -1; }));
    CHECK(refused_cell([](openrac_sharp_cell& c) { c.x = 3; }));
    CHECK(refused_cell([](openrac_sharp_cell& c) { c.h = 3; }));
    CHECK(refused_cell([](openrac_sharp_cell& c) { c.w = 0; }));
    CHECK(refused_cell([](openrac_sharp_cell& c) { c.rgb = nullptr; }));
    CHECK(refused_cell([](openrac_sharp_cell& c) { c.sharp = nullptr; }));
    // Two pages of two sizes in one array: refused too.
    openrac_sharp_page two[2] = {t.page, t.page};

    two[1].size = sizeof(openrac_sharp_page) + 8;
    CHECK(api.sharp_cells(mod, two, 2) == OPENRAC_HOOK_UNKNOWN);
    CHECK(sharp::picture(4, 2, t.texels.data(), big) && big.pixels[0] == 255);
}

// Checks that a later interface's longer structs are read at a stride of their size.
void check_later_sharp_structs(const SharpTexture& t, const openrac_api& api, openrac_mod* mod) {
    namespace sharp = renderer::sharp_cells;

    sharp::Picture big;

    // A mod built for a later interface, whose structs are longer: read a stride of their size.
    struct LaterCell {
        openrac_sharp_cell cell;
        std::uint32_t more;
    };

    struct LaterPage {
        openrac_sharp_page page;
        std::uint64_t more;
    };

    const std::vector<std::uint8_t> grey(std::size_t{4} * 4 * 3, 128);
    LaterCell later_cells[2] = {{t.cell, 1}, {t.cell, 2}};

    later_cells[0].cell.size = sizeof(LaterCell);
    later_cells[1].cell = {sizeof(LaterCell), 2, 0, 2, 2, t.rgb.data(), grey.data()};
    // The second cell's colours: texels (2..3, 0..1).
    const std::vector<std::uint8_t> right{2, 0, 9, 3, 0, 9, 2, 1, 9, 3, 1, 9};

    later_cells[1].cell.rgb = right.data();
    LaterPage later[2] = {{t.page, 0}, {t.page, 0}};

    later[0].page.size = sizeof(LaterPage);
    later[0].page.cells = &later_cells[0].cell;
    later[0].page.count = 2;
    later[1].page = later[0].page;
    later[1].page.width = 8;
    CHECK(api.sharp_cells(mod, &later[0].page, 2) == OPENRAC_HOOK_OK);
    CHECK(sharp::picture(4, 2, t.texels.data(), big));
    CHECK(big.pixels[0] == 255 && big.pixels[static_cast<std::size_t>(4 * 4)] == 128);
}

// Checks that the mod's unload takes its pages and the built-ins' stay.
void check_the_built_in_pages_stay(const SharpTexture& t, openrac_mod* mod) {
    namespace sharp = renderer::sharp_cells;

    sharp::Picture big;

    // The mod's unload takes its pages; the built-ins' stay.
    sharp::Cell builtin;

    builtin.w = 2;
    builtin.h = 2;
    builtin.rgb = t.rgb;
    builtin.sharp = std::vector<std::uint8_t>(std::size_t{4} * 4 * 3, 64);
    sharp::Page builtin_page;

    builtin_page.width = 4;
    builtin_page.height = 2;
    builtin_page.scale = 2;
    builtin_page.cells = {builtin};
    sharp::set(std::vector<sharp::Page>{builtin_page});
    CHECK(sharp::picture(4, 2, t.texels.data(), big) && big.pixels[0] == 64);
    mods::drop_figures(mod);
    CHECK(sharp::picture(4, 2, t.texels.data(), big) && big.pixels[0] == 64);
    CHECK(big.pixels[static_cast<std::size_t>(4 * 4)] != 128);
    sharp::set({});
    CHECK(!sharp::picture(4, 2, t.texels.data(), big));
}

// A mod's sharper cells (interface 1.36, openrac_api.sharp_cells): what the call refuses (and then
// leaves the mod's pages as they were), the pages the renderer reads, a struct of a later
// interface, and the pages gone with the mod while the built-ins' stay.
void a_mod_gives_sharper_cells(const fs::path& plugins) {
    namespace sharp = renderer::sharp_cells;

    write(
        plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-a", "enabled": true}]})"
    );
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    const openrac_api& api = mods::api_for_tests();
    int owner = 0;
    auto* mod = reinterpret_cast<openrac_mod*>(&owner);
    SharpTexture t;

    make_sharp_texture(t);
    check_a_sharp_page_draws(t, api, mod);
    check_the_refused_sharp_calls(t, api, mod);
    check_later_sharp_structs(t, api, mod);
    check_the_built_in_pages_stay(t, mod);
    sharp::Picture big;

    // A count of 0 clears the mod's pages.
    CHECK(api.sharp_cells(mod, &t.page, 1) == OPENRAC_HOOK_OK);
    CHECK(api.sharp_cells(mod, nullptr, 0) == OPENRAC_HOOK_OK);
    CHECK(!sharp::picture(4, 2, t.texels.data(), big));
    mods::reset();
}

// Checks what overlay_image_create refuses for `mod`: no mod, no picture, a short struct, no
// pixels, sides out of range and unknown flags. `image` is a picture it accepts.
void check_refused_overlay_images(
    const openrac_api& api, openrac_mod* mod, const openrac_overlay_image& image
) {
    // Refused: no mod, no picture, a short struct, no pixels, sides out of range, unknown flags.
    auto refused = [&](openrac_overlay_image i) {
        return api.overlay_image_create(mod, &i) == OPENRAC_HOOK_UNKNOWN;
    };
    CHECK(api.overlay_image_create(nullptr, &image) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.overlay_image_create(mod, nullptr) == OPENRAC_HOOK_UNKNOWN);
    openrac_overlay_image bad = image;

    bad.size = offsetof(openrac_overlay_image, flags);
    CHECK(refused(bad));
    bad = image;
    bad.rgba = nullptr;
    CHECK(refused(bad));
    bad = image;
    bad.width = 0;
    CHECK(refused(bad));
    bad = image;
    bad.height = OPENRAC_OVERLAY_IMAGE_SIDE_MAX + 1;
    CHECK(refused(bad));
    bad = image;
    bad.flags = 0x2u;
    CHECK(refused(bad));
}

// A mod's overlay pictures (interface 1.41, openrac_api.overlay_image_create and _destroy): what
// the calls refuse, the copy kept as the mod's, a struct of a later interface, another mod's id,
// and the pictures gone with the mod.
void a_mod_keeps_overlay_pictures(const fs::path& plugins) {
    namespace images = renderer::ui::overlay_images;

    write(
        plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-a", "enabled": true}]})"
    );
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    const openrac_api& api = mods::api_for_tests();
    int owner = 0;
    int other = 0;
    auto* mod = reinterpret_cast<openrac_mod*>(&owner);
    auto* mod2 = reinterpret_cast<openrac_mod*>(&other);
    const std::vector<std::uint8_t> rgba(std::size_t{3} * 2 * 4, 200);

    const openrac_overlay_image image{
        sizeof(openrac_overlay_image), 3, 2, rgba.data(), OPENRAC_OVERLAY_IMAGE_SMOOTH
    };
    const int id = api.overlay_image_create(mod, &image);

    CHECK(id > 0 && images::owns(mod, id) && !images::owns(mod2, id));
    const auto kept = images::find(id);

    CHECK(kept != nullptr && kept->width == 3 && kept->height == 2 && kept->smooth);
    CHECK(kept->rgba.size() == rgba.size() && kept->rgba[5] == 200);

    check_refused_overlay_images(api, mod, image);

    // A later interface's longer struct is read up to what this one knows; nearest sampling.
    const struct Later {
        openrac_overlay_image image;  // The part this interface knows.
        std::uint64_t more;           // A later interface's field, never read.
    } later{{sizeof(Later), 1, 1, rgba.data(), 0}, 7};

    const int nearest = api.overlay_image_create(mod, &later.image);

    CHECK(nearest > id && !images::find(nearest)->smooth);

    // Only its owner lets a picture go, once.
    CHECK(api.overlay_image_destroy(mod2, id) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.overlay_image_destroy(mod, id) == OPENRAC_HOOK_OK);
    CHECK(api.overlay_image_destroy(mod, id) == OPENRAC_HOOK_UNKNOWN);
    CHECK(images::find(id) == nullptr && kept->rgba[5] == 200);

    // The rest go with the mod; another mod's stay.
    const int others = api.overlay_image_create(mod2, &image);

    CHECK(others > 0);
    mods::drop_figures(mod);
    CHECK(images::find(nearest) == nullptr && images::find(others) != nullptr);
    mods::drop_figures(mod2);
    CHECK(images::count() == 0);
    mods::reset();
}

// What the host was asked of the pads' motors (interface 1.37): "<mod> <port> <small> <large>",
// "drop <mod>", "drop all"; the mods are named a and b.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read them
std::vector<std::string> g_motor_calls;
// The two mods' handles, so the host's calls can name them.
const void* g_motor_a = nullptr;
const void* g_motor_b = nullptr;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the name of the mod `mod` in the host's calls: a, b, or all for none.
std::string motor_owner(const void* mod) {
    // The host's calls name no mod when they mean all of them.
    if (mod == nullptr) {
        return "all";
    }

    // A handle that is neither mod's is marked, so a check on it fails plainly.
    if (mod != g_motor_a && mod != g_motor_b) {
        return "?";
    }

    return mod == g_motor_a ? "a" : "b";
}

// Checks what set_motors refuses for `mod`: no mod, a port out of range, the small motor neither
// off nor on, the large one out of 0 to 255. Nothing reaches the host.
void check_refused_motors(const openrac_api& api, openrac_mod* mod) {
    // Refused: no mod, a port out of range, the small motor neither off nor on, the large one out
    // of 0 to 255. Nothing reaches the host.
    CHECK(api.set_motors(nullptr, 0, 1, 100) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.set_motors(mod, -1, 1, 100) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.set_motors(mod, 2, 1, 100) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.set_motors(mod, 0, 2, 100) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.set_motors(mod, 0, -1, 100) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.set_motors(mod, 0, 1, -1) == OPENRAC_HOOK_UNKNOWN);
    CHECK(api.set_motors(mod, 0, 1, 256) == OPENRAC_HOOK_UNKNOWN);
    CHECK(g_motor_calls.empty());
    // A refused call does not make a mod one that drives motors.
    CHECK(!mods::any_mod_motors());
}

// Checks that a port without pads (a test's host, or a build without a window) refuses `mod`'s
// motors and does not count them.
void check_motors_without_pads(const fs::path& plugins, openrac_mod* mod) {
    // A port without pads (a test's host, or a build without a window): refused, and not counted.
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    g_motor_calls.clear();
    CHECK(mods::api_for_tests().set_motors(mod, 0, 1, 255) == OPENRAC_HOOK_UNKNOWN);
    CHECK(g_motor_calls.empty());
    CHECK(!mods::any_mod_motors());
    mods::reset();
}

// A mod's motors (interface 1.37, openrac_api.set_motors): what the call refuses (and then asks
// nothing of the host), the values handed to the host as they are, a run without pads, and the
// mod's motors dropped with its unload and every mod's with the mods' reset. A mod drives motors
// (mods::any_mod_motors, which shows the menu's vibration rows) from its first call the port takes,
// 0, 0 included, until its unload or the reset.
void a_mod_drives_the_motors(const fs::path& plugins) {
    write(
        plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-a", "enabled": true}]})"
    );
    int owner = 0;
    int other = 0;
    auto* mod = reinterpret_cast<openrac_mod*>(&owner);
    auto* mod2 = reinterpret_cast<openrac_mod*>(&other);

    g_motor_a = mod;
    g_motor_b = mod2;
    mods::Host h = host(plugins);

    h.motors = [](const void* m, int port, bool small_motor, std::uint8_t large_motor) {
        g_motor_calls.push_back(
            motor_owner(m) + " " + std::to_string(port) + " " + std::to_string(small_motor ? 1 : 0)
            + " " + std::to_string(large_motor)
        );
    };
    h.drop_motors = [](const void* m) {
        g_motor_calls.push_back("drop " + motor_owner(m));
    };
    CHECK(mods::load(h) == "test-a 1.0.0");
    const openrac_api& api = mods::api_for_tests();

    g_motor_calls.clear();
    CHECK(!mods::any_mod_motors());

    check_refused_motors(api, mod);

    // 0, 0 at load: the mod drives motors from now on, though nothing rumbles.
    CHECK(api.set_motors(mod, 0, 0, 0) == OPENRAC_HOOK_OK);
    CHECK(mods::any_mod_motors());

    // Taken: each mod's values reach the host as they are, the mod telling them apart.
    g_motor_calls.clear();
    CHECK(api.set_motors(mod, 0, 1, 255) == OPENRAC_HOOK_OK);
    CHECK(api.set_motors(mod2, 1, 0, 40) == OPENRAC_HOOK_OK);
    CHECK(api.set_motors(mod, 0, 0, 0) == OPENRAC_HOOK_OK);
    CHECK((g_motor_calls == std::vector<std::string>{"a 0 1 255", "b 1 0 40", "a 0 0 0"}));

    // A mod's unload stops its motors only, and while another mod drives motors the rows stay; the
    // mods' reset stops every mod's.
    g_motor_calls.clear();
    mods::drop_figures(mod);
    CHECK((g_motor_calls == std::vector<std::string>{"drop a"}));
    CHECK(mods::any_mod_motors());
    mods::drop_figures(mod2);
    CHECK(!mods::any_mod_motors());
    CHECK(api.set_motors(mod2, 1, 0, 0) == OPENRAC_HOOK_OK);
    CHECK(mods::any_mod_motors());
    g_motor_calls.clear();
    mods::reset();
    CHECK(std::find(g_motor_calls.begin(), g_motor_calls.end(), "drop all") != g_motor_calls.end());
    CHECK(!mods::any_mod_motors());

    check_motors_without_pads(plugins, mod);
}

// Interface 1.42: what mods offer each other. A service is found by name and version once its
// provider has loaded, whatever the list's order (on_mods_loaded), and goes with a provider whose
// load fails; a mod whose load fails is not called once the mods have loaded; the reset forgets them.
void mods_offer_each_other_services(const fs::path& plugins) {
    const auto has = [](int v) {
        return std::find(g_records.begin(), g_records.end(), v) != g_records.end();
    };
    const openrac_api& api = mods::api_for_tests();
    openrac_service found{};

    found.size = sizeof found;

    // The provider first: the user finds the service in its own load already.
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "settings": {"behaviour": "service_provider", "tag": 5}},
        {"id": "test-b", "settings": {"behaviour": "service_user"}}]})");
    g_records.clear();
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0, test-b 1.0.0");
    CHECK(has(15000) && has(15010 + 4) && !has(15020) && !has(15022));
    CHECK(std::count(g_records.begin(), g_records.end(), 15021) == 6);
    CHECK(has(15300) && has(15311));
    // Once every mod has loaded: add(10) with test-a's tag 5, version 3 asked of a version 2 (the
    // version told, no table), an unknown name, both mods listed, nothing more taken.
    CHECK(has(15115) && has(15202) && has(15217) && has(15221) && has(15232));
    CHECK(has(15243) && has(15253));
    CHECK(api.service_find(nullptr, "test-a/adder", 2, &found) == OPENRAC_OK);
    CHECK(found.version == 2 && found.table_size == 2 * sizeof(void*) && found.table != nullptr);
    CHECK(found.provider != nullptr && std::string(found.provider) == "test-a");
    CHECK(api.service_find(nullptr, nullptr, 1, &found) == OPENRAC_E_UNKNOWN);
    CHECK(found.table == nullptr && found.provider == nullptr && found.size == sizeof found);
    CHECK(api.service_find(nullptr, "test-a/adder", 1, nullptr) == OPENRAC_E_UNKNOWN);
    CHECK(api.service_find(nullptr, "test-b/late", 1, &found) == OPENRAC_E_UNKNOWN);
    mods::reset();
    CHECK(api.service_find(nullptr, "test-a/adder", 1, &found) == OPENRAC_E_UNKNOWN);

    // The user first: not there in its load, there once every mod has loaded.
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-b", "settings": {"behaviour": "service_user"}},
        {"id": "test-a", "settings": {"behaviour": "service_provider", "tag": 5}}]})");
    g_records.clear();
    CHECK(mods::load(host(plugins)) == "test-b 1.0.0, test-a 1.0.0");
    CHECK(has(15301) && !has(15300) && has(15115) && has(15232));
    mods::reset();

    // A provider whose load fails takes its service with it.
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "settings": {"behaviour": "service_provider", "tag": 99}},
        {"id": "test-b", "settings": {"behaviour": "service_user"}}]})");
    g_records.clear();
    CHECK(mods::load(host(plugins)) == "test-b 1.0.0 (1 not loaded: plugins/status.json)");
    CHECK(has(15000) && has(15301) && has(15199) && !has(15115) && has(15231));
    CHECK(api.service_find(nullptr, "test-a/adder", 1, &found) == OPENRAC_E_UNKNOWN);
    mods::reset();

    // A user whose load fails is not called.
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "settings": {"behaviour": "service_provider", "tag": 5}},
        {"id": "test-b", "settings": {"behaviour": "service_user", "tag": 99}}]})");
    g_records.clear();
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0 (1 not loaded: plugins/status.json)");
    CHECK(has(15300) && !has(15115) && !has(15199));
    mods::reset();
}

// undo() drops these registrations before closing a refused mod's library.
// Use resident callbacks here so a missed cleanup is reported instead of jumping
// into unmapped DLL code when the next vendor camera event arrives.
void dropped_mod_watchers_are_not_called() {
    mods::reset_play();
    openrac_api api{};

    mods::fill_play_api(api, &kPlay, {});
    int owner = 0;
    int other = 0;
    int camera_calls = 0;
    int metal_calls = 0;
    auto* mod = reinterpret_cast<openrac_mod*>(&owner);
    auto* another = reinterpret_cast<openrac_mod*>(&other);

    auto camera = [](void* user, int, int) {
        ++*static_cast<int*>(user);
    };
    auto metal = [](void* user, int, int) {
        ++*static_cast<int*>(user);
        return 0;
    };
    mods::play_loading(mod);
    CHECK(api.on_camera_script(mod, camera, &camera_calls) == OPENRAC_HOOK_OK);
    CHECK(api.on_metal_detect(mod, metal, &metal_calls) == OPENRAC_HOOK_OK);
    CHECK(api.camera_script_play(mod, 737) == OPENRAC_HOOK_OK);
    mods::play_loading(nullptr);
    mods::drop_figures(another);
    CHECK(api.camera_script_play(another, 737) == OPENRAC_HOOK_UNKNOWN);
    g_script_events = 1;
    mods::play_update();
    CHECK(camera_calls == 1);
    CHECK(openrac_game_metal_detect(1, 2) == 0 && metal_calls == 1);
    mods::drop_figures(mod);
    CHECK(api.camera_script_play(another, 737) == OPENRAC_HOOK_OK);
    g_script_events = 1;
    mods::play_update();
    CHECK(camera_calls == 1);
    CHECK(openrac_game_metal_detect == nullptr || openrac_game_metal_detect(1, 2) == 1);
    CHECK(metal_calls == 1);
    mods::play_loading(another);
    CHECK(api.on_camera_script(another, camera, &camera_calls) == OPENRAC_HOOK_OK);
    CHECK(api.on_metal_detect(another, metal, &metal_calls) == OPENRAC_HOOK_OK);
    mods::reset_play();
}

// Checks that a mod refused after its library opened leaves no world or camera watchers behind.
void refused_library_leaves_no_watchers(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-a", "settings": {"behaviour": "world"}},
        {"id": "test-b", "settings": {"behaviour": "z_watchers_fail"}}]})");
    auto h = host(plugins);

    h.play = &kPlay;
    mods::load(h);
    CHECK(status_of(plugins, "test-a").first == "loaded");
    CHECK(status_of(plugins, "test-b").second == "the world gate is already taken");
    g_records.clear();
    g_script_events = 1;
    // test-b's DLL has been closed. Neither event may enter its old code.
    mods::play_update();
    CHECK(openrac_game_metal_detect == nullptr || openrac_game_metal_detect(1, 2) == 1);
    CHECK(g_records.empty());
    mods::reset();
}

// Interface 1.33: the installed games' data folders (<games root>/<game>/data, the launcher's layout)
// and the manifest's "reads_games". The own game's folder is the host's data.
void installed_games_and_their_folders(const fs::path& dir) {
    const fs::path active = dir / "games-active";

    fs::create_directories(active / "rac1" / "data" / "iso_data");
    fs::create_directories(active / "rac2" / "data" / "port" / "ntsc");
    fs::create_directories(active / "rac3" / "data");  // not extracted: not installed
    fs::create_directories(active / "bad.name" / "data" / "iso_data");  // not a game id
    fs::create_directories(active / "rac4" / "iso_data");               // no data folder

    CHECK(mods::valid_game_id("rac2") && mods::valid_game_id("rac-2"));
    CHECK(!mods::valid_game_id("") && !mods::valid_game_id("../up") && !mods::valid_game_id("a b"));
    CHECK(!mods::valid_game_id(std::string(33, 'a')) && !mods::valid_game_id("bad.name"));

    mods::Host h = host(dir / "plugins");

    h.game = "rac1";
    h.data = active / "rac1" / "data";
    h.games_root = active;
    CHECK(mods::game_data_folder(h, "rac2") == active / "rac2" / "data");
    CHECK(mods::game_data_folder(h, "../up").empty());
    CHECK(mods::game_data_folder(h, "rac1") == h.data);
    CHECK(
        mods::holds_game_data(active / "rac2" / "data")
        && !mods::holds_game_data(active / "rac3" / "data")
    );

    const std::string base =
        R"({"format": 2, "id": "test-a", "name": "Test", "version": "1.0.0", "api": "1.33", "games": {"rac1": ["pal"]}, "reads_games": )";
    mods::Manifest m;
    std::string error;

    CHECK(mods::parse_manifest(base + R"(["rac1", "rac2"]})", m, error));
    CHECK((m.reads_games == std::vector<std::string>{"rac1", "rac2"}));
    CHECK(
        mods::parse_manifest(
            R"({"format": 2, "id": "test-a", "name": "Test", "version": "1.0.0", "games": {"rac1": ["pal"]}})",
            m,
            error
        )
    );
    CHECK(m.reads_games.empty());
    CHECK(
        !mods::parse_manifest(base + R"("rac2"})", m, error)
        && error.find("reads_games") != std::string::npos
    );
    CHECK(!mods::parse_manifest(base + R"(["../up"]})", m, error));
    CHECK(!mods::parse_manifest(base + R"([3]})", m, error));
}

// What the world-call built-in's overlay saw: whether it asks to draw, and how often it drew.
struct BuiltInWatch {
    bool overlay_active = false;  // Whether the built-in asks to draw over the level.
    int overlay_calls = 0;        // How often its overlay callback ran.
};

// Returns the world-call built-in's watch, which its captureless callbacks reach through here.
BuiltInWatch& built_in_watch() {
    static BuiltInWatch watch;

    return watch;
}

// Returns a built-in mod that asks for the game's moby updates, a frame callback and an overlay
// that draws only while built_in_watch() says it is active.
mods::BuiltIn world_call_built_in() {
    static constexpr char kManifest[] = R"({"format": 2, "id": "test-built-in", "name": "Built in",
        "version": "1.0.0", "author": "t", "description": "t", "license": "MIT", "api": "1.35",
        "multiplayer": "solo", "games": {"test": ["one"]}})";
    return mods::BuiltIn{
        kManifest,
        [](openrac_mod_info* info) {
            info->api_major = OPENRAC_MOD_API_MAJOR;
            info->api_minor = 35;
            info->id = "test-built-in";
            info->version = "1.0.0";
        },
        [](const openrac_api* api, openrac_mod* mod) {
            CHECK(
                api->on_moby_update(
                    mod, [](void*, int, int) { return 0; }, nullptr
                )
                == OPENRAC_HOOK_OK
            );
            CHECK(api->on_frame(mod, [](void*) {}, nullptr) == OPENRAC_HOOK_OK);
            CHECK(
                api->on_overlay(
                    mod,
                    [](void*, const openrac_overlay*) { ++built_in_watch().overlay_calls; },
                    nullptr
                )
                == OPENRAC_HOOK_OK
            );
            mods::set_builtin_overlay_activity(mod, [] { return built_in_watch().overlay_active; });
            return 0;
        },
    };
}

// Checks that the built-in's overlay is asked for, and runs, only while it says it is active.
void check_the_built_in_overlay() {
    openrac_overlay overlay{};

    overlay.phase = OPENRAC_OVERLAY_PLAYING;
    CHECK(!mods::overlay_wanted(overlay.phase));
    mods::run_overlays(overlay);
    CHECK(built_in_watch().overlay_calls == 0);
    built_in_watch().overlay_active = true;
    CHECK(mods::overlay_wanted(overlay.phase));
    mods::run_overlays(overlay);
    CHECK(built_in_watch().overlay_calls == 1);
}

// A mod built into the program asks the game's calls into the world only on a level its pack holds
// files for: on the game's own levels the game never calls it.
void a_built_in_world_call_wakes_only_on_its_levels(const fs::path& plugins, const fs::path& dir) {
    static fs::path pack;
    static std::string pack_text;

    pack = dir / "built-in-pack";
    pack_text = pack.string();
    fs::remove_all(pack);
    fs::create_directories(pack);
    write(plugins / "plugins.json", R"({"format": 1, "mods": []})");
    mods::Host h = host(plugins);
    static const openrac_game_play play = kPlay;

    h.play = &play;
    h.cards = dir / "cards";
    h.pack_folder = [] {
        return pack_text.c_str();
    };
    h.built_ins = {world_call_built_in()};
    g_phase = OPENRAC_GAME_PHASE_PLAYING;
    g_loads = 1;
    reset_world();
    mods::load(h);
    check_the_built_in_overlay();

    CHECK(openrac_game_moby_update == nullptr);
    mods::frame();
    CHECK(openrac_game_moby_update == nullptr);  // level 2 of the game: no folder in the pack
    fs::create_directories(pack / "level_02");
    g_loads = 2;
    mods::frame();
    CHECK(openrac_game_moby_update != nullptr);
    fs::remove_all(pack / "level_02");
    g_loads = 3;
    mods::frame();
    CHECK(openrac_game_moby_update == nullptr);
    mods::unload();
}

namespace {

// ---- Characterisation of the loader before the conventions pass ----
//
// The tests below pin today's status.json, the list the port writes back, the built-in mods and
// the line load returns, as read from mods.cpp before its long functions are split
// (CODING_CONVENTIONS.md, section 24.2). An expected text is the loader's own layout, written out by
// hand from its format strings.

// The status.json the loader writes for the test's host, `mods` being the lines of its mods (with
// their commas), empty for none.
std::string status_text(const std::string& mods) {
    return std::format(
        "{{\n  \"format\": 1,\n  \"time\": \"2026-10-21T00:00:00+00:00\",\n"
        "  \"game\": \"test\", \"version\": \"one\", \"platform\": \"{}\",\n"
        "  \"api\": \"{}.{}\", \"openrac\": \"0.0.0\",\n  \"purist\": false,\n"
        "  \"mods\": [{}],\n  \"hook_points\": [\"Test_Add\"]\n}}\n",
        mods::platform_key(),
        OPENRAC_MOD_API_MAJOR,
        OPENRAC_MOD_API_MINOR,
        mods.empty() ? "" : "\n" + mods + "\n  "
    );
}

// status.json lists each mod of the list in its order: a loaded one with its hooks, a refused one
// with its reason and no version when its manifest did not read; the hook points follow.
void test_status_json_is_written_in_its_layout(const fs::path& plugins) {
    // The test before ends with unload, which keeps its built-in loaded: reset starts from none.
    mods::reset();
    install(plugins, "a", OPENRAC_TEST_MOD_A, "1.19", R"("requires": [{"id": "test-b"}],)");
    write(plugins / "test-d" / "openrac-mod.json", R"({"format": 3})");
    write(plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-b"}, {"id": "test-a"},
        {"id": "test-c"}, {"id": "test-d"}, {"id": "test-e", "enabled": false}]})");
    // Two not loaded: test-c and test-d; test-e is off and not written.
    CHECK(
        mods::load(host(plugins))
        == "test-b 1.0.0, test-a 1.0.0 (2 not loaded: plugins/status.json)"
    );
    const std::string want = status_text(
        R"x(    {"id": "test-b", "version": "1.0.0", "state": "loaded", "hooks": ["Test_Add"]},
    {"id": "test-a", "version": "1.0.0", "state": "loaded", "hooks": ["Test_Add"]},
    {"id": "test-c", "state": "refused", "reason": "it is not installed (no openrac-mod.json in its folder)"},
    {"id": "test-d", "state": "refused", "reason": "its openrac-mod.json: format 3 is not known to this OpenRAC (it reads 2): update OpenRAC"})x"
    );
    const std::string got = read(plugins / "status.json");

    CHECK(got == want);

    // A mismatch prints the file, for the reader of the test's output.
    if (got != want) {
        std::fprintf(stderr, "status.json:\n%s\nwanted:\n%s\n", got.c_str(), want.c_str());
    }

    CHECK(!fs::exists(plugins / "status.json.tmp"));
    mods::reset();
    fs::remove_all(plugins / "test-d");
    install(plugins, "a", OPENRAC_TEST_MOD_A);
}

// A mod that passed the plan and failed its load refuses, after it, the mods that require it.
void test_a_failed_requirement_refuses_its_dependants(const fs::path& plugins) {
    install(plugins, "a", OPENRAC_TEST_MOD_A, "1.19", R"("requires": [{"id": "test-b"}],)");
    write(plugins / "plugins.json", R"({"format": 1, "mods": [
        {"id": "test-b", "settings": {"behaviour": "fail"}}, {"id": "test-a"}]})");
    CHECK(mods::load(host(plugins)) == "none (2 not loaded: plugins/status.json)");
    CHECK(
        (status_of(plugins, "test-b")
         == std::pair<std::string, std::string>{"failed", "this mod refuses on purpose"})
    );
    CHECK(
        (status_of(plugins, "test-a")
         == std::pair<std::string, std::string>{"refused", "needs mod test-b, which did not load"})
    );
    CHECK(mods::loaded_count() == 0);
    mods::reset();
    install(plugins, "a", OPENRAC_TEST_MOD_A);
}

// A list with no mods on gets a status.json with none; a list that is no JSON, or no list, gets
// none written; each load says "none".
void test_lists_with_nothing_to_load(const fs::path& plugins) {
    const std::string empty = status_text("");

    write(plugins / "plugins.json", R"({"format": 1, "mods": []})");
    fs::remove(plugins / "status.json");
    CHECK(mods::load(host(plugins)) == "none");
    CHECK(read(plugins / "status.json") == empty);
    mods::reset();
    write(
        plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-a", "enabled": false}]})"
    );
    fs::remove(plugins / "status.json");
    CHECK(mods::load(host(plugins)) == "none");
    CHECK(read(plugins / "status.json") == empty);
    mods::reset();
    write(plugins / "plugins.json", "not json");
    fs::remove(plugins / "status.json");
    CHECK(mods::load(host(plugins)) == "none");
    CHECK(!fs::exists(plugins / "status.json"));
    mods::reset();
}

// The list the port writes back when a mod sets its own setting: members by key, two spaces a
// level, empty arrays and objects on one line, whole numbers without a fraction, the second entry
// of the mod as it was, and a newline at the end.
void test_the_list_is_written_back_in_its_layout(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "extra": "x", "mods": [
        {"id": "test-a", "settings": {"behaviour": "keep", "zz": [1, 2.5, null, "q\"", {}, []]},
         "note": {"n": -3, "big": 1e20}, "enabled": true},
        {"id": "test-a", "settings": {"tag": 5}}]})");
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    // The mod set "tag" to 42 and "jump" to KeyW,ArrowUp (mod_loader_test_mod.c, "keep"); 1e20 is
    // written as std::format writes it.
    const std::string want = R"({
  "extra": "x",
  "format": 1,
  "mods": [
    {
      "enabled": true,
      "id": "test-a",
      "note": {
        "big": 1e+20,
        "n": -3
      },
      "settings": {
        "behaviour": "keep",
        "jump": "KeyW,ArrowUp",
        "tag": 42,
        "zz": [
          1,
          2.5,
          null,
          "q\"",
          {},
          []
        ]
      }
    },
    {
      "id": "test-a",
      "settings": {
        "tag": 5
      }
    }
  ]
}
)";
    const std::string got = read(plugins / "plugins.json");

    CHECK(got == want);

    // A mismatch prints the file.
    if (got != want) {
        std::fprintf(stderr, "plugins.json:\n%s\n", got.c_str());
    }

    mods::reset();
}

// What the built-in mods' code reports, and what the program was asked to keep.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): C callbacks read them
int g_built_in_heard = 0;
std::vector<std::string> g_built_in_kept;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// A built-in for the test's disc and another game, with a setting for the other game only and a
// preset naming it.
constexpr char kBuiltInManifest[] = R"({"format": 2, "id": "test-built", "name": "Built",
    "version": "2.1.0", "games": {"test": ["one"], "other": ["x"]},
    "settings": [{"key": "on", "name": "On", "type": "bool", "default": false},
                 {"key": "trace", "name": "Trace", "type": "bool", "default": false},
                 {"key": "count", "name": "Count", "type": "int", "default": 1, "min": 0, "max": 9},
                 {"key": "speed", "name": "Speed", "type": "float", "default": 1.0, "min": 0.5, "max": 2},
                 {"key": "mode", "name": "Mode", "type": "choice", "default": "a",
                  "choices": [{"value": "a", "name": "A"}, {"value": "b", "name": "B"}]},
                 {"key": "far", "name": "Far", "type": "int", "default": 4, "games": ["other"]}],
    "presets": [{"id": "fast", "name": "Fast", "values": {"speed": 2.0, "far": 5}}]})";

// A built-in whose code names `id` and whose load returns `result`, hearing its settings. Each
// `slot` keeps its own id and result, so the five built-ins below have five pairs of functions.
template <int Slot>
mods::BuiltIn built_in(std::string_view manifest, const char* id, int result = 0) {
    static const char* s_id = nullptr;
    static int s_result = 0;

    s_id = id;
    s_result = result;
    return mods::BuiltIn{
        manifest,
        [](openrac_mod_info* info) {
            info->api_major = OPENRAC_MOD_API_MAJOR;
            info->api_minor = OPENRAC_MOD_API_MINOR;
            info->id = s_id;
            info->version = "2.1.0";
        },
        [](const openrac_api* api, openrac_mod* mod) {
            api->on_settings(mod, [](void*) { ++g_built_in_heard; }, nullptr);
            return s_result;
        },
    };
}

// The test's host with the built-in, the others that do not load, and the program's values.
mods::Host built_in_host(const fs::path& plugins) {
    mods::Host h = host(plugins);

    h.built_ins = {
        built_in<0>(kBuiltInManifest, "test-built"),
        // Another disc's, a manifest that does not read, code of another id, a load that fails.
        built_in<1>(
            R"({"format": 2, "id": "test-two", "name": "T", "version": "1.0.0", "games": {"test": ["two"]}})",
            "test-two"
        ),
        built_in<2>("{}", "test-broken"),
        built_in<3>(
            R"({"format": 2, "id": "test-other", "name": "T", "version": "1.0.0", "games": {"test": ["one"]}})",
            "test-built"
        ),
        built_in<4>(
            R"({"format": 2, "id": "test-failing", "name": "T", "version": "1.0.0", "games": {"test": ["one"]}})",
            "test-failing",
            3
        ),
    };
    h.built_in_settings = {
        {"test-built",
         {{"on", "1"},
          {"trace", "yes"},
          {"count", "7"},
          {"speed", "fast"},
          {"mode", "b"},
          {"far", "6"},
          {"ghost", "1"}}},
    };
    h.built_in_write = [](const std::string& id, const std::string& key, const std::string& text) {
        g_built_in_kept.push_back(id + " " + key + " " + text);
    };

    return h;
}

// Built-ins load before the list, each for its own discs; a list entry of a built-in's id is
// refused; the program's text values are read by type, a bad one left at its default.
void test_built_ins_load_before_the_list(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [{"id": "test-built"}]})");
    CHECK(
        mods::load(built_in_host(plugins))
        == "test-built 2.1.0 (built in) (1 not loaded: plugins/status.json)"
    );
    CHECK(
        (status_of(plugins, "test-built")
         == std::pair<std::string, std::string>{"refused", "it is built into OpenRAC now"})
    );
    CHECK(mods::loaded("test-built") && mods::loaded_count() == 1);
    CHECK(
        !mods::loaded("test-two") && !mods::loaded("test-other") && !mods::loaded("test-failing")
    );
    // "1" is on; "yes" is no bool's text; "fast" no number's; "far" is another game's.
    CHECK(mods::built_in_setting("test-built", "on").value.b);
    CHECK(!mods::built_in_setting("test-built", "trace").value.b);
    CHECK(mods::built_in_setting("test-built", "count").value.i == 7);
    CHECK(mods::built_in_setting("test-built", "speed").value.f == 1.0);
    CHECK(mods::built_in_setting("test-built", "mode").value.s == "b");
    CHECK(mods::built_in_setting("test-built", "far").spec == nullptr);
    CHECK(mods::built_in_setting("test-none", "on").spec == nullptr);
    const auto settings = mods::built_in_settings("test-built");

    CHECK(settings.size() == 5 && settings[0]->key == "on" && settings[4]->key == "mode");
    // The preset keeps only its value of a setting for this game.
    const auto presets = mods::built_in_presets("test-built");

    CHECK(presets.size() == 1 && presets[0].id == "fast" && presets[0].values.size() == 1);
    CHECK(presets[0].values[0].first == "speed" && presets[0].values[0].second.f == 2.0);
    CHECK(
        mods::built_in_presets("test-none").empty() && mods::built_in_settings("test-none").empty()
    );
    mods::reset();
    CHECK(mods::built_in_settings("test-built").empty() && !mods::loaded("test-built"));
}

// The port's menu sets a built-in's setting: checked as a mod's own set, the mod told, and the
// value's text handed to the program.
void test_a_built_in_setting_is_set_and_kept(const fs::path& plugins) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": []})");
    CHECK(mods::load(built_in_host(plugins)) == "test-built 2.1.0 (built in)");
    g_built_in_heard = 0;
    g_built_in_kept.clear();
    CHECK(mods::set_built_in_setting("test-built", "count", "8"));
    CHECK(mods::set_built_in_setting("test-built", "speed", "1.25"));
    CHECK(mods::set_built_in_setting("test-built", "mode", R"("a")"));
    CHECK(mods::set_built_in_setting("test-built", "on", "false"));
    // Above its max, not an int, another game's, no such key, no such built-in.
    CHECK(!mods::set_built_in_setting("test-built", "count", "10"));
    CHECK(!mods::set_built_in_setting("test-built", "count", "1.5"));
    CHECK(!mods::set_built_in_setting("test-built", "far", "5"));
    CHECK(!mods::set_built_in_setting("test-built", "nope", "1"));
    CHECK(!mods::set_built_in_setting("test-none", "count", "1"));
    CHECK(mods::built_in_setting("test-built", "count").value.i == 8);
    // Four sets heard, and kept as setting_text writes them.
    CHECK(g_built_in_heard == 4);
    CHECK(
        (g_built_in_kept
         == std::vector<std::string>{
             "test-built count 8",
             "test-built speed 1.25",
             "test-built mode a",
             "test-built on false"
         })
    );
    mods::reset();
}

// Built-ins load in purist mode and with no list, where status.json is written with no mods only
// when the run has a list's folder and is not purist.
void test_built_ins_load_without_a_list(const fs::path& plugins) {
    mods::Host h = built_in_host(plugins);

    h.purist = true;
    fs::remove(plugins / "status.json");
    CHECK(mods::load(h) == "test-built 2.1.0 (built in)");
    CHECK(!fs::exists(plugins / "status.json"));
    mods::reset();
    h = built_in_host(plugins);
    h.list = plugins / "missing.json";
    CHECK(mods::load(h) == "test-built 2.1.0 (built in)");
    CHECK(read(plugins / "status.json") == status_text(""));
    // The snapshot calls refuse outside a tick boundary, and the test's game has no snapshot.
    std::array<unsigned char, 8> bytes{};

    CHECK(mods::api_for_tests().savestate_size() == 0);
    CHECK(mods::api_for_tests().savestate_load(bytes.data(), bytes.size()) == -1);
    mods::reset();
}

// Installs test-a and test-b into `plugins` and registers the function the mods find by name.
void set_up(const fs::path& plugins) {
    install(plugins, "a", OPENRAC_TEST_MOD_A);
    install(plugins, "b", OPENRAC_TEST_MOD_B);
    static const openrac_fn_entry functions[] = {
        {0x00100100u, reinterpret_cast<openrac_host_fn>(test_record), "Test_Record"},
        {0x00100200u, reinterpret_cast<openrac_host_fn>(test_share), "Test_Share"},
    };
    openrac_guest_register(OPENRAC_OVERLAY_EXE, functions, 2);
}

// Runs the tests of loading, the call table, settings, input, views, menus, saves and the pack.
void run_the_load_and_call_tests(const fs::path& plugins, const fs::path& dir) {
    two_mods_chain_in_load_order(plugins);
    a_hook_point_is_called_as_the_game_calls_it(plugins);
    every_call_of_the_table_is_filled(plugins);
    menu_options_follow_the_newest_call(plugins);
    a_mod_that_fails_is_taken_back(plugins);
    refused_before_opening(plugins);
    purist_and_no_list(plugins);
    a_library_of_another_id(plugins);
    an_installed_launchers_layout(dir);
    an_old_name_still_binds(plugins);
    input_reaches_the_mod(plugins);
    views_reach_the_host(plugins);
    native_vulkan_access_requires_a_declaration(plugins);
    a_menu_page_draws_through_the_host(plugins);
    a_mod_provides_a_desktop_menu(plugins);
    a_party_reads_the_mods(plugins);
    a_mod_sets_its_own_settings(plugins);
    a_mod_sets_another_mods_settings(plugins);
    a_mod_draws_the_menu_rows(plugins);
    a_mods_data_goes_with_the_saves(plugins, dir);
    a_mod_asks_the_games_collision(plugins);
    the_1_14_calls_answer_unknown_without_a_game(plugins);
    a_party_reads_the_data_packs(plugins);
    a_mod_copies_and_knows_the_key(plugins);
    a_mod_draws_over_the_level(plugins, dir);
    only_a_mod_codes_link_opens(plugins);
    rac2_callback_only_native_mod(plugins);
    the_tick_boundary_reaches_the_mod(plugins);
    game_ui_pages_reach_the_front_end(plugins);
}

// Runs the tests of play, the world, motion, scenes, pictures, motors, services and the lists.
void run_the_game_and_list_tests(const fs::path& plugins, const fs::path& dir) {
    play_reaches_the_game(plugins, dir);
    the_world_reaches_the_game(plugins, dir);
    motion_reaches_the_game(plugins, dir);
    a_scene_reaches_the_game(plugins);
    a_mod_reads_the_pack(plugins, dir);
    a_mod_for_1_5_still_loads(plugins);
    a_library_others_can_change_is_refused(plugins);
    a_mod_gives_sharper_cells(plugins);
    a_mod_keeps_overlay_pictures(plugins);
    a_mod_drives_the_motors(plugins);
    mods_offer_each_other_services(plugins);
    dropped_mod_watchers_are_not_called();
    refused_library_leaves_no_watchers(plugins);
    a_built_in_world_call_wakes_only_on_its_levels(plugins, dir);
    installed_games_and_their_folders(dir);
    test_status_json_is_written_in_its_layout(plugins);
    test_a_failed_requirement_refuses_its_dependants(plugins);
    test_lists_with_nothing_to_load(plugins);
    test_the_list_is_written_back_in_its_layout(plugins);
    test_built_ins_load_before_the_list(plugins);
    test_a_built_in_setting_is_set_and_kept(plugins);
    test_built_ins_load_without_a_list(plugins);
}

}  // namespace

// Installs the two test mods in a temporary folder and runs the tests in order.
// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it as a failure
int main() {
    const fs::path dir =
        fs::temp_directory_path() / ("openrac_mod_loader_test_" + std::to_string(std::rand()));
    fs::remove_all(dir);
    const fs::path plugins = dir / "plugins";

    set_up(plugins);
    run_the_load_and_call_tests(plugins, dir);
    run_the_game_and_list_tests(plugins, dir);
    std::error_code e;

    fs::remove_all(dir, e);

    return test::result();
}
