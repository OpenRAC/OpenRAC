// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Up Your Arsenal's built-in keyboard and mouse (game/rac3/keyboard_mouse) loaded as the port loads
// it, against a host table of the test's own: where the game is (the on-screen pad's context)
// decides what the keys press; the mouse turns the follow and free-look cameras itself, sideways
// the other way with the Mirrored Levels cheat on; the number keys take a Quick Select slot's item.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "game/common/frontend/mouse_turn.h"
#include "game/common/keyboard_mouse/core.hpp"
#include "game/common/keyboard_mouse/kbm.hpp"
#include "game/common/mods.h"
#include "game/rac3-pal/host/mouse_cameras.h"
#include "game/rac3/keyboard_mouse/keyboard_mouse.h"
#include "game/rac3/keyboard_mouse/places.hpp"
#include "openrac/game_host.h"
#include "openrac/openrac_mod.h"
#include "platform/gyro.h"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #c);                    \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

// What keyboard_mouse_in_use() answers: the keyboard and mouse were used last.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
bool g_keyboard_mouse_in_use = true;
// What typing() answers: whether a text entry of the game's is up.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
bool g_typing = false;

namespace openrac::mods {

// Takes an overlay's activity predicate; these checks draw no overlay.
void set_builtin_overlay_activity(openrac_mod*, bool (*)()) {}

}  // namespace openrac::mods

namespace openrac::frontend {
// Returns whether the checks set the keyboard and mouse as in use.
bool keyboard_mouse_in_use() {
    return g_keyboard_mouse_in_use;
}

// Returns whether the checks have a text entry up.
bool typing() {
    return g_typing;
}

// Takes the keys for the mods' button labels; the checks do not read them.
void set_prompt_keys(const std::string*, int) {}

// Takes the device the labels show; the checks do not read it.
void set_prompt_device(int) {}

// Takes the mouse-with-gamepad option; the checks do not read it.
void set_mouse_with_gamepad(bool) {}

// Takes the gyro options; the checks do not read them.
void set_gyro_options(const openrac::platform::GyroOptions&) {}

// Gives no gyro.
bool gyro_turn(float& yaw, float& pitch) {
    yaw = pitch = 0.0f;
    return false;
}

// Gives no turn waiting to be read.
void pending_gyro(float& yaw, float& pitch) {
    yaw = pitch = 0.0f;
}

// The mouse turn hook the mod set (frontend/mouse_turn.h).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
MouseTurnFn g_mouse_turn = nullptr;

// Keeps the mouse turn hook the mod set.
void set_mouse_turn(MouseTurnFn fn) {
    g_mouse_turn = fn;
}
}  // namespace openrac::frontend

// The host C's side (mouse_cameras.h), as the game's build keeps it.
extern "C" {
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
openrac_rac3_follow_mouse_fn g_follow_mouse = nullptr;  // the follow camera's hook
openrac_rac3_fps_mouse_fn g_fps_mouse = nullptr;        // the free-look camera's hook
std::vector<int> g_equipped;                            // the items asked for

// The font table the key icons are painted from (key_icons.hpp); 0: no fonts loaded.
std::uint32_t g_font_table = 0;
// Whether the multiplayer program runs.
bool g_multiplayer = false;
// Multiplayer: the weapons the player owns, the one in hand and the ids asked for.
std::vector<int> g_mp_owned;
int g_mp_held = 0;
std::vector<int> g_mp_equipped;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Keeps the follow camera's hook the mod set.
void openrac_rac3_set_follow_mouse(openrac_rac3_follow_mouse_fn fn) {
    g_follow_mouse = fn;
}

// Keeps the free-look camera's hook the mod set.
void openrac_rac3_set_fps_mouse(openrac_rac3_fps_mouse_fn fn) {
    g_fps_mouse = fn;
}

// Gives the PAL disc's places.
void openrac_rac3_kbm_places_of(openrac_rac3_kbm_places* out) {
    out->hero = 0x001A4BE0u;
    out->quick_select = 0x001D4C60u;
    out->mirror = 0x001D5477u;
}

// Answers g_multiplayer.
int openrac_rac3_kbm_multiplayer(void) {
    return g_multiplayer ? 1 : 0;
}

// Records the gadget asked for; an owned one is taken into the hand.
int openrac_rac3_mp_equip(int gadget) {
    g_mp_equipped.push_back(gadget);

    // Only an owned weapon is taken.
    if (std::find(g_mp_owned.begin(), g_mp_owned.end(), gadget) == g_mp_owned.end()) {
        return 0;
    }

    g_mp_held = gadget;
    return 1;
}

// Gives the gadget in hand.
int openrac_rac3_mp_held(void) {
    return g_mp_held;
}

// Gives the font table the test set.
uint32_t openrac_rac3_kbm_fonts(void) {
    return g_font_table;
}

// Records the item asked for and returns 1 for asked.
int openrac_rac3_equip(int item) {
    g_equipped.push_back(item);
    return 1;
}
}

// Where the game is, as touch.c would say.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
const char* g_context = "foot";

// The game's touch hook: it answers `g_context`, or fails when there is none.
extern "C" int (*openrac_game_touch)(const char**, const char* [OPENRAC_TOUCH_HINTS_MAX]) =
    [](const char** context, const char* [OPENRAC_TOUCH_HINTS_MAX]) {
        *context = g_context;
        return g_context != nullptr ? 0 : -1;
    };

namespace {

// The guest memory the mod sees: 2 MiB, enough for the addresses the checks write.
constexpr std::uint32_t kMemorySize = 0x00200000u;
// The places of the PAL disc the stub gives.
constexpr std::uint32_t kHero = 0x001A4BE0u;
constexpr std::uint32_t kSlots = 0x001D4C60u;
constexpr std::uint32_t kMirror = 0x001D5477u;
// The hero's item in hand.
constexpr std::uint32_t kHeld = 0x1228u;
// A follow camera, its data and the stick values the game reads into.
constexpr std::uint32_t kCamera = 0x00150000u;
constexpr std::uint32_t kData = 0x00151000u;
constexpr std::uint32_t kTurn = 0x00152000u;
constexpr std::uint32_t kTilt = 0x00152004u;
// A free-look camera's state.
constexpr std::uint32_t kFps = 0x00153000u;

// The host's state as the mod sees it, set and read by the checks.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
std::vector<std::uint8_t> g_memory(kMemorySize);
std::string g_version = "pal";   // the game version
std::string g_game = "rac3";     // the game
openrac_input g_input{};         // this frame's keys and mouse
openrac_pad_fn g_pad = nullptr;  // the mod's pad callback
void* g_pad_user = nullptr;      // the pad callback's user pointer
int g_capture = -1;              // the mouse capture asked last, -1 for none
std::uint32_t g_taken = 0;       // the devices the mod took

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Prints a message of the mod's.
void host_log(openrac_mod*, int level, const char* text) {
    std::printf("[%d] keyboard-mouse: %s\n", level, text);
}

// Prints the reason the mod gave for failing to load.
void host_fail(openrac_mod*, const char* reason) {
    std::printf("failed: %s\n", reason);
}

// Returns the yes or no settings: the cursor captured and the menus' mouse on, the rest off.
int setting_bool(openrac_mod*, const char* key) {
    return std::strcmp(key, "capture_cursor") == 0 || std::strcmp(key, "menu_mouse") == 0 ? 1 : 0;
}

// Returns 0 for every whole-number setting.
std::int64_t setting_int(openrac_mod*, const char*) {
    return 0;
}

// Returns both mouse sensitivities at 1, walking at half the stick, and 0 for the rest.
double setting_float(openrac_mod*, const char* key) {
    // Both mouse sensitivities at 1, so a turn is the mouse's motion.
    if (std::strcmp(key, "mouse_sensitivity") == 0
        || std::strcmp(key, "mouse_sensitivity_y") == 0) {
        return 1.0;
    }

    return std::strcmp(key, "walk_speed") == 0 ? 0.5 : 0.0;
}

// Returns every bind's default key, the gyro off and the camera tilt held.
const char* setting_string(openrac_mod*, const char* key) {
    // Every bind is its default key.
    for (const kbm::ActionInfo& a : kbm::kActions) {
        // The action named by `key` gives its default.
        if (std::strcmp(a.key, key) == 0) {
            return a.fallback;
        }
    }

    // The gyro is off.
    if (std::strcmp(key, "gyro") == 0) {
        return "off";
    }

    return std::strcmp(key, "camera_tilt") == 0 ? "hold" : "";
}

// Keeps the mod's pad callback.
int host_on_pad(openrac_mod*, openrac_pad_fn fn, void* user) {
    g_pad = fn;
    g_pad_user = user;
    return 0;
}

// Takes the settings callback; the checks never call it.
int host_on_settings(openrac_mod*, openrac_frame_fn, void*) {
    return OPENRAC_HOOK_OK;
}

// Returns the address unchanged: the test's memory has no relocation.
openrac_gaddr host_relocate(openrac_gaddr a) {
    return a;
}

// Returns this frame's keys and mouse.
const openrac_input* host_input() {
    return &g_input;
}

// Records the devices the mod took.
int host_take_input(openrac_mod*, std::uint32_t devices) {
    g_taken |= devices;
    return 0;
}

// Records the mouse capture the mod asked for.
void host_capture_mouse(openrac_mod*, int capture) {
    g_capture = capture;
}

// Answers that the play status is unknown.
int host_play_status(openrac_play_status*) {
    return OPENRAC_HOOK_UNKNOWN;
}

// Returns the host table the mod loads with: the test's game, memory and callbacks.
openrac_api make_api() {
    openrac_api api{};

    api.size = sizeof api;
    api.api_major = OPENRAC_MOD_API_MAJOR;
    api.api_minor = OPENRAC_MOD_API_MINOR;
    api.game = g_game.c_str();
    api.version = g_version.c_str();
    api.openrac_version = "0.0.0";
    api.platform = "test";
    api.memory = g_memory.data();
    api.log = host_log;
    api.fail = host_fail;
    api.setting_bool = setting_bool;
    api.setting_int = setting_int;
    api.setting_float = setting_float;
    api.setting_string = setting_string;
    api.on_pad = host_on_pad;
    api.relocate_data = host_relocate;
    api.input = host_input;
    api.take_input = host_take_input;
    api.capture_mouse = host_capture_mouse;
    api.on_settings = host_on_settings;
    api.play_status = host_play_status;

    return api;
}

// Starts a new frame with no key held, focused and the mouse captured.
void tick() {
    const std::uint32_t t = g_input.tick + 1;

    g_input = openrac_input{};
    g_input.size = sizeof g_input;
    g_input.tick = t;
    g_input.focused = 1;
    g_input.captured = 1;
}

// The pad report the mod writes: the buttons (pressed is 0) and the sticks.
struct Report {
    std::uint8_t bytes[18];  // The report's bytes, as the game reads them.

    // Returns whether `button` is pressed.
    [[nodiscard]] bool held(std::uint16_t button) const {
        return ((bytes[0] | (bytes[1] << 8)) & button) == 0;
    }
};

// Returns the report the mod writes over an idle pad (no button, sticks centred).
Report read_pad() {
    Report r{};

    r.bytes[0] = r.bytes[1] = 0xFF;
    r.bytes[2] = r.bytes[3] = r.bytes[4] = r.bytes[5] = 0x80;
    g_pad(g_pad_user, 0, r.bytes, 18);

    return r;
}

// USB HID key codes of the keys the checks press.
constexpr int kKeyW = 26;
constexpr int kKeySpace = 44;
constexpr int kKeyEnter = 40;
constexpr int kDigit2 = 31;
constexpr int kDigit3 = 32;

// The table lives on: the mod keeps it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
openrac_api g_api{};

// Loads the mod with the test's host table; returns what load returned.
int load() {
    g_api = make_api();
    return openrac::keyboard_mouse::load(&g_api, reinterpret_cast<openrac_mod*>(1));
}

// Returns the float at guest address `a`.
float mem_float(std::uint32_t a) {
    float f = 0.0f;

    std::memcpy(&f, g_memory.data() + a, 4);
    return f;
}

// Writes `f` at guest address `a`.
void set_float(std::uint32_t a, float f) {
    std::memcpy(g_memory.data() + a, &f, 4);
}

// Writes the 32-bit `v` at guest address `a`.
void set_word(std::uint32_t a, std::uint32_t v) {
    std::memcpy(g_memory.data() + a, &v, 4);
}

// Sets the Mirrored Levels cheat on or off.
void set_mirror(bool on) {
    g_memory[kMirror] = on ? 1 : 0;
}

// Checks which keys and buttons each of the game's places stands for.
void contexts() {
    for (const char* play :
         {"foot",
          "foot_strafe",
          "swim",
          "grind",
          "clank",
          "giant_clank",
          "disguise",
          "vidcomic",
          "turboslider",
          "hovership",
          "gunner",
          "turret",
          "look_around",
          "hacker",
          "default"}) {
        CHECK(kbm3::context_of(play) == kbm::Context::Play);
    }

    CHECK(kbm3::context_of("menu") == kbm::Context::Menu);
    CHECK(kbm3::context_of("map") == kbm::Context::Menu);
    CHECK(kbm3::context_of("front_end") == kbm::Context::Menu);
    CHECK(kbm3::context_of("vendor") == kbm::Context::Vendor);
    CHECK(kbm3::context_of("dialog") == kbm::Context::Dialog);
    CHECK(kbm3::context_of("cutscene") == kbm::Context::Cutscene);
    CHECK(kbm3::context_of(nullptr) == kbm::Context::Cutscene);
    CHECK(kbm3::on_foot("foot") && kbm3::on_foot("foot_strafe") && !kbm3::on_foot("swim"));
}

// Loads only on Up Your Arsenal's two discs.
void loading() {
    g_game = "rac2";
    CHECK(load() != 0);
    g_game = "rac3";
    g_version = "ntsc-j";
    CHECK(load() != 0);

    // Both built discs load, take the keyboard and mouse and hook both cameras.
    for (const char* v : {"ntsc", "pal"}) {
        g_version = v;
        g_taken = 0;
        g_follow_mouse = nullptr;
        g_fps_mouse = nullptr;
        CHECK(load() == 0);
        CHECK(g_taken == (OPENRAC_INPUT_KEYBOARD | OPENRAC_INPUT_MOUSE));
        CHECK(g_follow_mouse != nullptr && g_fps_mouse != nullptr);
        CHECK(openrac::frontend::g_mouse_turn != nullptr);
    }
}

// W is the left stick, Space Cross; in a menu the cursor is free and Enter is Cross.
void keys() {
    g_context = "foot";
    CHECK(load() == 0);
    tick();
    g_input.keys[kKeyW] = OPENRAC_KEY_HELD;
    g_input.keys[kKeySpace] = OPENRAC_KEY_HELD;
    Report r = read_pad();

    CHECK(r.bytes[5] < 0x40);
    CHECK(r.held(kbm::kCross));
    CHECK(g_capture == 1);

    // No camera seen yet: the mouse is the right stick.
    tick();
    g_input.mouse_dx = 20.0f;
    CHECK(read_pad().bytes[2] > 0x80);

    g_context = "menu";
    tick();
    g_input.mouse_dx = 20.0f;
    g_input.keys[kKeyEnter] = OPENRAC_KEY_HELD;
    r = read_pad();
    CHECK(g_capture == 0);
    CHECK(r.bytes[2] == 0x80);
    CHECK(r.held(kbm::kCross));
}

// In a text entry of the game's the keys are letters: E is not Circle nor Enter Cross. A click still
// presses the key under the cursor, and after the typing the keys press again.
void typing_presses_nothing() {
    constexpr int kKeyE = 8;

    g_context = "menu";
    CHECK(load() == 0);

    // Before the text entry, in it, and after it.
    for (const bool typing : {false, true, false}) {
        g_typing = typing;
        tick();
        g_input.keys[kKeyE] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED;
        CHECK(read_pad().held(kbm::kCircle) == !typing);
        tick();
        g_input.keys[kKeyEnter] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED;
        CHECK(read_pad().held(kbm::kCross) == !typing);
        tick();
        g_input.pointer_inside = 1;
        g_input.mouse_held = g_input.mouse_pressed = OPENRAC_MOUSE_LEFT;
        CHECK(read_pad().held(kbm::kCross));
        tick();
        read_pad();
    }
}

// Sets the follow camera up: both arms 5 units behind, level, nothing locked.
void follow_setup() {
    set_word(kCamera + 0x70u, kData);

    // Both arms start 5 units behind, level.
    for (const std::uint32_t off : {0x180u, 0x190u}) {
        set_float(kData + off, -5.0f);
        set_float(kData + off + 4u, 0.0f);
        set_float(kData + off + 8u, 0.0f);
    }

    set_word(kData + 0x1F0u, 0);
    set_float(kTilt, 0.0f);
}

// Returns the arm's sideways part after a tick with the mouse moved `dx` right.
float follow_turn(float dx) {
    constexpr float kUp[3] = {0.0f, 0.0f, 1.0f};

    follow_setup();
    tick();
    g_input.mouse_dx = dx;
    CHECK(read_pad().bytes[2] == 0x80);
    g_follow_mouse(kCamera, kTurn, kTilt, kUp);
    CHECK(std::abs(mem_float(kData + 0x194u) - mem_float(kData + 0x184u)) < 1e-6f);

    return mem_float(kData + 0x184u);
}

// Once the camera has been seen, the mouse turns both arms itself, and the stick stays at rest;
// mirrored, the same motion turns the other way; locked, nothing turns; down raises the eye.
void follow_camera() {
    constexpr float kUp[3] = {0.0f, 0.0f, 1.0f};

    g_context = "foot";
    set_mirror(false);
    CHECK(load() == 0);
    follow_setup();
    tick();
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt, kUp);
    const float yaw = -100.0f * kbm::kRadiansPerPixel;
    const float side = follow_turn(100.0f);

    CHECK(std::abs(side - (-5.0f * std::sin(yaw))) < 1e-4f);
    CHECK(std::abs(mem_float(kData + 0x180u) - (-5.0f * std::cos(yaw))) < 1e-4f);
    set_mirror(true);
    CHECK(std::abs(follow_turn(100.0f) + side) < 1e-4f);
    set_mirror(false);

    // The game locks the turn: the mouse leaves it be.
    follow_setup();
    set_word(kData + 0x1F0u, 1);
    tick();
    g_input.mouse_dx = 100.0f;
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt, kUp);
    CHECK(mem_float(kData + 0x184u) == 0.0f);

    // Mouse down raises the eye and holds the tilt as the game's target.
    follow_setup();
    tick();
    g_input.mouse_dy = 100.0f;
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt, kUp);
    CHECK(mem_float(kData + 0x188u) > 0.5f && mem_float(kData + 0x198u) > 0.5f);
    CHECK(mem_float(kData + 0x1E8u) > 0.0f && mem_float(kTilt) > 0.3f);

    // A menu: the camera is not the mouse's.
    follow_setup();
    g_context = "menu";
    tick();
    g_input.mouse_dx = 100.0f;
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt, kUp);
    CHECK(mem_float(kData + 0x184u) == 0.0f);
}

// Sets the free-look camera up: looking ahead, pitch limits +-0.8, held in no frame.
void fps_setup() {
    set_float(kFps + 0x40u, 0.0f);
    set_float(kFps + 0x60u, 0.0f);
    set_float(kFps + 0xB4u, 0.8f);
    set_float(kFps + 0xB8u, -0.8f);
    set_word(kFps + 0xE0u, 0);
    set_word(kFps + 0xE8u, 0);
}

// Returns the yaw after a tick with the mouse moved (`dx`, `dy`).
float fps_turn(float dx, float dy) {
    fps_setup();
    tick();
    g_input.mouse_dx = dx;
    g_input.mouse_dy = dy;
    CHECK(read_pad().bytes[2] == 0x80);
    g_fps_mouse(kFps, 0);

    return mem_float(kFps + 0x40u);
}

// In first person or lock-strafe the mouse turns the free-look camera's angles, the pitch within
// the game's limits; mirrored, sideways turns the other way.
void free_look() {
    g_context = "foot_strafe";
    set_mirror(false);
    CHECK(load() == 0);
    fps_setup();
    tick();
    read_pad();
    g_fps_mouse(kFps, 0);
    const float yaw = fps_turn(100.0f, 0.0f);

    CHECK(std::abs(yaw - (-100.0f * kbm::kRadiansPerPixel)) < 1e-6f);
    set_mirror(true);
    CHECK(std::abs(fps_turn(100.0f, 0.0f) + yaw) < 1e-6f);
    set_mirror(false);
    fps_turn(0.0f, 10000.0f);
    CHECK(mem_float(kFps + 0x60u) == 0.8f);
    fps_turn(0.0f, -10000.0f);
    CHECK(mem_float(kFps + 0x60u) == -0.8f);
}

// Presses `key` for one frame.
void press_key(int key) {
    tick();
    g_input.keys[key] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED;
    read_pad();
}

// 2 takes slot 2's item; 3 (empty) and 2 once in hand take nothing; off foot nothing is taken.
void weapons() {
    const std::int32_t slots[8] = {30, 42, 0, 12, 0, 0, 0, 0};
    const std::int32_t held = 30;

    std::memcpy(&g_memory[kSlots], slots, sizeof slots);
    std::memcpy(&g_memory[kHero + kHeld], &held, sizeof held);
    g_context = "foot";
    CHECK(load() == 0);
    g_equipped.clear();
    press_key(kDigit2);
    CHECK(g_equipped == std::vector<int>{42});
    // He has it out: 2 again and the empty 3 take nothing.
    const std::int32_t out = 42;

    std::memcpy(&g_memory[kHero + kHeld], &out, sizeof out);
    press_key(kDigit3);
    press_key(kDigit2);
    CHECK(g_equipped.size() == 1);
    g_context = "turboslider";
    press_key(kDigit2);
    CHECK(g_equipped.size() == 1);
}

// In multiplayer the mouse turns the match's camera as in single player, never mirrored (the
// cheat's byte is the single-player program's); third person (an orbit) turns the same way.
void multiplayer_camera() {
    g_context = "foot";
    g_multiplayer = true;
    set_mirror(true);
    CHECK(load() == 0);
    fps_setup();
    tick();
    read_pad();
    g_fps_mouse(kFps, 1);
    fps_setup();
    tick();
    g_input.mouse_dx = 100.0f;
    CHECK(read_pad().bytes[2] == 0x80);
    g_fps_mouse(kFps, 1);
    CHECK(std::abs(mem_float(kFps + 0x40u) - (-100.0f * kbm::kRadiansPerPixel)) < 1e-6f);
    set_mirror(false);
    g_multiplayer = false;
}

// In multiplayer 2 takes the ring's second weapon (Gravity Bomb, id 5) through the game's equip;
// a weapon the player lacks is not taken; the wheel steps past those to the next owned one (an
// upgraded weapon in hand counts as its first form), both ways; with nothing in hand, or off
// foot, the keys take nothing.
void multiplayer_weapons() {
    g_context = "foot";
    g_multiplayer = true;
    g_mp_owned = {1, 5, 3};  // N60, Gravity Bomb, Flux
    g_mp_held = 1;
    CHECK(load() == 0);
    g_mp_equipped.clear();
    press_key(kDigit2);
    CHECK(g_mp_equipped == std::vector<int>{5});
    CHECK(!read_pad().held(kbm::kTriangle));

    // Rocket (slot 3) is not owned: asked, not taken.
    g_mp_held = 5 + 15;
    press_key(kDigit3);
    CHECK(g_mp_equipped.back() == 4 && g_mp_held == 20);

    // From the Gravity Bomb, the wheel asks Rocket, Lava, Blitz, Mine and takes the Flux.
    g_mp_equipped.clear();
    tick();
    g_input.wheel_y = -1.0f;
    read_pad();
    CHECK((g_mp_equipped == std::vector<int>{4, 7, 2, 6, 3}));

    // The wheel back from the Flux: Mine, Blitz, Lava, Rocket asked, the Gravity Bomb taken.
    g_mp_equipped.clear();
    tick();
    g_input.wheel_y = 1.0f;
    read_pad();
    CHECK((g_mp_equipped == std::vector<int>{6, 2, 7, 4, 5}));

    // Nothing in hand, or off foot: nothing.
    g_mp_equipped.clear();
    g_mp_held = 0;
    press_key(kDigit2);
    g_mp_held = 1;
    g_context = "turboslider";
    press_key(kDigit2);
    CHECK(g_mp_equipped.empty());
    g_context = "foot";
    g_multiplayer = false;
}

}  // namespace

int main() {
    contexts();
    loading();
    keys();
    typing_presses_nothing();
    follow_camera();
    free_look();
    weapons();
    multiplayer_camera();
    multiplayer_weapons();
    std::puts("keyboard-mouse rac3: all passed");

    return 0;
}
