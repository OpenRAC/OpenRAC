// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Script mods (game/common/mod_scripts.h, docs/port/MODS.md section 11) through the real loader,
// with a game of the test's own: two hook points written as hostgen's hooks.c writes them, its
// binding generated from tests/script_binding_test.json (script_binding_test.c), and the native test
// mod of mod_loader_test (mod_loader_test_mod.c) beside the scripts. The sandbox, the budget, an
// error attributed to its mod with the original still run, one chain shared with a native mod in
// both orders, before and after, the pad's report, the fields, require(), the installed launcher's
// layout, and no Luau state while no script mod is on. The test_ functions are characterisation
// tests written before the conventions refactor of mod_scripts.cpp: they pin what a script sees
// today (a hook's result, the chain's order, hook refusals, set_setting, the field tree, the load),
// odd behaviour included, from mod_scripts.h, the test binding and the code as it is.

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "button_labels.h"
#include "check.h"
#include "common/json.h"
#include "mod_manifest.h"
#include "mod_scripts.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/memory.h"
#include "openrac/script_binding.h"

// mod_play.cpp asks the game for its play host (pickup_animation); there is no game here.
//
// The host the game would give; none here.
extern "C" {
const openrac_game_play* openrac_game_play_host = nullptr;
}

namespace fs = std::filesystem;
using namespace openrac;

namespace {

// The hook points, as hooks.c writes them.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a slot the loader writes
void* g_slot_add = nullptr;

// The game's own Test_Add: one more than `x`.
int add_game(int x) {
    return x + 1;
}

// Calls Test_Add as the game would: through its slot when a hook is in it.
int add(int x) {
    // A hook in the slot runs in the game's place.
    if (g_slot_add != nullptr) {
        return reinterpret_cast<int (*)(int)>(g_slot_add)(x);
    }

    return add_game(x);
}

// Test_Scale's slot.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a slot the loader writes
void* g_slot_scale = nullptr;

// The game's own Test_Scale: `x` times `by`.
float scale_game(float x, unsigned by) {
    return x * static_cast<float>(by);
}

// Calls Test_Scale as the game would: through its slot when a hook is in it.
float scale(float x, unsigned by) {
    // A hook in the slot runs in the game's place.
    if (g_slot_scale != nullptr) {
        return reinterpret_cast<float (*)(float, unsigned)>(g_slot_scale)(x, by);
    }

    return scale_game(x, by);
}

// The game's two hook points, as hooks.c lists them.
const mods::HookPoint kHooks[] = {
    {"Test_Add", "func_00100000", "i32(i32)", &g_slot_add, reinterpret_cast<void*>(add_game)},
    {"Test_Scale",
     "func_00100100",
     "f32(f32,u32)",
     &g_slot_scale,
     reinterpret_cast<void*>(scale_game)},
};

// The pad hook the loader installs; the test calls it as the game reads a pad.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a slot the loader writes
void (*g_pad_hook)(int, unsigned char*, int) = nullptr;

// Writes `text` to `path`, making its folders.
void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// Returns the whole of the file at `path`; empty when there is none.
std::string read(const fs::path& path) {
    const std::ifstream in(path, std::ios::binary);
    std::stringstream s;

    s << in.rdbuf();
    return s.str();
}

// Returns the native mod's library file name on this platform.
const char* library_name() {
#if defined(_WIN32)
    return "test.dll";
#elif defined(__APPLE__)
    return "libtest.dylib";
#else
    return "libtest.so";
#endif
}

// A script mod: its manifest and its files (name -> text).
void install_script(
    const fs::path& plugins,
    const std::string& id,
    const std::vector<std::pair<std::string, std::string>>& files,
    const std::string& settings = "",
    const std::string& games = R"(["one"])"
) {
    const fs::path dir = plugins / id;

    fs::remove_all(dir);
    std::string scripts;

    // Each file is written; only the top-level ones are the manifest's scripts.
    for (const auto& [name, text] : files) {
        write(dir / name, text);

        // A file in a subfolder is for require(), not a script.
        if (name.find('/') == std::string::npos) {
            scripts += (scripts.empty() ? "\"" : ", \"") + name + "\"";
        }
    }

    write(
        dir / "openrac-mod.json",
        R"({"format": 2, "id": ")" + id + R"(", "name": "Script", "version": "1.0.0",
        "type": "script", "api": "1.1", "scripts": [)"
            + scripts + R"(], "games": {"test": )" + games + R"(},
        "hooks": ["Test_Add", "Test_Scale"], "settings": [)"
            + settings + "]}"
    );
}

// The native test mod (mod_loader_test_mod.c), as test-a.
void install_native(const fs::path& plugins) {
    const fs::path dir = plugins / "test-a";

    fs::create_directories(dir / "lib");
    fs::copy_file(
        OPENRAC_TEST_MOD_A, dir / "lib" / library_name(), fs::copy_options::overwrite_existing
    );
    write(
        dir / "openrac-mod.json",
        R"({"format": 2, "id": "test-a", "name": "Test", "version": "1.0.0",
        "api": "1.19", "games": {"test": ["one"]}, "hooks": ["Test_Add"],
        "plugin": {")"
            + std::string(mods::platform_key()) + R"(": "lib/)" + library_name() + R"("},
        "settings": [{"key": "tag", "name": "Tag", "type": "int", "default": 0},
                     {"key": "behaviour", "name": "Behaviour", "type": "choice", "default": "ok",
                      "choices": [{"value": "ok", "name": "OK"}, {"value": "fail", "name": "Fail"}]}]})"
    );
}

// Writes the mod list with the entries `mods_json`.
void list(const fs::path& plugins, const std::string& mods_json) {
    write(plugins / "plugins.json", R"({"format": 1, "mods": [)" + mods_json + "]}");
}

// Returns the host the test game gives the loader: game "test", version "one", its hooks and binding.
mods::Host host(const fs::path& plugins) {
    mods::Host h;

    h.game = "test";
    h.version = "one";
    h.openrac_version = "0.0.0";
    h.hooks = kHooks;
    h.hook_count = 2;
    h.list = plugins / "plugins.json";
    h.pad_hook = &g_pad_hook;
    h.now = "2026-10-21T00:00:00+00:00";
    h.scripts = openrac_game_script_binding();

    return h;
}

// Returns the state and reason the status file gives the mod `id`; "absent" when it has no entry.
std::pair<std::string, std::string> status_of(const fs::path& plugins, const std::string& id) {
    json::Value v;
    std::string error;

    // An unreadable status file is reported as such.
    if (!json::parse(read(plugins / "status.json"), v, error)) {
        return {"unreadable: " + error, ""};
    }

    // The mod's entry in the status file.
    for (const auto& m : v["mods"].items()) {
        // Only the entry of `id`.
        if (m["id"].string() == id) {
            return {m["state"].string(), m["reason"].is_string() ? m["reason"].string() : ""};
        }
    }

    return {"absent", ""};
}

// Returns the binding's counter field, the word at 0x00100000 of game memory.
std::int32_t counter() {
    std::int32_t v = 0;

    std::memcpy(&v, G(0x00100000u), 4);
    return v;
}

// Pins that a native mod alone makes no Luau state.
void no_script_mod_no_state(const fs::path& plugins) {
    install_native(plugins);
    list(plugins, R"({"id": "test-a", "enabled": true, "settings": {"tag": 1}})");
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0");
    CHECK(mods::scripts::state_count() == 0);
    CHECK(add(0) == 11);
    mods::reset();
}

// Pins what a script cannot reach (io, os, the loaders) and what it can.
void the_sandbox(const fs::path& plugins) {
    install_script(
        plugins,
        "sandbox",
        {{"main.luau", R"(
assert(io == nil, "io")
assert(os.execute == nil and os.getenv == nil and os.remove == nil, "os")
assert(type(os.clock()) == "number", "os.clock")
assert(loadstring == nil and getfenv == nil and setfenv == nil and load == nil and dofile == nil, "loaders")
assert(debug.info == nil and debug.traceback ~= nil, "debug")
assert(not pcall(require, "../outside"), "require outside the folder")
assert(not pcall(require, "/etc/passwd"), "require of an absolute path")
assert(not pcall(function() openrac.extra = 1 end), "openrac is read-only")
assert(not pcall(function() string.rep = nil end), "the libraries are read-only")
local util = require("lib/util")
assert(util.twice(4) == 8, "require of the mod's own file")
assert(require("lib/util") == util, "a module runs once")
openrac.log("sandbox fine on", openrac.game, openrac.version, openrac.api)
)"},
         {"lib/util.luau", "return { twice = function(x) return x * 2 end }"}}
    );
    list(plugins, R"({"id": "sandbox", "enabled": true})");
    CHECK(mods::load(host(plugins)) == "sandbox 1.0.0");
    CHECK(status_of(plugins, "sandbox").first == "loaded");

    // A failed load prints its reason.
    if (status_of(plugins, "sandbox").first != "loaded") {
        std::fprintf(stderr, "sandbox: %s\n", status_of(plugins, "sandbox").second.c_str());
    }

    CHECK(mods::scripts::state_count() == 1);
    mods::reset();
    CHECK(mods::scripts::state_count() == 0);
}

// The budget the other cases run with: they test what a script does, not how fast, and the
// default 2 ms of wall time is sometimes over by a script's first frame.
constexpr double kBudgetMs = 1000.0;

// Pins that a script past its time budget fails, at load and in a hook.
void the_budget(const fs::path& plugins) {
    mods::scripts::set_budget_ms(20.0);
    // At load: the mod does not load.
    install_script(plugins, "spin", {{"main.luau", "while true do end"}});
    list(plugins, R"({"id": "spin", "enabled": true})");
    mods::load(host(plugins));
    auto [state, reason] = status_of(plugins, "spin");
    CHECK(state == "failed");
    CHECK(reason.find("time budget") != std::string::npos);
    CHECK(g_slot_add == nullptr);
    CHECK(mods::scripts::state_count() == 0);
    mods::reset();
    // In a hook: it stops there, and the hook passes to the game from then on.
    install_script(plugins, "spin", {{"main.luau", R"(
openrac.hook("Test_Add", function(original, x)
    if x == 7 then while true do end end
    return original(x) + 100
end)
)"}});
    mods::load(host(plugins));
    CHECK(status_of(plugins, "spin").first == "loaded");
    CHECK(add(1) == 102);
    CHECK(add(7) == 8);  // stopped before its original ran: the game's runs
    const auto stopped = status_of(plugins, "spin");

    CHECK(stopped.first == "failed");
    CHECK(stopped.second.find("time budget") != std::string::npos);
    CHECK(add(1) == 2);  // falls through now
    mods::reset();
    mods::scripts::set_budget_ms(kBudgetMs);
}

// Pins that a hook's error is put on its mod and the game's original still runs.
void an_error_is_the_mods(const fs::path& plugins) {
    install_script(plugins, "broken", {{"main.luau", R"(
openrac.hook("Test_Add", function(original, x)
    local r = original(x)
    if x == 3 then error("boom at " .. x) end
    return r * 2
end)
)"}});
    list(plugins, R"({"id": "broken", "enabled": true})");
    mods::load(host(plugins));
    CHECK(add(1) == 4);
    CHECK(add(3) == 4);  // its original ran before the error: that result stands
    const auto s = status_of(plugins, "broken");

    CHECK(s.first == "failed");
    CHECK(s.second.find("boom at 3") != std::string::npos);
    CHECK(s.second.find("hook test.add") != std::string::npos);
    CHECK(add(5) == 6);
    mods::reset();
}

// Pins that script and native hooks share one chain, in load order, both ways round.
void one_chain_with_native_mods(const fs::path& plugins) {
    install_native(plugins);
    install_script(plugins, "double", {{"main.luau", R"(
openrac.hook("Test_Add", function(original, x) return original(x) * 2 end)
)"}});
    // The script loaded last runs first: double(a(game)) = ((0 + 1) * 10 + 1) * 2.
    list(
        plugins,
        R"({"id": "test-a", "enabled": true, "settings": {"tag": 1}}, {"id": "double", "enabled": true})"
    );
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0, double 1.0.0");
    CHECK(add(0) == 22);
    mods::reset();
    // The other way round: a(double(game)) = ((0 + 1) * 2) * 10 + 1.
    list(
        plugins,
        R"({"id": "double", "enabled": true}, {"id": "test-a", "enabled": true, "settings": {"tag": 1}})"
    );
    CHECK(mods::load(host(plugins)) == "double 1.0.0, test-a 1.0.0");
    CHECK(add(0) == 21);
    mods::reset();
    // Two scripts on one point, and floats: twice(half(game)).
    install_script(plugins, "half", {{"main.luau", R"(
openrac.hook("Test_Scale", function(original, x, by) return original(x, by) / 2 end)
)"}});
    install_script(plugins, "twice", {{"main.luau", R"(
openrac.hook("Test_Scale", function(original, x, by) return original(x + 1, by) * 4 end)
)"}});
    list(plugins, R"({"id": "half", "enabled": true}, {"id": "twice", "enabled": true})");
    mods::load(host(plugins));
    CHECK(scale(1.5f, 2) == 10.0f);  // twice: half(2.5, 2) * 4 = (5 / 2) * 4
    mods::reset();
    CHECK(g_slot_scale == nullptr && scale(1.5f, 2) == 3.0f);
}

// Pins before and after hooks, the pad's report and the binding's fields from a script.
void before_after_pad_fields(const fs::path& plugins) {
    std::memset(G(0x00100000u), 0, 8);
    const float value = 2.5f;

    std::memcpy(G(0x00100004u), &value, 4);
    install_script(
        plugins,
        "watch",
        {{"main.luau", R"(
openrac.before("Test_Add", function(x) openrac.fields.counter += x end)
openrac.after("Test_Add", function(x) openrac.write("i32", 0x00100008, x * 3) end)
openrac.on_pad(function(port, report)
    if port == 0 then buffer.writeu8(report, 0, buffer.readu8(report, 0) + openrac.setting("step")) end
end)
openrac.on_frame(function()
    assert(openrac.fields.nested.value == 2.5)
    assert(not pcall(function() openrac.fields.nested.value = 1 end), "read-only")
    assert(not pcall(openrac.read, "u32", 0x10000000), "outside RAM")
    openrac.fields.counter += 1000
end)
)"}},
        R"({"key": "step", "name": "Step", "type": "int", "default": 5})"
    );
    list(plugins, R"({"id": "watch", "enabled": true})");
    mods::load(host(plugins));
    CHECK(add(4) == 5);
    CHECK(counter() == 4);
    std::int32_t after = 0;

    std::memcpy(&after, G(0x00100008u), 4);
    CHECK(after == 12);
    unsigned char report[18] = {10};

    CHECK(g_pad_hook != nullptr);
    g_pad_hook(0, report, 18);
    CHECK(report[0] == 15);
    mods::frame();
    CHECK(counter() == 1004);
    CHECK(status_of(plugins, "watch").first == "loaded");
    mods::reset();
}

// The input state the host hands a script, filled in by the test.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a C callback's state
openrac_input g_input{};
// The devices the scripts took, as bits.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a C callback's state
std::uint32_t g_taken = 0;
// True once a script asked for the cursor.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a C callback's state
bool g_captured = false;

// The keyboard and mouse (interface 1.2) from a script: binds by name, the mouse, the window, the
// keyboard taken while the scripts first run, the cursor asked for.
void keyboard_and_mouse(const fs::path& plugins) {
    install_script(plugins, "kbm", {{"main.luau", R"(
openrac.take_input("keyboard")
assert(not pcall(openrac.key, "NoSuchKey"), "an unknown name is an error")
local label, kind = openrac.button_label(0x8000)
assert(label == "\x13" and kind == "playstation", "Square on the game's own icons, interface 1.31")
assert(openrac.button_label(0x8001) == nil, "two buttons are none")
openrac.on_pad(function(port, report)
    local dx, dy, wx, wy = openrac.mouse()
    local focused, captured, overlay = openrac.window()
    buffer.writeu8(report, 1, if openrac.key("KeyW") then 1 else 0)
    buffer.writeu8(report, 2, if openrac.pressed("MouseLeft") then 1 else 0)
    buffer.writeu8(report, 3, dx)
    buffer.writeu8(report, 4, if openrac.pressed("WheelDown") then 1 else 0)
    buffer.writeu8(report, 5, if focused and not overlay then 1 else 0)
    local px, py, inside = openrac.pointer()
    buffer.writeu8(report, 6, if inside then math.floor(px * 100 + 0.5) else 0)
    buffer.writeu8(report, 7, math.floor(py * 100 + 0.5))
    openrac.capture_mouse(focused)
end)
)"}});
    list(plugins, R"({"id": "kbm", "enabled": true})");
    mods::Host h = host(plugins);

    g_input = openrac_input{};
    g_input.size = sizeof g_input;
    h.input = [] {
        return static_cast<const openrac_input*>(&g_input);
    };
    h.take_input = [](std::uint32_t devices) {
        g_taken |= devices;
    };
    h.capture_mouse = [](bool capture) {
        g_captured = capture;
    };
    CHECK(mods::load(h) == "kbm 1.0.0");
    CHECK(g_taken == OPENRAC_INPUT_KEYBOARD);
    g_input.keys[26] = OPENRAC_KEY_HELD;
    g_input.mouse_pressed = OPENRAC_MOUSE_LEFT;
    g_input.mouse_dx = 9.0f;
    g_input.wheel_y = -1.0f;
    g_input.focused = 1;
    g_input.pointer_x = 0.25f;
    g_input.pointer_y = 0.5f;
    g_input.pointer_inside = 1;
    unsigned char report[18] = {0};

    g_pad_hook(0, report, 18);
    CHECK(report[1] == 1 && report[2] == 1 && report[3] == 9 && report[4] == 1 && report[5] == 1);
    CHECK(report[6] == 25 && report[7] == 50);
    CHECK(g_captured);
    mods::reset();
}

// A player's install, no checkout: ~/OpenRAC/active/<game>/data/plugins under a temporary folder,
// the list named as the launcher names it, the program started elsewhere.
void an_installed_launchers_layout(const fs::path& root) {
    const fs::path plugins = root / "home" / "OpenRAC" / "active" / "test" / "data" / "plugins";
    install_script(plugins, "plus", {{"main.luau", R"(
openrac.hook("Test_Add", function(original, x) return original(x) + 40 end)
)"}});
    list(plugins, R"({"id": "plus", "enabled": true})");
    const fs::path elsewhere = root / "somewhere-else";

    fs::create_directories(elsewhere);
    const fs::path before = fs::current_path();

    fs::current_path(elsewhere);
    CHECK(mods::load(host(plugins)) == "plus 1.0.0");
    fs::current_path(before);
    CHECK(add(1) == 42);
    CHECK(fs::is_empty(elsewhere));
    mods::reset();
}

// A hook point by its permanent id, and by a name it had before a rename (the test table's Old_Add,
// an alias of test.add): both bind to the same chain (docs/port/MODS.md, section 4).
void ids_and_old_names(const fs::path& plugins) {
    install_script(plugins, "renamed", {{"main.luau", R"(
openrac.hook("Old_Add", function(original, x) return original(x) + 100 end)
openrac.hook("test.add", function(original, x) return original(x) * 3 end)
)"}});
    list(plugins, R"({"id": "renamed", "enabled": true})");
    CHECK(mods::load(host(plugins)) == "renamed 1.0.0");
    // The later hook runs first: (x * 3 of what the earlier gives) = ((1 + 1) + 100) * 3.
    CHECK(add(1) == 306);
    CHECK(read(plugins / "status.json").find("\"test.add\"") != std::string::npos);
    mods::reset();
}

// Pins that a script mod is refused when the game has no script binding.
void refused_without_a_binding(const fs::path& plugins) {
    install_script(plugins, "plus", {{"main.luau", "openrac.log('hi')"}});
    list(plugins, R"({"id": "plus", "enabled": true})");
    mods::Host h = host(plugins);

    h.scripts = nullptr;
    mods::load(h);
    const auto s = status_of(plugins, "plus");

    CHECK(s.first == "refused");
    CHECK(s.second.find("runs no scripts") != std::string::npos);
    CHECK(mods::scripts::state_count() == 0);
    mods::reset();
}

}  // namespace

// A script's own settings (interface 1.15): openrac.set_setting sets one of the mod's for the run
// and in the launcher's list, by its type, within its limits; openrac.on_settings hears the
// launcher's change, the settings read again first.
void a_script_sets_its_settings(const fs::path& plugins) {
    install_script(
        plugins,
        "keep",
        {{"main.luau", R"(
assert(openrac.set_setting("volume", 7) == true, "an int within its limits")
assert(openrac.setting("volume") == 7, "read back")
assert(openrac.set_setting("volume", 11) == false, "past its max")
assert(openrac.set_setting("volume", 2.5) == false, "not an integer")
assert(openrac.set_setting("on", "yes") == false, "not a boolean")
assert(openrac.set_setting("nothing", true) == false, "not the mod's")
assert(openrac.set_setting("mode", "b") == true, "a choice's value")
local heard = 0
openrac.on_settings(function() heard = openrac.setting("volume") end)
openrac.on_pad(function(port, report) buffer.writeu8(report, 1, heard) end)
)"}},
        R"({"key": "volume", "name": "Volume", "type": "int", "default": 3, "min": 0, "max": 10},
                      {"key": "on", "name": "On", "type": "bool", "default": false},
                      {"key": "mode", "name": "Mode", "type": "choice", "default": "a",
                       "choices": [{"value": "a", "name": "A"}, {"value": "b", "name": "B"}]})"
    );
    list(plugins, R"({"id": "keep", "enabled": true})");
    CHECK(mods::load(host(plugins)) == "keep 1.0.0");
    const std::string text = read(plugins / "plugins.json");

    CHECK(
        text.find("\"volume\": 7") != std::string::npos
        && text.find("\"mode\": \"b\"") != std::string::npos
    );

    // The launcher's change, heard after about a second of ticks.
    list(plugins, R"({"id": "keep", "enabled": true, "settings": {"volume": 9}})");
    fs::last_write_time(
        plugins / "plugins.json",
        fs::last_write_time(plugins / "plugins.json") + std::chrono::seconds(5)
    );

    // About a second of ticks: 150 frames.
    for (int i = 0; i < 150; ++i) {
        mods::frame();
    }

    unsigned char report[18] = {0};

    g_pad_hook(0, report, 18);
    CHECK(report[1] == 9);
    mods::reset();
}

// The motor settings the host was handed, as "pad small large" each.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a C callback's state
std::vector<std::string> g_script_motors;

// The pads' motors and the port's menu options (interface 1.37) from a script: the values handed
// to the host, the refusals, and an option the mod greys out, given back with its unload.
void a_script_drives_motors_and_menu_options(const fs::path& plugins) {
    install_script(plugins, "rumble", {{"main.luau", R"(
assert(openrac.set_motors(0, true, 200) == true, "pad 1, both motors")
assert(openrac.set_motors(1, false, 0) == true, "pad 2 stopped")
assert(openrac.set_motors(2, true, 0) == false, "no third pad")
assert(openrac.set_motors(0, true, 256) == false, "past 255")
assert(openrac.set_motors(0, true, 1.5) == false, "not whole")
assert(not pcall(openrac.set_motors, 0, 1, 0), "small_motor is a boolean")
assert(openrac.menu_option_set("frame_rate", "off") == true, "greyed out")
assert(openrac.menu_option_set("fov", "on") == true, "made usable")
assert(openrac.menu_option_set("fov", "default") == true, "the port's choice again")
assert(not pcall(openrac.menu_option_set, "fov", "maybe"), "an unknown state is an error")
)"}});
    list(plugins, R"({"id": "rumble", "enabled": true})");
    mods::Host h = host(plugins);

    g_script_motors.clear();
    h.motors = [](const void*, int port, bool small_motor, std::uint8_t large_motor) {
        g_script_motors.push_back(
            std::to_string(port) + " " + (small_motor ? "1" : "0") + " "
            + std::to_string(large_motor)
        );
    };
    h.drop_motors = [](const void*) {
    };
    CHECK(mods::load(h) == "rumble 1.0.0");
    CHECK(g_script_motors == std::vector<std::string>({"0 1 200", "1 0 0"}));
    CHECK(mods::any_mod_motors());
    CHECK(mods::menu_option("frame_rate") == OPENRAC_MENU_OPTION_OFF);
    CHECK(mods::menu_option("fov") == OPENRAC_MENU_OPTION_DEFAULT);
    mods::reset();
    CHECK(!mods::any_mod_motors());
    CHECK(mods::menu_option("frame_rate") == OPENRAC_MENU_OPTION_DEFAULT);
}

// Another mod looked for by its id (interface 1.42): in a script's first run only the mods loaded
// before it are there (not itself, not the ones after it); from the first on_frame every mod that
// loaded is, a native one too, and a mod not loaded is nil.
void a_script_finds_other_mods(const fs::path& plugins) {
    install_native(plugins);
    install_script(plugins, "early", {{"main.luau", R"(
assert(openrac.mod_loaded("test-a") == "1.0.0", "a native mod loaded before")
assert(openrac.mod_loaded("early") == nil, "itself, still loading")
assert(openrac.mod_loaded("late") == nil, "a mod that loads after it")
assert(not pcall(openrac.mod_loaded), "an id is needed")
local seen = 0
openrac.on_frame(function()
    seen = (openrac.mod_loaded("late") == "1.0.0" and 1 or 0)
        + (openrac.mod_loaded("early") == "1.0.0" and 2 or 0)
        + (openrac.mod_loaded("missing") == nil and 4 or 0)
end)
openrac.on_pad(function(port, report) buffer.writeu8(report, 1, seen) end)
)"}});
    install_script(
        plugins, "late", {{"main.luau", "assert(openrac.mod_loaded(\"early\") == \"1.0.0\")\n"}}
    );
    list(
        plugins,
        R"({"id": "test-a", "enabled": true}, {"id": "early", "enabled": true},
           {"id": "late", "enabled": true})"
    );
    CHECK(mods::load(host(plugins)) == "test-a 1.0.0, early 1.0.0, late 1.0.0");
    mods::frame();
    unsigned char report[18] = {0};

    g_pad_hook(0, report, 18);
    CHECK(report[1] == 7);
    mods::reset();
}

namespace {

// Where the test_ scripts leave a word for the test to read: past the test binding's two fields.
constexpr std::uint32_t kOut = 0x00100008u;

// The signed 32-bit word at game address `address`.
std::int32_t word_at(std::uint32_t address) {
    std::int32_t v = 0;

    std::memcpy(&v, G(address), sizeof v);
    return v;
}

// Loads the script mod `id` alone with `text` as its main.luau; returns its status.
std::pair<std::string, std::string> load_alone(
    const fs::path& plugins, const std::string& id, const std::string& text
) {
    install_script(plugins, id, {{"main.luau", text}});
    list(plugins, R"({"id": ")" + id + R"(", "enabled": true})");
    mods::load(host(plugins));
    return status_of(plugins, id);
}

// A Wrap script's return on an i32 point: nil, or a value that is not a number, gives what its
// original gave (0 when it did not run), a number is cut toward 0, and original() with arguments
// passes them.
void test_a_wraps_return_on_an_integer_point(const fs::path& plugins) {
    const auto s = load_alone(plugins, "wrap", R"(
openrac.hook("Test_Add", function(original, x)
    if x == 1 then return nil end
    if x == 2 then original(); return nil end
    if x == 3 then return "text" end
    if x == 4 then return "40" end
    if x == 5 then return 7.9 end
    if x == 6 then return -7.9 end
    if x == 7 then return original(10) end
    if x == 8 then return original() + original(20) end
    original()
    return true
end)
)");
    CHECK(s.first == "loaded");
    // Pinned as found: nil with the original not run gives 0, not the game's x + 1.
    CHECK(add(1) == 0);
    CHECK(add(2) == 3);
    CHECK(add(3) == 0);
    // Pinned as found: a numeric string counts as a number (lua_isnumber).
    CHECK(add(4) == 40);
    CHECK(add(5) == 7 && add(6) == -7);
    CHECK(add(7) == 11);
    CHECK(add(8) == (8 + 1) + (20 + 1));
    CHECK(add(9) == 9 + 1);
    mods::reset();
}

// A Wrap script's return on an f32 point is kept as a float; nil without the original gives 0.
void test_a_wraps_return_on_a_float_point(const fs::path& plugins) {
    const auto s = load_alone(plugins, "wrapf", R"(
openrac.hook("Test_Scale", function(original, x, by)
    if by == 1 then return x / 4 end
    if by == 2 then return original(x, 3) end
    return nil
end)
)");
    CHECK(s.first == "loaded");
    CHECK(scale(1.0f, 1) == 0.25f);
    CHECK(scale(2.0f, 2) == 2.0f * 3.0f);
    CHECK(scale(2.0f, 5) == 0.0f);
    mods::reset();
}

// One mod's Before, Wrap and After on one point run last taken first, a Before's original gets
// the call's arguments, and the Before's and After's returns are ignored.
void test_before_wrap_and_after_run_in_chain_order(const fs::path& plugins) {
    const auto s = load_alone(plugins, "chain", R"(
local log = ""
openrac.before("Test_Add", function(x) log ..= "b" .. x; return 99 end)
openrac.hook("Test_Add", function(original, x) log ..= "w"; return original(x + 1) * 10 end)
openrac.after("Test_Add", function(x) log ..= "a" .. x; return 99 end)
openrac.on_pad(function(port, report) buffer.writestring(report, 0, log) end)
)");
    CHECK(s.first == "loaded");
    // After runs the Wrap first; the Wrap passes 2 to the Before, then the game: (2 + 1) * 10.
    CHECK(add(1) == 30);
    unsigned char report[18] = {0};

    g_pad_hook(0, report, sizeof report);
    CHECK(std::string(reinterpret_cast<const char*>(report)) == "wb2a1");
    mods::reset();
}

// take_hook refuses an unknown point, a value that is not a function, a ninth script link on a
// point (OPENRAC_SCRIPT_LINKS is 8), and any hook once the scripts' first run is over.
void test_take_hook_refusals(const fs::path& plugins) {
    std::memset(G(kOut), 0, 4);
    const auto s = load_alone(plugins, "taker", R"(
local noop = function() end
local function refused(fn, ...)
    local ok, message = pcall(fn, ...)
    return if ok then "" else message
end
assert(string.find(refused(openrac.hook, "Nope", noop), "there is no hook point Nope for test", 1, true))
assert(refused(openrac.hook, "Test_Add", 5) ~= "")
for i = 1, 8 do openrac.hook("Test_Add", function(original, x) return original(x) + 1 end) end
assert(string.find(refused(openrac.before, "Test_Add", noop),
    "hook point Test_Add already has 8 script mods on it", 1, true))
openrac.on_frame(function()
    local m = refused(openrac.after, "Test_Scale", noop)
    openrac.write("i32", 0x00100008,
        if string.find(m, "hooks are taken while the mod's scripts first run", 1, true) then 1 else 2)
end)
)");
    CHECK(s.first == "loaded");
    // The eight wraps each add one to the game's 0 + 1.
    CHECK(add(0) == 1 + 8);
    mods::frame();
    CHECK(word_at(kOut) == 1);
    CHECK(g_slot_scale == nullptr);
    mods::reset();
}

// A point the binding has but the loader does not (a host with Test_Add only): the hook is refused
// with the loader's code, and the loader fails the mod even when the script caught the error.
void test_a_hook_the_loader_refuses(const fs::path& plugins) {
    install_script(plugins, "refused", {{"main.luau", R"lua(
local ok, message = pcall(openrac.hook, "Test_Scale", function() end)
assert(not ok and string.find(message, "hook point Test_Scale refused (-1)", 1, true), message)
)lua"}});
    list(plugins, R"({"id": "refused", "enabled": true})");
    mods::Host h = host(plugins);

    h.hook_count = 1;
    mods::load(h);
    const auto s = status_of(plugins, "refused");

    // Pinned as found: the loader's own reason for the refused point is the mod's.
    CHECK(s.first == "failed");
    CHECK(s.second.find("no hook point test.scale for test/one") != std::string::npos);
    CHECK(mods::scripts::state_count() == 0);
    mods::reset();
}

// set_setting by type: a float takes any number, a string only a string, a choice only one of its
// values, an int only a whole number under 9.0e15, a bool only a boolean; a refused value leaves
// the setting as it was.
void test_set_setting_by_type(const fs::path& plugins) {
    install_script(
        plugins,
        "types",
        {{"main.luau", R"(
assert(openrac.set_setting("speed", 2) == true and openrac.setting("speed") == 2, "a whole float")
assert(openrac.set_setting("speed", 0.25) == true and openrac.setting("speed") == 0.25, "float")
assert(openrac.set_setting("speed", "1") == false and openrac.setting("speed") == 0.25, "text")
assert(openrac.set_setting("name", "bob") == true and openrac.setting("name") == "bob", "string")
assert(openrac.set_setting("name", 5) == false and openrac.setting("name") == "bob", "number")
assert(openrac.set_setting("mode", "z") == false and openrac.setting("mode") == "a", "no choice")
assert(openrac.set_setting("big", 9.1e15) == false, "past the exact doubles")
assert(openrac.set_setting("big", -8e15) == true and openrac.setting("big") == -8e15, "large")
assert(openrac.set_setting("on", 1) == false and openrac.setting("on") == false, "not a boolean")
assert(openrac.set_setting("on", true) == true and openrac.setting("on") == true, "a boolean")
assert(not pcall(openrac.set_setting, "on"), "a value is needed")
assert(openrac.setting("nothing") == nil, "an undeclared key reads nil")
)"}},
        R"({"key": "speed", "name": "Speed", "type": "float", "default": 1.5},
           {"key": "name", "name": "Name", "type": "string", "default": "x"},
           {"key": "mode", "name": "Mode", "type": "choice", "default": "a",
            "choices": [{"value": "a", "name": "A"}, {"value": "b", "name": "B"}]},
           {"key": "big", "name": "Big", "type": "int", "default": 0},
           {"key": "on", "name": "On", "type": "bool", "default": false})"
    );
    list(plugins, R"({"id": "types", "enabled": true})");
    mods::load(host(plugins));
    const auto s = status_of(plugins, "types");

    CHECK(s.first == "loaded");

    // A failed assert names the case.
    if (s.first != "loaded") {
        std::fprintf(stderr, "types: %s\n", s.second.c_str());
    }

    mods::reset();
}

// The field tree: a dotted name's head is a table, an unknown name or setting a table raises an
// error naming it, a read-only leaf names its whole path, and an i32 write is cut toward 0.
// Pinned as found: `openrac.fields.counter` written out in full reads the value the field had when
// the chunk loaded (77 here), not the one written since; through a local it reads the memory.
void test_the_field_tree(const fs::path& plugins) {
    const std::int32_t at_load = 77;  // any value but the ones the script writes

    std::memcpy(G(0x00100000u), &at_load, sizeof at_load);
    const auto s = load_alone(plugins, "tree", R"(
local function message(fn)
    local ok, m = pcall(fn)
    return if ok then "" else m
end
assert(type(openrac.fields.nested) == "userdata", "a table is a node")
assert(string.find(message(function() return openrac.fields.nope end), "no field nope", 1, true))
assert(string.find(message(function() return openrac.fields.nested.nope end), "no field nope", 1, true))
assert(string.find(message(function() openrac.fields.nested = 1 end), "no field nested to set", 1, true))
assert(string.find(message(function() openrac.fields.nope = 1 end), "no field nope to set", 1, true))
assert(string.find(message(function() openrac.fields.nested.value = 1 end),
    "field nested.value is read-only", 1, true))
local fields = openrac.fields
fields.counter = 2.9
assert(fields.counter == 2, "cut toward 0")
assert(openrac.fields.counter == 77, "the whole path reads the value the chunk loaded with")
fields.counter = -2.9
)");
    CHECK(s.first == "loaded");
    CHECK(counter() == -2);
    mods::reset();
}

// A disc the binding does not know (the game's version "two") leaves every field without an
// address, so reading one raises an error.
void test_a_field_off_the_disc(const fs::path& plugins) {
    install_script(
        plugins,
        "offdisc",
        {{"main.luau", R"(
local ok, m = pcall(function() return openrac.fields.counter end)
assert(not ok and string.find(m, "field counter is not on this disc", 1, true), m)
)"}},
        "",
        R"(["one", "two"])"
    );
    list(plugins, R"({"id": "offdisc", "enabled": true})");
    mods::Host h = host(plugins);

    h.version = "two";
    mods::load(h);
    const auto s = status_of(plugins, "offdisc");

    CHECK(s.first == "loaded");

    // A failed assert names the case.
    if (s.first != "loaded") {
        std::fprintf(stderr, "offdisc: %s\n", s.second.c_str());
    }

    mods::reset();
}

// A mod's scripts run in the manifest's order and share their globals.
void test_scripts_run_in_order_and_share_globals(const fs::path& plugins) {
    std::memset(G(kOut), 0, 4);
    install_script(
        plugins,
        "ordered",
        {{"b.luau", "order = \"b\""},
         {"a.luau", "order ..= \"a\"\nopenrac.write(\"i32\", 0x00100008, #order)"}}
    );
    list(plugins, R"({"id": "ordered", "enabled": true})");
    CHECK(mods::load(host(plugins)) == "ordered 1.0.0");
    // "ba": b.luau ran first, and a.luau saw its global.
    CHECK(word_at(kOut) == 2);
    mods::reset();
}

// A script that does not compile, or raises an error, fails the load with its reason, and the
// scripts after it do not run.
void test_the_first_failing_script_stops_the_load(const fs::path& plugins) {
    std::memset(G(kOut), 0, 4);
    install_script(
        plugins,
        "nocompile",
        {{"main.luau", "local x = = 1"}, {"after.luau", "openrac.write(\"i32\", 0x00100008, 1)"}}
    );
    list(plugins, R"({"id": "nocompile", "enabled": true})");
    mods::load(host(plugins));
    auto s = status_of(plugins, "nocompile");

    CHECK(
        s.first == "failed" && s.second.find("main.luau does not compile: ") != std::string::npos
    );
    CHECK(word_at(kOut) == 0 && mods::scripts::state_count() == 0);
    mods::reset();
    install_script(
        plugins,
        "raises",
        {{"main.luau", "error(\"stop here\")"},
         {"after.luau", "openrac.write(\"i32\", 0x00100008, 1)"}}
    );
    list(plugins, R"({"id": "raises", "enabled": true})");
    mods::load(host(plugins));
    s = status_of(plugins, "raises");
    CHECK(s.first == "failed" && s.second.find("stop here") != std::string::npos);
    CHECK(word_at(kOut) == 0);
    mods::reset();
}

// button_label's second answer names the kind: "keys" on the keyboard with a key on the icon,
// "letters" on an Xbox pad.
void test_button_label_kinds(const fs::path& plugins) {
    button_labels::KeyNames keys;

    keys[1] = "KeyF";  // Square's cell (button_labels.h, the cells' order)
    button_labels::set_key_names(keys);
    button_labels::set_device({true, button_labels::Pad::PlayStation});
    const auto on_keys = load_alone(plugins, "kinds", R"(
local label, kind = openrac.button_label(0x8000)
assert(label == "F" and kind == "keys", kind)
)");
    CHECK(on_keys.first == "loaded");
    mods::reset();
    button_labels::set_device({false, button_labels::Pad::Xbox});
    const auto on_xbox = load_alone(plugins, "kinds", R"(
local label, kind = openrac.button_label(0x8000)
assert(label == "X" and kind == "letters", kind)
)");
    CHECK(on_xbox.first == "loaded");
    mods::reset();
    button_labels::set_device({});
    button_labels::set_key_names({});
}

}  // namespace

// Makes game memory and a temporary plugins folder, then runs each case in turn.
int main() {
    runtime::Memory::create();
    mods::scripts::set_budget_ms(kBudgetMs);
    const fs::path dir =
        fs::temp_directory_path() / ("openrac_mod_scripts_test_" + std::to_string(std::rand()));
    fs::remove_all(dir);
    const fs::path plugins = dir / "plugins";

    no_script_mod_no_state(plugins);
    the_sandbox(plugins);
    the_budget(plugins);
    an_error_is_the_mods(plugins);
    one_chain_with_native_mods(plugins);
    before_after_pad_fields(plugins);
    an_installed_launchers_layout(dir);
    ids_and_old_names(plugins);
    keyboard_and_mouse(plugins);
    a_script_sets_its_settings(plugins);
    a_script_drives_motors_and_menu_options(plugins);
    a_script_finds_other_mods(plugins);
    refused_without_a_binding(plugins);
    test_a_wraps_return_on_an_integer_point(plugins);
    test_a_wraps_return_on_a_float_point(plugins);
    test_before_wrap_and_after_run_in_chain_order(plugins);
    test_take_hook_refusals(plugins);
    test_a_hook_the_loader_refuses(plugins);
    test_set_setting_by_type(plugins);
    test_the_field_tree(plugins);
    test_a_field_off_the_disc(plugins);
    test_scripts_run_in_order_and_share_globals(plugins);
    test_the_first_failing_script_stops_the_load(plugins);
    test_button_label_kinds(plugins);
    std::error_code e;

    fs::remove_all(dir, e);

    return test::result();
}
