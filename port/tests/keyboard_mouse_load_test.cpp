// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The built-in keyboard and mouse (game/rac1/keyboard_mouse) as the port loads it, against a host
// table made here (openrac_mod.h): it reports its id and interface, takes the keyboard and the
// mouse, its pad callback and the follow camera's hook point, and finds the game's functions by
// each disc's names. Then, on a game memory made here, tick by tick: keys and buttons into the
// report, the mouse turning the follow camera and the first-person view itself (and any other
// camera as the right stick), the Quick Select held by right click and pointed by the
// mouse, a number key taking a slot's item, the cursor captured in play and let go on the pause
// screen, menu keys only there, and the camera's reset asking to look along Ratchet's facing.
//
// Expected values are the mod's documented behaviour (docs/port/KEYBOARD_MOUSE.md, openrac-mod.json) and the console's
// pad report as the game reads it; the addresses come from src/discs.h.
//
// The entries are the port's own functions (keyboard_mouse.h), and the frames' mouse turn
// (frontend/mouse_turn.h) is checked against the turn the tick then makes.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "discs.h"
#include "game/common/frontend/mouse_turn.h"
#include "game/common/key_prompts.h"
#include "game/common/keyboard_mouse/kbm.hpp"
#include "game/rac1/host/prompt_spots.h"
#include "key_prompts_fonts.h"
#include "keyboard_mouse.h"
#include "openrac/openrac_mod.h"
#include "platform/gyro.h"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #c);                    \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

namespace {

// The test's game memory, 2 MB, enough for every address the checks write.
constexpr std::uint32_t kMemorySize = 0x00200000u;

// What the frontend's stand-ins and the mod's host table keep between calls, for the checks to set
// and read. One lives in main for the whole run.
struct HostState {
    // The frontend's side of the frames' mouse turn: kept here for the checks.
    openrac::frontend::MouseTurnFn mouse_turn = nullptr;
    // The device in use (frontend/active_input.h): the gamepad unless a check says otherwise.
    bool keyboard_mouse_in_use = false;
    // The keys the mod hands on for the mods' button labels (interface 1.31), cell by cell.
    std::array<std::string, 10> prompt_keys;
    // The rest of the frontend's side (frontend/active_input.h): the gyro and the device options,
    // kept here for the checks.
    float gyro_yaw = 0.0f;
    float gyro_pitch = 0.0f;
    bool gyro_available = false;
    openrac::platform::GyroOptions gyro_options;
    // The test's game memory.
    std::vector<std::uint8_t> memory = std::vector<std::uint8_t>(kMemorySize);
    // What the mod's host table saw and gave: the failure reason, the disc version and level, the
    // tick's input, the devices taken, the cursor capture (-1 until set), the pad callback, the
    // follow camera's hook and the stack pointer the mod's stack pushes start from.
    std::string failed;
    std::string version = "pal";
    int level = 0;
    openrac_input input{};
    std::uint32_t taken = 0;
    int capture = -1;
    openrac_pad_fn pad = nullptr;
    void* pad_user = nullptr;
    void* camera_hook = nullptr;
    // The turrets' update hook points, by name: Batalia's cannon, Gaspar's turret, Hoven's turret.
    void* cannon_hook = nullptr;
    void* turret_hook = nullptr;
    void* hoven_hook = nullptr;
    // The names the mod looked for.
    std::vector<std::string> functions;
    // How often the game's follow camera and its look-along ran, and the x the last look-along got.
    int camera_calls = 0;
    int look_calls = 0;
    float look_x = 0.0f;
    openrac_gaddr sp = 0x001F0000u;
    // A turret's update as the game runs it: the turret's yaw and pitch it found (the mouse's turn
    // already in them), and for Hoven's whether it aims this tick (it builds its aim quaternion at
    // pvars +0x10).
    int turret_calls = 0;
    float turret_yaw = 0.0f;
    bool hoven_aims = true;
    std::uint32_t turret_vars = 0;
    bool prompts = true;       // The "key_prompts" setting.
    const char* gyro = "off";  // The "gyro" setting.
    bool low_latency = true;   // The "mouse_low_latency" setting.
    // What on_settings was given, the mods loaded (mod_entry) and the sensitivity the mod reads.
    openrac_frame_fn settings_fn = nullptr;
    void* settings_user = nullptr;
    std::vector<const char*> mods;
    double sensitivity = 1.0;
};

// The run's state, set by main. The frontend's stand-ins and the host table's callbacks carry no
// user pointer, so they reach it through this one pointer (section 11.4).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the stand-ins' state.
HostState* g_host = nullptr;

}  // namespace

// The button icons the game drew (rac1/host/ui2d.c): none in these checks.
extern "C" int openrac_rac1_take_prompt_spots(openrac_rac1_prompt_spot*) {
    return 0;
}

namespace openrac::frontend {
// Keeps the mouse turn the mod hands the frontend, for the checks to call.
void set_mouse_turn(MouseTurnFn fn) {
    g_host->mouse_turn = fn;
}

// Returns the device in use as the check set it.
bool keyboard_mouse_in_use() {
    return g_host->keyboard_mouse_in_use;
}

// Returns no text entry of the game's; the checks open none.
bool typing() {
    return false;
}

// Keeps the key names the mod hands on, at most the ten cells the checks read.
void set_prompt_keys(const std::string* names, int count) {
    g_host->prompt_keys = {};

    // Copies the names given, up to the ten cells kept; no list leaves them all empty.
    for (int i = 0; names != nullptr && i < count && i < 10; ++i) {
        g_host->prompt_keys[static_cast<std::size_t>(i)] = names[i];
    }
}

// Takes the prompts' device; the checks do not read it.
void set_prompt_device(int) {}

// Takes the mouse-with-gamepad option; the checks do not read it.
void set_mouse_with_gamepad(bool) {}

// Keeps the gyro options the mod hands on, for the checks.
void set_gyro_options(const openrac::platform::GyroOptions& options) {
    g_host->gyro_options = options;
}

// Gives the gyro's turn the check set, or none and false when no gyro is available.
bool gyro_turn(float& yaw, float& pitch) {
    yaw = g_host->gyro_available ? g_host->gyro_yaw : 0.0f;
    pitch = g_host->gyro_available ? g_host->gyro_pitch : 0.0f;
    return g_host->gyro_available;
}

// Gives no gyro turn left over; the checks never hold one back.
void pending_gyro(float& yaw, float& pitch) {
    yaw = pitch = 0.0f;
}
}  // namespace openrac::frontend

namespace {

// Returns the disc table (src/discs.h) for the version under test: PAL or the other one.
const KbmDisc& disc() {
    return g_host->version == "pal" ? k_kbm_discs[0] : k_kbm_discs[1];
}

template <class T>
// Returns the value of type `T` at `address` in the test's game memory.
T& at(std::uint32_t address) {
    return *reinterpret_cast<T*>(g_host->memory.data() + address);
}

// Stands for the game's follow camera and counts its calls.
void game_camera(std::uint32_t) {
    ++g_host->camera_calls;
}

// Stands for a turret's update: counts it and keeps the yaw it found at the moby's +0x48.
void game_turret(std::uint32_t moby) {
    ++g_host->turret_calls;
    g_host->turret_yaw = at<float>(moby + 0x48u);
}

// Stands for Hoven's turret update, which also builds its aim at the pvars when it aims.
void game_hoven(std::uint32_t moby) {
    game_turret(moby);

    // The aim quaternion's x and w show the mod whether Hoven's turret aimed this tick.
    if (g_host->hoven_aims) {
        at<float>(g_host->turret_vars + 0x10u) = 0.0f;
        at<float>(g_host->turret_vars + 0x1Cu) = 1.0f;
    }
}

// Stands for the game's fast cosine.
float game_cos(float a) {
    return std::cos(a);
}

// Stands for the game's fast sine.
float game_sin(float a) {
    return std::sin(a);
}

// Stands for the camera's look-along: counts it and keeps the direction's x.
void game_look_along(openrac_gaddr direction, float, float) {
    ++g_host->look_calls;
    std::memcpy(&g_host->look_x, g_host->memory.data() + direction, 4);
}

// The menu widgets' updates (a widget's +0): an item grid's, a text list's, and a label's, at code
// addresses of the test's own.
constexpr std::uint32_t kGridCode = 0x00200000u, kListCode = 0x00200100u, kLabelCode = 0x00200200u;
// The map's handler (DrawMapScreen) at two places: the executable's and a level's copy.
constexpr std::uint32_t kMapCode = 0x00200400u, kMapCopyCode = 0x00270400u;

// Each returns its own value: identical bodies may be folded into one function (MSVC's /OPT:ICF),
// and the mod tells the kinds apart by the functions' addresses.
int game_grid_update(std::uint32_t) {
    return 1;
}

// Stands for a text list's update.
int game_list_update(std::uint32_t) {
    return 2;
}

// Stands for a label's update.
int game_label_update(std::uint32_t) {
    return 3;
}

// Stands for the map's handler.
int game_map_screen(std::uint32_t) {
    return 4;
}

// Prints the mod's log lines, so a failed run shows them.
void host_log(openrac_mod*, int level, const char* text) {
    std::printf("[%d] keyboard-mouse: %s\n", level, text);
}

// Keeps the reason the mod gave for failing to load.
void host_fail(openrac_mod*, const char* reason) {
    g_host->failed = reason;
}

// Returns the yes-or-no settings the mod reads: the two the checks switch, and the cursor capture
// and menu mouse on.
int setting_bool(openrac_mod*, const char* key) {
    // The button prompts follow what the check set.
    if (std::strcmp(key, "key_prompts") == 0) {
        return g_host->prompts ? 1 : 0;
    }

    // The low-latency mouse follows what the check set.
    if (std::strcmp(key, "mouse_low_latency") == 0) {
        return g_host->low_latency ? 1 : 0;
    }

    return std::strcmp(key, "capture_cursor") == 0 || std::strcmp(key, "menu_mouse") == 0 ? 1 : 0;
}

// Returns 0 for every whole-number setting; the checks use none.
std::int64_t setting_int(openrac_mod*, const char*) {
    return 0;
}

// Returns the number settings the mod reads, at the values the checks work their sums from.
double setting_float(openrac_mod*, const char* key) {
    // The sensitivity is the one the check set.
    if (std::strcmp(key, "mouse_sensitivity") == 0) {
        return g_host->sensitivity;
    }

    // The vertical sensitivity is the same as the horizontal one.
    if (std::strcmp(key, "mouse_sensitivity_y") == 0) {
        return 1.0;
    }

    // Walking is at half the stick.
    if (std::strcmp(key, "walk_speed") == 0) {
        return 0.5;
    }

    // The stick reaches its full tilt at once.
    if (std::strcmp(key, "stick_ramp_ms") == 0) {
        return 0.0;  // at once, for the test
    }

    // The Quick Select ignores a mouse within 30 pixels of its centre.
    if (std::strcmp(key, "quick_select_dead_zone") == 0) {
        return 30.0;
    }

    return 0.0;
}

// The bindings as the manifest's defaults, as the port hands a setting the player left alone.
const char* setting_string(openrac_mod*, const char* key) {
    // A binding's setting gives the action's default keys.
    for (const kbm::ActionInfo& a : kbm::kActions) {
        // The key names this action's setting.
        if (std::strcmp(a.key, key) == 0) {
            return a.fallback;
        }
    }

    // The gyro setting is the one the check set.
    if (std::strcmp(key, "gyro") == 0) {
        return g_host->gyro;
    }

    return std::strcmp(key, "camera_tilt") == 0 ? "hold" : "";
}

// Keeps the replacement the mod hooks into each hook point and gives it the game's function as the
// original; every hook the mod asks for must be one of the four it has.
int host_hook(
    openrac_mod*, const char* name, const char* signature, void* replacement, void** original
) {
    CHECK(std::strcmp(signature, "void(u32)") == 0);
    const auto is = [name](const char* id, const char* fn) {
        return std::strcmp(name, id) == 0 || std::strcmp(name, fn) == 0;
    };

    // Each turret and the follow camera get their own stand-in, so a check can tell which one ran.
    if (is("rac1.moby.cannon.update", "Moby_Class440_Update")) {
        g_host->cannon_hook = replacement;
        *original = reinterpret_cast<void*>(&game_turret);
    } else if (is("rac1.moby.mountable_turret.update", "Moby_Turret_Update")) {
        g_host->turret_hook = replacement;
        *original = reinterpret_cast<void*>(&game_turret);
    } else if (is("rac1.moby.moby1267.update", "Moby_HovenTurret_Update")) {
        g_host->hoven_hook = replacement;
        *original = reinterpret_cast<void*>(&game_hoven);
    } else {
        CHECK(is("rac1.camera.follow.apply_overrides", "FollowCamera_ApplyOverrides"));
        g_host->camera_hook = replacement;
        *original = reinterpret_cast<void*>(&game_camera);
    }

    return OPENRAC_HOOK_OK;
}

// Takes a frame callback; the checks run none.
int host_on_frame(openrac_mod*, openrac_frame_fn, void*) {
    return 0;
}

// Keeps the callback the mod wants after a settings change, for the checks to call.
int host_on_settings(openrac_mod*, openrac_frame_fn fn, void* user) {
    g_host->settings_fn = fn;
    g_host->settings_user = user;
    return OPENRAC_HOOK_OK;
}

// Returns how many mods the check loaded.
int host_mod_count() {
    return static_cast<int>(g_host->mods.size());
}

// Fills `out` with the loaded mod at `index`, or fails for an index past the list.
int host_mod_entry(int index, openrac_mod_entry* out) {
    // A mod the list does not have is unknown to the host.
    if (index < 0 || index >= host_mod_count()) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    out->id = g_host->mods[static_cast<std::size_t>(index)];
    out->name = out->id;
    out->version = "1.0.0";

    return OPENRAC_HOOK_OK;
}

// Keeps the pad callback the mod adds, which read_pad calls.
int host_on_pad(openrac_mod*, openrac_pad_fn fn, void* user) {
    g_host->pad = fn;
    g_host->pad_user = user;
    return 0;
}

// Returns the stand-in for a game function the mod finds by this disc's name, or null for a name it
// does not have, and notes every name asked for.
void* host_function(const char* name) {
    g_host->functions.emplace_back(name);
    const KbmDisc& d = disc();

    // Each of the disc's names gives its stand-in, so a wrong name for the disc finds nothing.
    if (std::strcmp(name, d.fast_cos) == 0) {
        return reinterpret_cast<void*>(&game_cos);
    }

    // The disc's fast sine.
    if (std::strcmp(name, d.fast_sin) == 0) {
        return reinterpret_cast<void*>(&game_sin);
    }

    // The camera's look-along, which the camera reset calls.
    if (std::strcmp(name, d.camera_look_along) == 0) {
        return reinterpret_cast<void*>(&game_look_along);
    }

    // The item grid's update, which the mod tells menu widgets apart by.
    if (std::strcmp(name, d.grid_update) == 0) {
        return reinterpret_cast<void*>(&game_grid_update);
    }

    // The text list's update, also told apart by its address.
    if (std::strcmp(name, d.list_update) == 0) {
        return reinterpret_cast<void*>(&game_list_update);
    }

    // The map screen's handler.
    if (std::strcmp(name, d.map_screen) == 0) {
        return reinterpret_cast<void*>(&game_map_screen);
    }

    return nullptr;
}

// Returns the stand-in for the widget update or map handler at a code address, or null.
void* host_function_at(openrac_gaddr address) {
    // Each widget kind's code address gives its stand-in; the map's handler has two.
    switch (address) {
        case kGridCode:
            return reinterpret_cast<void*>(&game_grid_update);
        case kListCode:
            return reinterpret_cast<void*>(&game_list_update);
        case kLabelCode:
            return reinterpret_cast<void*>(&game_label_update);
        case kMapCode:
        case kMapCopyCode:
            return reinterpret_cast<void*>(&game_map_screen);
        default:
            return nullptr;
    }
}

// Returns the address as it is: nothing is moved in the test's memory.
openrac_gaddr host_relocate(openrac_gaddr a) {
    return a;
}

// Returns the level address as it is.
openrac_gaddr host_relocate_level(int, openrac_gaddr a) {
    return a;
}

// Returns the level the check set.
int host_loaded_level() {
    return g_host->level;
}

// Takes `size` bytes from the test's stack, rounded up to 16 as the game's stack is aligned, and
// keeps the old top in `saved`.
openrac_gaddr host_stack_push(std::uint32_t size, openrac_gaddr* saved) {
    *saved = g_host->sp;
    g_host->sp -= (size + 15u) & ~15u;
    return g_host->sp;
}

// Puts the stack back to what a push kept.
void host_stack_pop(openrac_gaddr saved) {
    g_host->sp = saved;
}

// Returns this tick's input.
const openrac_input* host_input() {
    return &g_host->input;
}

// Notes the devices the mod takes from the game.
int host_take_input(openrac_mod*, std::uint32_t devices) {
    g_host->taken |= devices;
    return 0;
}

// Keeps whether the mod asked for the cursor captured.
void host_capture_mouse(openrac_mod*, int capture) {
    g_host->capture = capture;
}

// Builds the host table the mod is loaded with, for the version under test.
openrac_api make_api() {
    openrac_api api{};

    api.size = sizeof api;
    api.api_major = OPENRAC_MOD_API_MAJOR;
    api.api_minor = OPENRAC_MOD_API_MINOR;
    api.game = "rac1";
    api.version = g_host->version.c_str();
    api.openrac_version = "0.0.0";
    api.platform = "test";
    api.memory = g_host->memory.data();
    api.log = host_log;
    api.fail = host_fail;
    api.setting_bool = setting_bool;
    api.setting_int = setting_int;
    api.setting_float = setting_float;
    api.setting_string = setting_string;
    api.hook = host_hook;
    api.on_frame = host_on_frame;
    api.on_pad = host_on_pad;
    api.function = host_function;
    api.function_at = host_function_at;
    api.relocate_data = host_relocate;
    api.relocate_level_data = host_relocate_level;
    api.loaded_level = host_loaded_level;
    api.stack_push = host_stack_push;
    api.stack_pop = host_stack_pop;
    api.input = host_input;
    api.take_input = host_take_input;
    api.capture_mouse = host_capture_mouse;
    api.on_settings = host_on_settings;
    api.mod_count = host_mod_count;
    api.mod_entry = host_mod_entry;

    return api;
}

// A new tick: nothing held, nothing pressed, no motion; then the test's keys.
void tick() {
    const std::uint32_t t = g_host->input.tick + 1;

    g_host->input = openrac_input{};
    g_host->input.size = sizeof g_host->input;
    g_host->input.tick = t;
    g_host->input.focused = 1;
    g_host->input.captured = 1;
}

// Holds `key` this tick.
void hold(int key) {
    g_host->input.keys[key] = OPENRAC_KEY_HELD;
}

// Presses `key` this tick: held, and down for the first time.
void press(int key) {
    g_host->input.keys[key] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED;
}

// A pad report of 18 bytes: the buttons (active low) and the sticks.
struct Report {
    // The report's bytes as the pad callback fills them.
    std::uint8_t bytes[18];

    // Returns the two button bytes as one word.
    [[nodiscard]] std::uint16_t buttons() const {
        return static_cast<std::uint16_t>(bytes[0] | (bytes[1] << 8));
    }

    // Returns whether `button` is held; the pad clears a held button's bit.
    [[nodiscard]] bool held(std::uint16_t button) const { return (buttons() & button) == 0; }
};

// The pad's report as the port hands it with nothing held (or its right stick's x off centre),
// through the mod's callback.
Report read_pad(std::uint8_t right_x = 0x80) {
    Report r{};

    r.bytes[0] = r.bytes[1] = 0xFF;
    r.bytes[2] = r.bytes[3] = r.bytes[4] = r.bytes[5] = 0x80;
    r.bytes[2] = right_x;
    g_host->pad(g_host->pad_user, 0, r.bytes, 18);

    return r;
}

// Returns the three floats at `address`.
kbm::Vec3 vec_at(std::uint32_t address) {
    return {at<float>(address), at<float>(address + 4u), at<float>(address + 8u)};
}

// Writes `v` as three floats at `address`.
void set_vec(std::uint32_t address, kbm::Vec3 v) {
    at<float>(address) = v.x;
    at<float>(address + 4u) = v.y;
    at<float>(address + 8u) = v.z;
}

// Returns whether `a` is within `within` of `b`.
bool close_to(float a, float b, float within = 1e-4f) {
    return std::fabs(a - b) <= within;
}

// The camera in use (0 for none) and its id, as the game's camera block has them.
constexpr std::uint32_t kCamera = 0x00180000u;
constexpr std::uint32_t kCameraState = 0x00181000u;

// Makes `camera` the camera in use, with the id `id` and its state block.
void use_camera(std::uint32_t camera, int id) {
    at<std::uint32_t>(disc().cameras + OPENRAC_KBM_CAMERAS_CURRENT) = camera;
    at<std::int16_t>(kCamera + OPENRAC_KBM_CAMERA_ID) = static_cast<std::int16_t>(id);
    at<std::uint32_t>(kCamera + OPENRAC_KBM_CAMERA_STATE) = kCameraState;
}

// The turret's moby and its pvars in the test's memory.
constexpr std::uint32_t kTurretMoby = 0x001E8000u;
constexpr std::uint32_t kTurretVars = 0x001E9000u;

// A game update (a turret's, the follow camera's) as the mod hooks it.
using HookedUpdate = void (*)(std::uint32_t);

// Returns the mod's replacement for a game update, from the hook point it was given.
HookedUpdate hooked_update(void* hook) {
    return reinterpret_cast<HookedUpdate>(hook);
}

// Clears the turret's moby and pvars and sets the moby's state (5 or 4 is the hero in it, by
// turret), with its pvars pointer.
void man_turret(std::uint8_t state) {
    std::memset(&at<std::uint8_t>(kTurretMoby), 0, 0x100);
    std::memset(&at<std::uint8_t>(kTurretVars), 0, 0x100);
    at<std::uint8_t>(kTurretMoby + 0x20u) = state;
    at<std::uint32_t>(kTurretMoby + 0x78u) = kTurretVars;
}

// Runs a tick with the mouse's motion, then the turret's update.
void turret_mouse(float dx, float dy, HookedUpdate update) {
    tick();
    g_host->input.mouse_dx = dx;
    g_host->input.mouse_dy = dy;
    const Report r = read_pad();

    CHECK(r.bytes[2] == 0x80 && r.bytes[3] == 0x80);  // the camera's stick untouched
    update(kTurretMoby);
}

// Batalia's cannon turns with the mouse within its pitch range, and not manned it is left alone.
void test_cannon_turret() {
    const HookedUpdate cannon = hooked_update(g_host->cannon_hook);
    const kbm::LookTuning tuning{};

    // Batalia's cannon, manned (state 5): the first tick finds the hero seated; then mouse right
    // and up turn it right and up (rot.y negative up), the game's update seeing the turn.
    man_turret(5);
    turret_mouse(0.0f, 0.0f, cannon);
    g_host->turret_calls = 0;
    turret_mouse(30.0f, -20.0f, cannon);
    CHECK(g_host->turret_calls == 1);
    CHECK(close_to(at<float>(kTurretMoby + 0x48u), kbm::DirectLook::yaw(30.0f, 0.0f, tuning)));
    CHECK(
        at<float>(kTurretMoby + 0x48u) < 0.0f
        && g_host->turret_yaw == at<float>(kTurretMoby + 0x48u)
    );
    CHECK(close_to(at<float>(kTurretMoby + 0x44u), kbm::DirectLook::pitch(0.0f, -20.0f, tuning)));
    CHECK(at<float>(kTurretMoby + 0x44u) < 0.0f);
    // Far up: held at the cannon's 45 degrees; no motion: nothing written.
    turret_mouse(0.0f, -5000.0f, cannon);
    CHECK(at<float>(kTurretMoby + 0x44u) == -0.7853982f);
    const float yaw = at<float>(kTurretMoby + 0x48u);

    turret_mouse(0.0f, 0.0f, cannon);
    CHECK(at<float>(kTurretMoby + 0x48u) == yaw && at<float>(kTurretMoby + 0x44u) == -0.7853982f);

    // Not manned (state 4): the turret is the game's, the mouse the camera's.
    man_turret(4);
    turret_mouse(30.0f, -20.0f, cannon);
    turret_mouse(30.0f, -20.0f, cannon);
    CHECK(at<float>(kTurretMoby + 0x48u) == 0.0f && at<float>(kTurretMoby + 0x44u) == 0.0f);
}

// Gaspar's turret pitches at its pvars within 30 degrees, and turns on the first tick after a
// pause.
void test_gaspar_turret() {
    const HookedUpdate gaspar = hooked_update(g_host->turret_hook);
    const kbm::LookTuning tuning{};

    // Gaspar's turret (state 5): the pitch at pvars +0x44, positive up, within 30 degrees.
    man_turret(5);
    turret_mouse(0.0f, 0.0f, gaspar);
    turret_mouse(-30.0f, -20.0f, gaspar);
    CHECK(at<float>(kTurretMoby + 0x48u) > 0.0f);  // mouse left: turned left
    CHECK(close_to(at<float>(kTurretVars + 0x44u), -kbm::DirectLook::pitch(0.0f, -20.0f, tuning)));
    CHECK(at<float>(kTurretVars + 0x44u) > 0.0f && at<float>(kTurretMoby + 0x44u) == 0.0f);
    turret_mouse(0.0f, 5000.0f, gaspar);
    CHECK(at<float>(kTurretVars + 0x44u) == -0.5235988f);
    // A pause (the turret's update does not run) leaves the hero seated: the first tick after it
    // turns the turret, not the camera.
    at<std::int32_t>(disc().level_mode) = 3;

    // Six paused ticks, with no turret update in them.
    for (int i = 0; i < 6; ++i) {
        tick();
        read_pad();
    }

    at<std::int32_t>(disc().level_mode) = 0;
    const float paused_yaw = at<float>(kTurretMoby + 0x48u);

    turret_mouse(30.0f, 0.0f, gaspar);
    CHECK(at<float>(kTurretMoby + 0x48u) < paused_yaw);
}

// Hoven's turret keeps the turn on a tick it aims and has it taken back on one it does not.
void test_hoven_turret() {
    const HookedUpdate hoven = hooked_update(g_host->hoven_hook);

    // Hoven's turret (state 4): the pitch at pvars +0x74, positive up; kept on a tick it aims,
    // taken back (with its quaternion) on one it does not.
    man_turret(4);
    turret_mouse(0.0f, 0.0f, hoven);
    turret_mouse(30.0f, -20.0f, hoven);
    const float hoven_yaw = at<float>(kTurretMoby + 0x48u);
    const float hoven_pitch = at<float>(kTurretVars + 0x74u);

    CHECK(hoven_yaw < 0.0f && hoven_pitch > 0.0f && at<float>(kTurretVars + 0x1Cu) == 1.0f);
    g_host->hoven_aims = false;
    at<float>(kTurretVars + 0x1Cu) = 0.5f;
    turret_mouse(30.0f, -20.0f, hoven);
    CHECK(close_to(g_host->turret_yaw, 2.0f * hoven_yaw));  // the update saw the turn
    CHECK(
        at<float>(kTurretMoby + 0x48u) == hoven_yaw && at<float>(kTurretVars + 0x74u) == hoven_pitch
    );
    CHECK(at<float>(kTurretVars + 0x1Cu) == 0.5f);
    g_host->hoven_aims = true;

    // Out of the turret: after a few ticks with no manned turret the mouse is the camera's again.
    for (int i = 0; i < 4; ++i) {
        tick();
        read_pad();
    }
}

// The turrets the hero sits in, aimed by the mouse itself: the tick's motion turns the turret by
// the camera's angle per pixel (mouse right to the right, mouse up looking up) before the game's
// update, within its pitch range, and leaves the camera alone; not manned, or with no motion, the
// update gets the turret as it was. Hoven's turn is taken back on a tick it does not aim.
void turrets() {
    g_host->turret_vars = kTurretVars;
    CHECK(
        g_host->cannon_hook != nullptr && g_host->turret_hook != nullptr
        && g_host->hoven_hook != nullptr
    );
    test_cannon_turret();
    test_gaspar_turret();
    test_hoven_turret();
}

// The follow camera's target (Ratchet) and orbit (the eye west of him and above: it looks east).
constexpr kbm::Vec3 kFollowTarget{10.0f, 20.0f, 5.0f};
constexpr kbm::Vec3 kFollowOrbit{-4.0f, 0.0f, 1.0f};

// Makes the follow camera the camera in use, at rest at its target and orbit, with no lock.
void follow_camera_at_rest() {
    use_camera(kCamera, 0);
    set_vec(disc().cameras + OPENRAC_KBM_CAMERAS_UP, {0.0f, 0.0f, 1.0f});
    set_vec(kCameraState + OPENRAC_KBM_FOLLOW_TARGET, kFollowTarget);
    set_vec(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT, kFollowOrbit);
    set_vec(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT_SMOOTH, kFollowOrbit);
    set_vec(kCameraState + OPENRAC_KBM_FOLLOW_EYE, kbm::plus(kFollowTarget, kFollowOrbit));
    at<std::int32_t>(kCameraState + OPENRAC_KBM_FOLLOW_LOCKS) = 0;
}

// Returns the orbit turned by 30 pixels of mouse to the right at the default tuning.
kbm::Vec3 turned_orbit() {
    const kbm::LookTuning tuning{};

    return kbm::rotate(kFollowOrbit, kbm::kWorldUp, kbm::DirectLook::yaw(30.0f, 0.0f, tuning));
}

// Mouse right turns the follow camera's orbit, its smoothed copy and the eye about up, by the
// tick's motion only, with no stick.
void test_follow_camera_turns() {
    const KbmDisc& d = disc();
    const HookedUpdate camera = hooked_update(g_host->camera_hook);

    follow_camera_at_rest();
    at<std::int32_t>(d.tilt_invert) = 0;
    at<float>(d.pad_sticks + 4u) = 0.0f;

    // Mouse right: no stick; the hook point turns the orbit, its smoothed copy and the eye's last
    // place by the tick's motion, about up, the view to the right (south).
    tick();
    g_host->input.mouse_dx = 30.0f;
    const Report r = read_pad();

    CHECK(r.bytes[2] == 0x80 && r.bytes[3] == 0x80);
    camera(kCamera);
    const kbm::Vec3 turned = turned_orbit();
    const kbm::Vec3 o = vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT);

    CHECK(close_to(o.x, turned.x) && close_to(o.y, turned.y) && close_to(o.z, turned.z));
    CHECK(-o.y < -0.1f);  // the view (eye to Ratchet) turned south: right
    CHECK(close_to(vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT_SMOOTH).y, turned.y));
    CHECK(close_to(vec_at(kCameraState + OPENRAC_KBM_FOLLOW_EYE).y, kFollowTarget.y + turned.y));
    CHECK(at<float>(d.pad_sticks + 4u) == 0.0f);  // no tilt asked for: the stick's y untouched
    // The motion is the tick's: the next call has none.
    camera(kCamera);
    CHECK(close_to(vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT).y, turned.y));
}

// The frames before the next tick show its turn already (frontend/mouse_turn.h): exactly the
// turn the tick makes for the same motion, about the camera block's up.
void test_frame_mouse_turn() {
    const HookedUpdate camera = hooked_update(g_host->camera_hook);
    const kbm::LookTuning tuning{};
    const kbm::Vec3 turned = turned_orbit();
    openrac::frontend::MouseTurn t;

    CHECK(g_host->mouse_turn != nullptr && g_host->mouse_turn(30.0f, -40.0f, &t));
    CHECK(close_to(t.yaw, kbm::DirectLook::yaw(30.0f, -40.0f, tuning)));
    CHECK(close_to(t.pitch, kbm::DirectLook::pitch(30.0f, -40.0f, tuning)) && t.pitch < 0.0f);
    CHECK(!t.first_person && t.up[2] == 1.0f && t.pitch_limit > 0.9f);
    // A lock of the game's on the turn stops it here too.
    at<std::int32_t>(kCameraState + OPENRAC_KBM_FOLLOW_LOCKS) = 1;
    camera(kCamera);
    CHECK(g_host->mouse_turn(30.0f, 0.0f, &t) && t.yaw == 0.0f);
    at<std::int32_t>(kCameraState + OPENRAC_KBM_FOLLOW_LOCKS) = 0;
    set_vec(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT, turned);
    set_vec(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT_SMOOTH, turned);
    set_vec(kCameraState + OPENRAC_KBM_FOLLOW_EYE, kbm::plus(kFollowTarget, turned));
    camera(kCamera);
    // The gamepad's stick has the camera: no turn of the mouse's.
    tick();
    read_pad(0xFF);
    CHECK(!g_host->mouse_turn(30.0f, 0.0f, &t));
    tick();
    read_pad();
    camera(kCamera);
    CHECK(g_host->mouse_turn(30.0f, 0.0f, &t));
    // The sensitivity changed while the game runs (the menu, the launcher): used at once.
    const float one = t.yaw;

    g_host->sensitivity = 2.0;
    CHECK(g_host->settings_fn != nullptr);
    g_host->settings_fn(g_host->settings_user);
    CHECK(g_host->mouse_turn(30.0f, 0.0f, &t) && close_to(t.yaw, 2.0f * one));
    g_host->sensitivity = 1.0;
    g_host->settings_fn(g_host->settings_user);
    // Low-latency mouse camera off (the default): the frames are the interpolated camera.
    g_host->low_latency = false;
    g_host->settings_fn(g_host->settings_user);
    CHECK(!g_host->mouse_turn(30.0f, 0.0f, &t));
    g_host->low_latency = true;
    g_host->settings_fn(g_host->settings_user);
}

// Mouse up tilts the follow camera and asks the game to hold it, the same way with the game's
// invert on, and the tilt stays at rest.
void test_follow_camera_tilts() {
    const KbmDisc& d = disc();
    const HookedUpdate camera = hooked_update(g_host->camera_hook);
    const kbm::LookTuning tuning{};

    // Mouse up: the eye goes down (the view looks up), and the game is asked to hold it there.
    const float before =
        kbm::elevation(vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT), kbm::kWorldUp);

    tick();
    g_host->input.mouse_dy = -40.0f;
    const Report r = read_pad();

    CHECK(r.bytes[3] == 0x80);
    camera(kCamera);
    const float after =
        kbm::elevation(vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT), kbm::kWorldUp);

    CHECK(close_to(after, before + kbm::DirectLook::pitch(0.0f, -40.0f, tuning)) && after < before);
    const float w = at<float>(kCameraState + OPENRAC_KBM_FOLLOW_TILT);

    CHECK(
        close_to(w, kbm::follow_target_of(after))
        && at<float>(kCameraState + OPENRAC_KBM_FOLLOW_TILT_RATE) == 0.0f
    );
    CHECK(close_to(at<float>(d.pad_sticks + 4u), kbm::follow_stick_for(w, false)));
    // The game's vertical invert on: the same mouse, the same way; only the stick's y written flips.
    at<std::int32_t>(d.tilt_invert) = 1;
    tick();
    g_host->input.mouse_dy = -40.0f;
    read_pad();
    camera(kCamera);
    const float again =
        kbm::elevation(vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT), kbm::kWorldUp);

    CHECK(again < after - 0.01f);
    CHECK(close_to(
        at<float>(d.pad_sticks + 4u), kbm::follow_stick_for(kbm::follow_target_of(again), true)
    ));
    // At rest the tilt stays (Camera tilt: Stays): the target asked for again each tick.
    at<float>(d.pad_sticks + 4u) = 0.0f;
    tick();
    read_pad();
    camera(kCamera);
    CHECK(close_to(
        at<float>(d.pad_sticks + 4u), kbm::follow_stick_for(kbm::follow_target_of(again), true)
    ));
    CHECK(close_to(
        kbm::elevation(vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT), kbm::kWorldUp), again
    ));
    at<std::int32_t>(d.tilt_invert) = 0;
}

// The pad's right stick off centre, or the game's lock on turning, leaves the mouse no turn.
void test_follow_camera_gives_way() {
    const KbmDisc& d = disc();
    const HookedUpdate camera = hooked_update(g_host->camera_hook);

    // The pad's right stick off centre: the camera is the pad's; the mouse's hold lets go.
    const kbm::Vec3 still = vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT);

    at<float>(d.pad_sticks + 4u) = 0.25f;
    tick();
    g_host->input.mouse_dx = 30.0f;
    const Report r = read_pad(0xF0);

    CHECK(r.bytes[2] == 0xF0);
    camera(kCamera);
    CHECK(
        vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT).y == still.y
        && at<float>(d.pad_sticks + 4u) == 0.25f
    );
    tick();
    read_pad();
    camera(kCamera);
    CHECK(at<float>(d.pad_sticks + 4u) == 0.25f);  // not held any more
    // The game's lock on turning (a camera volume's) stops the mouse's turn too.
    at<std::int32_t>(kCameraState + OPENRAC_KBM_FOLLOW_LOCKS) = 1;
    tick();
    g_host->input.mouse_dx = 30.0f;
    read_pad();
    camera(kCamera);
    CHECK(vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT).y == still.y);
    at<std::int32_t>(kCameraState + OPENRAC_KBM_FOLLOW_LOCKS) = 0;
}

// In first person the mouse turns and tilts the view before the game's update, up to the game's
// 64 degrees.
void test_first_person_turn() {
    const KbmDisc& d = disc();
    const kbm::LookTuning tuning{};

    // First person (camera 4): the way it looks turned and tilted before the game's update, its
    // tilt kept where the game keeps it; no stick.
    use_camera(kCamera, OPENRAC_KBM_CAMERA_FIRST_PERSON);
    set_vec(kCamera, {1.0f, 0.0f, 0.0f});  // looking east
    at<float>(kCameraState + OPENRAC_KBM_FIRST_PERSON_TILT) = 0.0f;
    at<std::uint32_t>(d.hero + OPENRAC_KBM_HERO_MOBY) = 0;  // no moby: up is the world's
    tick();
    g_host->input.mouse_dx = 30.0f;
    g_host->input.mouse_dy = -30.0f;
    const Report r = read_pad();

    CHECK(r.bytes[2] == 0x80 && r.bytes[3] == 0x80);
    const kbm::Vec3 look = vec_at(kCamera);

    CHECK(look.y < -0.01f && look.z > 0.01f);  // right, and up
    CHECK(close_to(kbm::length(look), 1.0f));
    const float tilt = at<float>(kCameraState + OPENRAC_KBM_FIRST_PERSON_TILT);

    CHECK(close_to(tilt, kbm::DirectLook::pitch(30.0f, -30.0f, tuning)) && tilt < 0.0f);
    CHECK(close_to(kbm::elevation(look, kbm::kWorldUp), -tilt));

    // It stops at the game's 64 degrees.
    for (int i = 0; i < 40; ++i) {
        tick();
        g_host->input.mouse_dy = -100.0f;
        read_pad();
    }

    CHECK(close_to(
        at<float>(kCameraState + OPENRAC_KBM_FIRST_PERSON_TILT), -kbm::kFirstPersonTiltLimit
    ));
    CHECK(
        close_to(kbm::elevation(vec_at(kCamera), kbm::kWorldUp), kbm::kFirstPersonTiltLimit, 1e-3f)
    );
}

// Any other camera (a scene's own) gets the mouse as the right stick.
void test_other_camera_is_the_stick() {
    // Any other camera (a scene's own): the mouse as the right stick, as before.
    use_camera(kCamera, 7);

    // Ticks with no follow camera hook, so the mod no longer counts that camera as in use.
    for (int i = 0; i < 4; ++i) {  // the follow camera's hook has not run for a while
        tick();
        read_pad();
    }

    tick();
    g_host->input.mouse_dx = 24.0f;
    read_pad();
    tick();
    g_host->input.mouse_dx = 24.0f;
    const Report r = read_pad();

    CHECK(kbm::game_axis(r.bytes[2]) == 1.0f);
    use_camera(0, 0);
}

// The follow camera and the first-person view turned by the mouse itself: at once and in
// proportion, mouse right to the right and mouse up looking up whatever the game's invert option,
// the tilt held through the game's own target, the pad's stick and the game's locks left alone.
void direct_camera() {
    test_follow_camera_turns();
    test_frame_mouse_turn();
    test_follow_camera_tilts();
    test_follow_camera_gives_way();
    test_first_person_turn();
    test_other_camera_is_the_stick();
}

// Sets the "gyro" setting to `when` and tells the mod the settings changed.
void set_gyro_when(const char* when) {
    g_host->gyro = when;
    g_host->settings_fn(g_host->settings_user);
}

// With the gyro always on, it turns the follow camera with the cursor free, and the mouse's
// motion beside it is not counted.
void test_gyro_always() {
    const HookedUpdate camera = hooked_update(g_host->camera_hook);

    // Always: 0.05 rad right with the cursor free, the kFollowOrbit turned by exactly that.
    set_gyro_when("always");
    g_host->gyro_available = true;
    follow_camera_at_rest();
    tick();
    g_host->input.captured = 0;
    g_host->gyro_yaw = -0.05f;
    const Report r = read_pad();

    CHECK(r.bytes[2] == 0x80);
    camera(kCamera);
    const kbm::Vec3 turned = kbm::rotate(kFollowOrbit, kbm::kWorldUp, -0.05f);
    const kbm::Vec3 o = vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT);

    CHECK(close_to(o.x, turned.x) && close_to(o.y, turned.y));
    // The cursor free: the mouse's motion beside it is not counted.
    follow_camera_at_rest();
    tick();
    g_host->input.captured = 0;
    g_host->input.mouse_dx = 200.0f;
    g_host->gyro_yaw = 0.0f;
    read_pad();
    camera(kCamera);
    CHECK(close_to(vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT).y, kFollowOrbit.y));
}

// Only while aiming, the gyro turns the first-person view but not the follow camera; off, it
// turns nothing.
void test_gyro_while_aiming() {
    const KbmDisc& d = disc();
    const HookedUpdate camera = hooked_update(g_host->camera_hook);

    // Only while aiming: the follow camera without L1 or L2 does not turn.
    set_gyro_when("aiming");
    follow_camera_at_rest();
    tick();
    g_host->input.captured = 0;
    g_host->gyro_yaw = -0.05f;
    read_pad();
    camera(kCamera);
    CHECK(close_to(vec_at(kCameraState + OPENRAC_KBM_FOLLOW_ORBIT).y, kFollowOrbit.y));
    // First person counts as aiming: the view turns right and looks up.
    use_camera(kCamera, OPENRAC_KBM_CAMERA_FIRST_PERSON);
    set_vec(kCamera, {1.0f, 0.0f, 0.0f});
    at<float>(kCameraState + OPENRAC_KBM_FIRST_PERSON_TILT) = 0.0f;
    at<std::uint32_t>(d.hero + OPENRAC_KBM_HERO_MOBY) = 0;
    tick();
    g_host->input.captured = 0;
    g_host->gyro_yaw = -0.05f;
    g_host->gyro_pitch = 0.05f;
    read_pad();
    const kbm::Vec3 look = vec_at(kCamera);

    CHECK(look.y < -0.01f && look.z > 0.01f);
    CHECK(close_to(at<float>(kCameraState + OPENRAC_KBM_FIRST_PERSON_TILT), -0.05f));

    // Off: nothing, whatever the gyro says.
    set_gyro_when("off");
    set_vec(kCamera, {1.0f, 0.0f, 0.0f});
    at<float>(kCameraState + OPENRAC_KBM_FIRST_PERSON_TILT) = 0.0f;
    tick();
    read_pad();
    CHECK(vec_at(kCamera).y == 0.0f);

    g_host->gyro_available = false;
    g_host->gyro_yaw = 0.0f;
    g_host->gyro_pitch = 0.0f;
    use_camera(0, 0);
}

// The gyro turns the follow camera and the first-person view as the mouse does, with the cursor
// free; "only while aiming" is first person or L1/L2 held.
void gyro_camera() {
    test_gyro_always();
    test_gyro_while_aiming();
}

// The font bank's address in the test's memory: three fonts' texels, then their palette.
constexpr std::uint32_t kPromptBank = 0x001A0000u;

// Puts the game's three fonts and their palette in the test's memory, with the tab pictures the
// game draws in.
void set_up_prompt_fonts() {
    const KbmDisc& d = disc();

    std::memcpy(g_host->memory.data() + d.font_bank, &kPromptBank, 4);

    // The font table's three fonts, each pointing at its own texels and the palette after them.
    for (std::uint32_t f = 0; f < 3; ++f) {
        const std::uint16_t texels =
            static_cast<std::uint16_t>(f * openrac::key_prompts::kFontBytes / 16);
        const std::uint16_t clut =
            static_cast<std::uint16_t>(3 * openrac::key_prompts::kFontBytes / 16);
        std::memcpy(
            g_host->memory.data() + d.font_table + std::size_t{16} * (f + 1) + 8, &texels, 2
        );
        std::memcpy(
            g_host->memory.data() + d.font_table + std::size_t{16} * (f + 1) + 0xA, &clut, 2
        );
    }

    // The fonts' texels get a repeating pattern of 32 values, so a drawn cell shows as a change.
    for (std::uint32_t i = 0; i < 3 * openrac::key_prompts::kFontBytes; ++i) {
        g_host->memory[kPromptBank + i] = static_cast<std::uint8_t>(i % 32);
    }

    // Each font gets the game's tab pictures drawn in.
    for (std::uint32_t f = 0; f < 3; ++f) {
        draw_tabs(
            g_host->memory.data() + kPromptBank + std::size_t{f} * openrac::key_prompts::kFontBytes
        );
    }

    // The palette: grey levels, entry 0 clear.
    for (std::uint32_t i = 1; i < 256; ++i) {
        std::uint8_t* e = g_host->memory.data() + kPromptBank
                          + std::size_t{3} * openrac::key_prompts::kFontBytes + std::size_t{4} * i;

        e[0] = e[1] = e[2] = static_cast<std::uint8_t>(i);
        e[3] = 0x80;
    }
}

// The game's fonts (key_prompts.h) in the test's memory: the Cross cell shows Space while the
// keyboard and mouse are in use, the game's own again on the gamepad or with the setting off.
void prompts() {
    const KbmDisc& d = disc();

    set_up_prompt_fonts();
    const std::vector<std::uint8_t> game(
        g_host->memory.begin() + kPromptBank, g_host->memory.begin() + kPromptBank + 0x18400
    );
    const auto unchanged = [&] {
        return std::equal(game.begin(), game.end(), g_host->memory.begin() + kPromptBank);
    };
    const auto cross_painted = [&] {
        return std::memcmp(
                   g_host->memory.data() + kPromptBank + std::size_t{96} * 256,
                   game.data() + std::size_t{96} * 256,
                   24
               )
               != 0;
    };

    const openrac_api api = make_api();

    CHECK(openrac::keyboard_mouse::load(&api, reinterpret_cast<openrac_mod*>(1)) == 0);
    at<std::int32_t>(d.level_mode) = 0;

    // The gamepad: the game's icons.
    g_host->keyboard_mouse_in_use = false;
    tick();
    read_pad();
    CHECK(unchanged());

    // The keyboard and mouse: the keys, handed on for the mods' labels too.
    g_host->keyboard_mouse_in_use = true;
    tick();
    read_pad();
    CHECK(cross_painted());
    CHECK(!g_host->prompt_keys[0].empty());

    // Back on the gamepad: every byte as the game had it, and no keys.
    g_host->keyboard_mouse_in_use = false;
    tick();
    read_pad();
    CHECK(unchanged());
    CHECK(g_host->prompt_keys[0].empty());

    // The setting off: the game's icons on the keyboard too.
    g_host->prompts = false;
    g_host->keyboard_mouse_in_use = true;
    CHECK(openrac::keyboard_mouse::load(&api, reinterpret_cast<openrac_mod*>(1)) == 0);
    tick();
    read_pad();
    CHECK(unchanged());
    g_host->prompts = true;
    g_host->keyboard_mouse_in_use = false;
    std::memset(g_host->memory.data() + d.font_bank, 0, 4);
}

// The mod reports its id and interface and loads on either disc with that disc's names.
void test_loads_on_each_disc() {
    const auto query = openrac::keyboard_mouse::query;
    const auto load = openrac::keyboard_mouse::load;
    openrac_mod_info info{};

    info.size = sizeof info;
    query(&info);
    CHECK(
        std::strcmp(info.id, "keyboard-mouse") == 0 && info.api_major == OPENRAC_MOD_API_MAJOR
        && info.api_minor == OPENRAC_MOD_API_MINOR
    );

    // The mod loads on either disc and finds each one's functions by that disc's names.
    for (const char* version : {"ntsc", "pal"}) {
        g_host->version = version;
        g_host->functions.clear();
        g_host->taken = 0;
        const openrac_api api = make_api();

        CHECK(load(&api, reinterpret_cast<openrac_mod*>(1)) == 0);
        CHECK(g_host->failed.empty());
        CHECK(g_host->taken == (OPENRAC_INPUT_KEYBOARD | OPENRAC_INPUT_MOUSE));
        CHECK(g_host->pad != nullptr && g_host->camera_hook != nullptr);
        CHECK(g_host->functions.size() == 6 && g_host->functions[2] == disc().camera_look_along);
        CHECK(
            g_host->functions[3] == disc().grid_update && g_host->functions[4] == disc().list_update
        );
        CHECK(g_host->functions[5] == disc().map_screen);
    }
}

// The mod refuses another game, and loads again on this one after it.
void test_another_game_is_refused() {
    const auto load = openrac::keyboard_mouse::load;
    openrac_api other = make_api();

    other.game = "rac2";
    g_host->failed.clear();
    CHECK(load(&other, reinterpret_cast<openrac_mod*>(1)) != 0 && !g_host->failed.empty());
    g_host->failed.clear();
    const openrac_api api = make_api();

    CHECK(load(&api, reinterpret_cast<openrac_mod*>(1)) == 0);
}

// In play, keys and the mouse give the pad's stick and buttons, and the mouse acts only when
// captured.
void test_keys_and_mouse_in_play() {
    const KbmDisc& d = disc();

    at<std::int32_t>(d.level_mode) = 0;  // in play

    // W and Space: the left stick up, Cross held; the cursor captured.
    tick();
    hold(26);
    hold(44);
    Report r = read_pad();

    CHECK(kbm::game_axis(r.bytes[5]) == -1.0f && r.bytes[4] == 0x80);
    CHECK(r.held(kbm::kCross) && !r.held(kbm::kCircle));
    CHECK(g_host->capture == 1);
    // The same tick read again (the second port, a second read): the same report.
    const Report again = read_pad();

    CHECK(std::memcmp(again.bytes, r.bytes, 18) == 0);

    // Left click fires; the mouse moving right turns the camera right.
    tick();
    g_host->input.mouse_held = OPENRAC_MOUSE_LEFT;
    g_host->input.mouse_dx = 24.0f;
    r = read_pad();
    tick();
    g_host->input.mouse_held = OPENRAC_MOUSE_LEFT;
    g_host->input.mouse_dx = 24.0f;
    r = read_pad();
    CHECK(r.held(kbm::kCircle));
    CHECK(kbm::game_axis(r.bytes[2]) == 1.0f);
    // Not captured (the window just got focus back): the mouse does nothing.
    tick();
    g_host->input.captured = 0;
    g_host->input.mouse_held = OPENRAC_MOUSE_LEFT;
    g_host->input.mouse_dx = 50.0f;
    r = read_pad();
    CHECK(!r.held(kbm::kCircle) && r.bytes[2] == 0x80);
}

// Right click holds Triangle and points the ring's slot with the mouse by the left stick.
void test_quick_select_ring() {
    // Right click held: Triangle held, the mouse pointing the ring's slot by the left stick.
    tick();
    g_host->input.mouse_held = OPENRAC_MOUSE_RIGHT;
    g_host->input.mouse_pressed = OPENRAC_MOUSE_RIGHT;
    hold(26);  // W held: the ring takes the left stick over
    Report r = read_pad();

    CHECK(r.held(kbm::kTriangle) && r.bytes[4] == 0x80 && r.bytes[5] == 0x80);
    tick();
    g_host->input.mouse_held = OPENRAC_MOUSE_RIGHT;
    g_host->input.mouse_dx = 45.0f;
    g_host->input.mouse_dy = 45.0f;
    r = read_pad();
    CHECK(r.held(kbm::kTriangle));
    CHECK(kbm::ring_slot(kbm::game_axis(r.bytes[4]), kbm::game_axis(r.bytes[5])) == 3);
    CHECK(r.bytes[2] == 0x80);  // the camera stays still while the ring is open
    tick();                     // let go: Triangle up, the game takes the slot
    r = read_pad();
    CHECK(!r.held(kbm::kTriangle) && r.bytes[4] == 0x80);
}

// A number key puts its Quick Select slot's item in hand and the wheel goes on from it, but not
// in a vehicle.
void test_number_keys_and_wheel() {
    const KbmDisc& d = disc();
    const std::uint32_t hero = d.hero;

    // 3: the item in the Quick Select's third slot, put in hand; the wheel goes on from it.
    for (int i = 0; i < 8; ++i) {
        at<std::int32_t>(d.quick_select + 4u * static_cast<std::uint32_t>(i)) = 0;
    }

    at<std::int32_t>(d.quick_select + 4u * 2u) = 0x0B;
    at<std::int32_t>(d.quick_select + 4u * 5u) = 0x15;

    at<std::int32_t>(hero + OPENRAC_KBM_HERO_ITEM) = 0x08;
    at<std::int32_t>(hero + OPENRAC_KBM_HERO_PENDING) = 0;
    tick();
    press(32);
    read_pad();
    CHECK(at<std::int32_t>(hero + OPENRAC_KBM_HERO_PENDING) == 0x0B);
    tick();
    g_host->input.wheel_y = -1.0f;  // down: the next
    read_pad();
    CHECK(at<std::int32_t>(hero + OPENRAC_KBM_HERO_PENDING) == 0x15);
    // In a vehicle the number keys do nothing.
    at<std::int32_t>(hero + OPENRAC_KBM_HERO_PENDING) = 0;
    at<std::uint8_t>(hero + OPENRAC_KBM_HERO_VEHICLE) = 1;
    tick();
    press(32);
    read_pad();
    CHECK(at<std::int32_t>(hero + OPENRAC_KBM_HERO_PENDING) == 0);
    at<std::uint8_t>(hero + OPENRAC_KBM_HERO_VEHICLE) = 0;
}

// Escape pauses and goes back, and on the pause screen the menu keys and a click over the game
// are the menu's buttons.
void test_pause_keys() {
    const KbmDisc& d = disc();

    // Escape pauses (Start). Still held as the pause menu opens, it does not also go back there;
    // let go and pressed again, it does (Triangle). On the pause screen the cursor goes, Enter and
    // Space confirm (Cross), Backspace goes back, the arrows are the d-pad, and a left click over
    // the game is Cross; the play binds of the mouse (Fire's Circle) do nothing there.
    tick();
    press(41);
    Report r = read_pad();

    CHECK(r.held(kbm::kStart));
    at<std::int32_t>(d.level_mode) = 3;
    tick();
    hold(41);
    r = read_pad();
    CHECK(!r.held(kbm::kTriangle) && !r.held(kbm::kStart) && g_host->capture == 0);
    tick();
    r = read_pad();
    tick();
    press(41);
    r = read_pad();
    CHECK(r.held(kbm::kTriangle) && !r.held(kbm::kStart));
    tick();
    press(40);
    hold(82);
    r = read_pad();
    CHECK(r.held(kbm::kCross) && r.held(kbm::kUp) && !r.held(kbm::kCircle));
    tick();
    press(44);
    r = read_pad();
    CHECK(r.held(kbm::kCross));
    tick();
    press(42);
    r = read_pad();
    CHECK(r.held(kbm::kTriangle));
    tick();
    g_host->input.captured = 0;
    g_host->input.pointer_inside = 1;
    g_host->input.mouse_held = g_host->input.mouse_pressed = OPENRAC_MOUSE_LEFT;
    r = read_pad();
    CHECK(r.held(kbm::kCross) && !r.held(kbm::kCircle));
    tick();
    g_host->input.captured = 0;
    g_host->input.mouse_held = OPENRAC_MOUSE_LEFT;  // the cursor off the game's picture: nothing
    g_host->input.pointer_inside = 0;
    r = read_pad();
    CHECK(!r.held(kbm::kCross));
}

// A tapped key presses for one tick, a held arrow repeats, and each wheel notch is one press.
void test_menu_repeats() {
    // A key tapped between two ticks (down and up again) still presses for one.
    tick();
    g_host->input.keys[40] = OPENRAC_KEY_PRESSED;
    Report r = read_pad();

    CHECK(r.held(kbm::kCross));
    // A held arrow repeats: let go one tick in six after 24.
    int ups = 0;
    bool was = false;

    // Sixty ticks of the arrow held, counting the ticks Up starts again.
    for (int i = 0; i < 60; ++i) {
        tick();
        hold(82);
        r = read_pad();

        // Up held now and not the tick before is one press as the game sees it.
        if (r.held(kbm::kUp) && !was) {
            ++ups;
        }

        was = r.held(kbm::kUp);
    }

    CHECK(ups == 6);  // the press, then once after each tick let go (at 30, 36, 42, 48 and 54)
    // The wheel: each notch one press, let go between.
    tick();
    g_host->input.pointer_inside = 1;
    g_host->input.captured = 0;
    g_host->input.wheel_y = -1.0f;
    r = read_pad();
    CHECK(r.held(kbm::kDown));
    tick();
    g_host->input.pointer_inside = 1;
    g_host->input.captured = 0;
    g_host->input.wheel_y = -1.0f;
    r = read_pad();
    CHECK(!r.held(kbm::kDown));  // let go between
    tick();
    r = read_pad();
    CHECK(r.held(kbm::kDown));
}

// The pause menu page's widgets in the test's memory: the page, its two text lists and the
// first list's items.
constexpr std::uint32_t kPausePage = 0x00180000u;
constexpr std::uint32_t kPauseList0 = 0x00181000u;
constexpr std::uint32_t kPauseList1 = 0x00182000u;
constexpr std::uint32_t kPauseItems = 0x00183000u;

// Starts a tick with the free cursor at (`gx`, `gy`) on the game's screen, moved this tick.
void point_pause_page(float gx, float gy) {
    tick();
    g_host->input.captured = 0;
    g_host->input.pointer_inside = 1;
    g_host->input.pointer_x = gx / kbm::kScreenWidth;
    g_host->input.pointer_y = gy / kbm::kScreenHeight;
    g_host->input.mouse_dx = 1.0f;
}

// Puts the pause menu's page in the test's memory: two text lists, the second below the first.
void set_up_pause_page() {
    const KbmDisc& d = disc();

    at<std::uint32_t>(d.page_menu + 4u) = kPausePage;
    at<std::uint32_t>(kPausePage + OPENRAC_KBM_PAGE_FOCUS) = kPauseList0;
    at<std::uint32_t>(kPausePage + OPENRAC_KBM_PAGE_WIDGETS) = kPauseList0;
    at<std::uint32_t>(kPausePage + OPENRAC_KBM_PAGE_WIDGETS + 4u) = kPauseList1;
    at<std::uint32_t>(kPausePage + OPENRAC_KBM_PAGE_PENDING) = 0;
    const std::int32_t r0[4] = {100, 100, 200, 100};  // a list of three rows: 25 apart from y 125
    const std::int32_t r1[4] = {100, 250, 200, 40};

    std::memcpy(g_host->memory.data() + kPauseList0 + OPENRAC_KBM_WIDGET_RECT, r0, 16);
    std::memcpy(g_host->memory.data() + kPauseList1 + OPENRAC_KBM_WIDGET_RECT, r1, 16);
    at<std::uint32_t>(kPauseList0 + OPENRAC_KBM_LIST_ITEMS) = kPauseItems;
    at<std::int32_t>(kPauseList0 + OPENRAC_KBM_LIST_SELECTED) = 0;
    // Two text lists, the second below the first (the first's down link).
    at<std::uint32_t>(kPauseList0) = kListCode;
    at<std::uint32_t>(kPauseList0 + OPENRAC_KBM_LIST_DOWN) = kPauseList1;
    at<std::uint32_t>(kPauseList1) = kListCode;
    at<std::uint32_t>(kPauseList1 + OPENRAC_KBM_LIST_UP) = kPauseList0;

    // The list's three items, with the ids 10, 11 and 12.
    for (int i = 0; i < 3; ++i) {
        at<std::int16_t>(kPauseItems + OPENRAC_KBM_LIST_ITEM_SIZE * static_cast<std::uint32_t>(i)) =
            static_cast<std::int16_t>(10 + i);
    }
}

// The pause menu's page under the mouse: over an item not focused, the focus moves there (the
// page's pending focus, as the d-pad asks for it); over the focused list's third row, the d-pad
// steps the selection down to it.
void test_pause_page_mouse() {
    point_pause_page(150.0f, 270.0f);  // over the second item
    read_pad();
    CHECK(at<std::uint32_t>(kPausePage + OPENRAC_KBM_PAGE_PENDING) == kPauseList1);
    at<std::uint32_t>(kPausePage + OPENRAC_KBM_PAGE_PENDING) = 0;
    point_pause_page(150.0f, 176.0f);  // over the list's third row
    Report r = read_pad();

    CHECK(r.held(kbm::kDown));
    at<std::int32_t>(kPauseList0 + OPENRAC_KBM_LIST_SELECTED) = 1;
    tick();
    g_host->input.captured = 0;
    r = read_pad();  // let go
    point_pause_page(150.0f, 176.0f);
    r = read_pad();
    CHECK(r.held(kbm::kDown));
    at<std::int32_t>(kPauseList0 + OPENRAC_KBM_LIST_SELECTED) = 2;
    tick();
    r = read_pad();
    point_pause_page(150.0f, 177.0f);  // on it: nothing more
    r = read_pad();
    CHECK(!r.held(kbm::kDown) && !r.held(kbm::kUp));
    // A click on the other item: focus first, then Cross.
    point_pause_page(150.0f, 270.0f);
    g_host->input.mouse_held = g_host->input.mouse_pressed = OPENRAC_MOUSE_LEFT;
    r = read_pad();
    CHECK(
        !r.held(kbm::kCross)
        && at<std::uint32_t>(kPausePage + OPENRAC_KBM_PAGE_PENDING) == kPauseList1
    );
    at<std::uint32_t>(kPausePage + OPENRAC_KBM_PAGE_FOCUS) = kPauseList1;
    at<std::uint32_t>(kPausePage + OPENRAC_KBM_PAGE_PENDING) = 0;
    bool crossed = false;

    // The click turns into Cross within a few ticks; the loop ends when it does.
    for (int i = 0; i < 6 && !crossed; ++i) {
        tick();
        g_host->input.captured = 0;
        crossed = read_pad().held(kbm::kCross);
    }

    CHECK(crossed);
}

// The map focused (its handler DrawMapScreen): Enter travels (Circle), Space turns the
// page (Cross), Escape goes back, a click drags the map (no button); E is Circle on any
// page.
void test_pause_page_map() {
    const KbmDisc& d = disc();

    at<std::uint32_t>(kPauseList1 + 4u) = kMapCode;
    tick();
    g_host->input.captured = 0;
    read_pad();
    tick();
    g_host->input.captured = 0;
    press(40);
    Report r = read_pad();

    CHECK(r.held(kbm::kCircle) && !r.held(kbm::kCross));
    tick();
    g_host->input.captured = 0;
    press(44);
    r = read_pad();
    CHECK(r.held(kbm::kCross) && !r.held(kbm::kCircle));
    tick();
    g_host->input.captured = 0;
    g_host->input.pointer_inside = 1;
    g_host->input.mouse_held = g_host->input.mouse_pressed = OPENRAC_MOUSE_LEFT;
    r = read_pad();
    CHECK(!r.held(kbm::kCircle) && !r.held(kbm::kCross));
    tick();
    r = read_pad();
    tick();
    press(41);
    r = read_pad();
    CHECK(r.held(kbm::kTriangle));
    // A level's copy of the handler, at another address, is the map too.
    at<std::uint32_t>(kPauseList1 + 4u) = kMapCopyCode;
    tick();
    r = read_pad();
    tick();
    g_host->input.captured = 0;
    press(40);
    r = read_pad();
    CHECK(r.held(kbm::kCircle) && !r.held(kbm::kCross));
    tick();
    r = read_pad();
    at<std::uint32_t>(kPauseList1 + 4u) = 0;
    tick();
    r = read_pad();
    tick();
    press(8);  // E
    r = read_pad();
    CHECK(r.held(kbm::kCircle) && !r.held(kbm::kCross));
    at<std::uint32_t>(d.page_menu + 4u) = 0;
}

// The Quick Select page's widgets in the test's memory: the page, two item grids, a label and the
// item preview.
constexpr std::uint32_t kQuickPage = 0x00188000u;
constexpr std::uint32_t kQuickGrid0 = 0x00189000u;
constexpr std::uint32_t kQuickGrid1 = 0x0018A000u;
constexpr std::uint32_t kQuickLabel = 0x0018B000u;
constexpr std::uint32_t kQuickPreview = 0x0018C000u;

// Starts a tick with the free cursor at (`gx`, `gy`), moved this tick, and the left button clicked
// when `click`.
void point_quick_select(float gx, float gy, bool click) {
    tick();
    g_host->input.captured = 0;
    g_host->input.pointer_inside = 1;
    g_host->input.pointer_x = gx / kbm::kScreenWidth;
    g_host->input.pointer_y = gy / kbm::kScreenHeight;
    g_host->input.mouse_dx = 1.0f;
    g_host->input.mouse_held = g_host->input.mouse_pressed = click ? OPENRAC_MOUSE_LEFT : 0;
}

// Puts the Quick Select page in the test's memory: two linked item grids, a label and a preview.
void set_up_quick_select_page() {
    const KbmDisc& d = disc();

    at<std::uint32_t>(d.page_menu + 4u) = kQuickPage;
    at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_FOCUS) = kQuickGrid0;
    at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_WIDGETS) = kQuickLabel;
    at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_WIDGETS + 4u) = kQuickPreview;
    at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_WIDGETS + 8u) = kQuickGrid0;
    at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_WIDGETS + 12u) = kQuickGrid1;
    at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_PENDING) = 0;
    at<std::uint32_t>(kQuickGrid0) = kGridCode;
    at<std::uint32_t>(kQuickGrid0 + OPENRAC_KBM_GRID_LINKS + 4u) = kQuickGrid1;  // down
    at<std::uint32_t>(kQuickGrid1) = kGridCode;
    at<std::uint32_t>(kQuickGrid1 + OPENRAC_KBM_GRID_LINKS) = kQuickGrid0;  // up
    at<std::uint32_t>(kQuickLabel) = kLabelCode;
    at<std::uint32_t>(kQuickPreview) = 0x00200300u;  // a function the port does not know
    const std::int32_t rg0[4] = {50, 50, 200, 100};
    const std::int32_t rg1[4] = {50, 160, 200, 100};
    const std::int32_t rlabel[4] = {50, 200, 400, 150};
    const std::int32_t rpreview[4] = {300, 50, 150, 100};

    std::memcpy(g_host->memory.data() + kQuickGrid0 + OPENRAC_KBM_WIDGET_RECT, rg0, 16);
    std::memcpy(g_host->memory.data() + kQuickGrid1 + OPENRAC_KBM_WIDGET_RECT, rg1, 16);
    std::memcpy(g_host->memory.data() + kQuickLabel + OPENRAC_KBM_WIDGET_RECT, rlabel, 16);
    std::memcpy(g_host->memory.data() + kQuickPreview + OPENRAC_KBM_WIDGET_RECT, rpreview, 16);
}

// The Quick Select page: two item grids (the second below the first), a label and the item
// preview, which reads the focused widget as a grid. The mouse never focuses the label or the
// preview, which the d-pad cannot reach (focusing one handed the preview a garbage item and
// the game crashed); over the label where it lies on the second grid, the grid is focused.
void test_quick_select_page_focus() {
    const KbmDisc& d = disc();

    point_quick_select(375.0f, 100.0f, false);  // over the preview
    read_pad();
    CHECK(at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_PENDING) == 0);
    point_quick_select(375.0f, 100.0f, true);
    read_pad();
    CHECK(at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_PENDING) == 0);
    point_quick_select(350.0f, 300.0f, true);  // over the label alone
    read_pad();
    CHECK(at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_PENDING) == 0);
    // Over the label where it lies on the second grid.
    point_quick_select(100.0f, 220.0f, false);
    read_pad();
    CHECK(at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_PENDING) == kQuickGrid1);
    at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_PENDING) = 0;
    // Without the link the second grid is out of reach too.
    at<std::uint32_t>(kQuickGrid0 + OPENRAC_KBM_GRID_LINKS + 4u) = 0;
    point_quick_select(100.0f, 220.0f, false);
    read_pad();
    CHECK(at<std::uint32_t>(kQuickPage + OPENRAC_KBM_PAGE_PENDING) == 0);
    tick();
    g_host->input.mouse_held = g_host->input.mouse_pressed = 0;
    read_pad();
    at<std::uint32_t>(d.page_menu + 4u) = 0;
}

// The item grid page in the test's memory: the page, the grid, its menu moby and the moby's frame.
constexpr std::uint32_t kGridPage = 0x0018D000u;
constexpr std::uint32_t kGrid = 0x0018E000u;
constexpr std::uint32_t kGridMoby = 0x0018F000u;
constexpr std::uint32_t kGridFrame = 0x00190000u;

// Returns the d-pad presses and Cross of the next `ticks` ticks, with the mouse at (`gx`, `gy`),
// moved on the first tick when `moved` and clicking on it when `click`.
std::vector<std::uint16_t> grid_presses(float gx, float gy, bool moved, bool click, int ticks) {
    std::vector<std::uint16_t> seen;

    // The mouse acts on the first tick only; the later ticks show what the mod does next.
    for (int i = 0; i < ticks; ++i) {
        tick();
        g_host->input.captured = 0;
        g_host->input.pointer_inside = 1;
        g_host->input.pointer_x = gx / kbm::kScreenWidth;
        g_host->input.pointer_y = gy / kbm::kScreenHeight;
        g_host->input.mouse_dx = i == 0 && moved ? 1.0f : 0.0f;
        g_host->input.mouse_held = i == 0 && click ? OPENRAC_MOUSE_LEFT : 0;
        g_host->input.mouse_pressed = i == 0 && click ? OPENRAC_MOUSE_LEFT : 0;
        const Report r = read_pad();

        // Each d-pad button and Cross held this tick is noted, in this order.
        for (const std::uint16_t b : {kbm::kUp, kbm::kDown, kbm::kLeft, kbm::kRight, kbm::kCross}) {
            // Only held buttons are noted.
            if (r.held(b)) {
                seen.push_back(b);
            }
        }
    }

    return seen;
}

// Puts a focused item grid of two rows of three in the test's memory, laid out as the test's
// comment below says.
void set_up_item_grid() {
    const KbmDisc& d = disc();

    at<std::uint32_t>(d.page_menu + 4u) = kGridPage;
    at<std::uint32_t>(kGridPage + OPENRAC_KBM_PAGE_FOCUS) = kGrid;
    at<std::uint32_t>(kGridPage + OPENRAC_KBM_PAGE_WIDGETS) = kGrid;
    at<std::uint32_t>(kGridPage + OPENRAC_KBM_PAGE_PENDING) = 0;
    at<std::uint32_t>(kGrid) = kGridCode;
    const std::int32_t rect[4] = {60, 120, 240, 160};

    std::memcpy(g_host->memory.data() + kGrid + OPENRAC_KBM_WIDGET_RECT, rect, 16);
    at<std::uint32_t>(kGrid + OPENRAC_KBM_WIDGET_MOBY) = kGridMoby;
    at<std::uint32_t>(kGridMoby + OPENRAC_KBM_MENU_MOBY_FRAME) = kGridFrame;
    at<float>(kGridFrame + OPENRAC_KBM_FRAME_SIZE) = 3.0f;
    at<float>(kGridFrame + OPENRAC_KBM_FRAME_SIZE + 4u) = 2.0f;
    at<float>(d.grid_icon_size) = 0.8f;
    at<float>(d.grid_icon_size + 4u) = 0.8f;
    at<std::uint32_t>(kGrid + OPENRAC_KBM_GRID_FLAGS) = 0;
    at<float>(kGrid + OPENRAC_KBM_GRID_MARGINS) = 0.1f;
    at<float>(kGrid + OPENRAC_KBM_GRID_MARGINS + 4u) = 0.1f;
    at<std::int32_t>(kGrid + OPENRAC_KBM_GRID_SELECTED) = 0;
    at<std::int32_t>(kGrid + OPENRAC_KBM_GRID_ROWS) = 2;
    at<std::int32_t>(kGrid + OPENRAC_KBM_GRID_COLS) = 3;
}

// An item grid focused (the Quick Select's two rows of three): the selection goes to the cell
// under the mouse, a row at a time and then a column, wherever the mouse came from; a click on
// another cell steps there first, then confirms. The layout: a 240 by 160 rectangle at
// (60, 120), its frame 3 by 2 units (80 pixels a unit), the icons 0.8 units, the margins 0.1:
// the cells' icons are 64 pixels, 80 apart, from (68, 128).
void test_item_grid_steps_to_the_cell() {
    const KbmDisc& d = disc();

    // Over the last cell (the second row's third, its icon from (228, 208)): down, right, right.
    std::vector<std::uint16_t> want = {kbm::kDown, kbm::kRight, kbm::kRight};

    CHECK(grid_presses(260.0f, 240.0f, true, false, 8) == want);
    // There (the game moved the selection): nothing more, however far the mouse moves on it.
    at<std::int32_t>(kGrid + OPENRAC_KBM_GRID_SELECTED) = 5;
    CHECK(grid_presses(290.0f, 210.0f, true, false, 6).empty());
    // In the gap between the first row's first two cells, nearer the second: one step there
    // from the first.
    at<std::int32_t>(kGrid + OPENRAC_KBM_GRID_SELECTED) = 0;
    want = {kbm::kRight};
    CHECK(grid_presses(145.0f, 160.0f, true, false, 6) == want);
    // A click on the first cell from the last: up, left, left, then Cross.
    at<std::int32_t>(kGrid + OPENRAC_KBM_GRID_SELECTED) = 5;
    want = {kbm::kUp, kbm::kLeft, kbm::kLeft, kbm::kCross};
    CHECK(grid_presses(90.0f, 150.0f, true, true, 12) == want);
    at<std::uint32_t>(d.page_menu + 4u) = 0;
    tick();
    read_pad();
}

// Checks that Space, Enter and Escape each act as Start in the level mode `mode`.
void check_start_keys(int mode) {
    at<std::int32_t>(disc().level_mode) = mode;

    // Space, Enter and Escape each act as Start in this mode.
    for (const int key : {44, 40, 41}) {
        tick();
        read_pad();
        tick();
        press(key);
        const Report r = read_pad();

        CHECK(r.held(kbm::kStart) && !r.held(kbm::kCross));
    }
}

// In a cutscene, a movie, a slideshow, the ship and a "Quit?" dialog the keys are those screens'
// buttons.
void test_screens_keys() {
    const KbmDisc& d = disc();

    // A cutscene (mode 2), a movie (1), a slideshow (7): Space, Enter, Escape and a click are Start.
    for (const int mode : {2, 1, 7}) {
        check_start_keys(mode);
    }

    // The ship (mode 6): Start and Cross.
    at<std::int32_t>(d.level_mode) = 6;
    tick();
    Report r = read_pad();

    tick();
    press(44);
    r = read_pad();
    CHECK(r.held(kbm::kStart) && r.held(kbm::kCross));
    // A "Quit?" dialog (mode 4, kind 1): Escape goes on (Cross), Backspace quits (Triangle).
    at<std::int32_t>(d.level_mode) = 4;
    at<std::int32_t>(d.dialog) = 1;
    tick();
    r = read_pad();
    tick();
    press(41);
    r = read_pad();
    CHECK(r.held(kbm::kCross) && !r.held(kbm::kTriangle));
    tick();
    press(42);
    r = read_pad();
    CHECK(r.held(kbm::kTriangle));
}

// On the title the keys are Start and the menu's, in play the menu's arrows do nothing, and the
// port's overlay takes the keys.
void test_title_and_overlay_keys() {
    const KbmDisc& d = disc();

    // The title, with no level (the boot program's mode word): Space, Enter or Escape is Start;
    // its main menu (mode 3 there) has the menu's keys; WASD is the left stick everywhere.
    g_host->level = -1;
    at<std::int32_t>(d.boot_mode) = 0;
    tick();
    Report r = read_pad();

    tick();
    press(40);
    r = read_pad();
    CHECK(r.held(kbm::kStart) && g_host->capture == 0);
    at<std::int32_t>(d.boot_mode) = 3;
    tick();
    r = read_pad();
    tick();
    press(42);
    hold(22);  // S
    r = read_pad();
    CHECK(r.held(kbm::kTriangle) && kbm::game_axis(r.bytes[5]) > 0.0f);
    g_host->level = 0;
    at<std::int32_t>(d.level_mode) = 0;
    tick();
    hold(82);  // in play the menu's arrows do nothing
    r = read_pad();
    CHECK(!r.held(kbm::kUp) && g_host->capture == 1);
    // The port's overlay open: the keys are left to it.
    tick();
    g_host->input.overlay = 1;
    press(44);
    r = read_pad();
    CHECK(!r.held(kbm::kCross) && g_host->capture == 0);
}

// Q swings the camera behind Ratchet through the follow camera's hook, for a while.
void test_camera_reset() {
    const KbmDisc& d = disc();
    const std::uint32_t hero = d.hero;

    // Q: the camera swings behind Ratchet, through the follow camera's hook, for a while.
    at<float>(hero + OPENRAC_KBM_HERO_FACING) = 0.0f;
    tick();
    press(20);
    read_pad();
    const auto camera = reinterpret_cast<void (*)(std::uint32_t)>(g_host->camera_hook);

    g_host->camera_calls = g_host->look_calls = 0;
    camera(0x1000);
    CHECK(g_host->camera_calls == 1 && g_host->look_calls == 1 && g_host->look_x == 1.0f);

    // Forty more follow camera runs, past the swing's end, so its look-alongs stop.
    for (int i = 0; i < 40; ++i) {
        camera(0x1000);
    }

    CHECK(g_host->camera_calls == 41 && g_host->look_calls == 30);
    CHECK(g_host->sp == 0x001F0000u);
}

// Shift is L2 (strafe) only with the lock-strafe mod loaded.
void test_lock_strafe_shift() {
    const auto load = openrac::keyboard_mouse::load;
    const KbmDisc& d = disc();

    // Shift strafes (L2) only with the lock-strafe mod; else the game's L2 is the first-person view,
    // which has V.
    for (const bool with : {false, true}) {
        g_host->mods.clear();

        // The lock-strafe mod is loaded only in the second pass.
        if (with) {
            g_host->mods.push_back("lock-strafe");
        }

        const openrac_api api = make_api();

        CHECK(load(&api, reinterpret_cast<openrac_mod*>(1)) == 0);
        at<std::int32_t>(d.level_mode) = 0;
        tick();
        hold(225);
        CHECK(read_pad().held(kbm::kL2) == with);
    }

    g_host->mods.clear();
}

// Loads the mod on each disc and runs the checks of keys, mouse, menus and camera, tick by tick,
// in this order: each one goes on from the state the one before left.
void run() {
    test_loads_on_each_disc();
    test_another_game_is_refused();
    test_keys_and_mouse_in_play();
    direct_camera();
    gyro_camera();
    turrets();
    test_quick_select_ring();
    test_number_keys_and_wheel();
    test_pause_keys();
    test_menu_repeats();
    set_up_pause_page();
    test_pause_page_mouse();
    test_pause_page_map();
    set_up_quick_select_page();
    test_quick_select_page_focus();
    set_up_item_grid();
    test_item_grid_steps_to_the_cell();
    test_screens_keys();
    test_title_and_overlay_keys();
    test_camera_reset();
    test_lock_strafe_shift();
    prompts();
}

}  // namespace

int main() {
    HostState host;

    g_host = &host;
    run();
    std::puts("keyboard-mouse load: all passed");

    return 0;
}
