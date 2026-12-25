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
#include <utility>
#include <vector>

#include "game/common/frontend/mouse_turn.h"
#include "game/common/keyboard_mouse/core.hpp"
#include "game/common/keyboard_mouse/kbm.hpp"
#include "game/common/mods.h"
#include "game/rac3-pal/host/menu_grids.h"
#include "game/rac3-pal/host/menu_texts.h"
#include "game/rac3-pal/host/mouse_cameras.h"
#include "game/rac3/keyboard_mouse/grids.hpp"
#include "game/rac3/keyboard_mouse/keyboard_mouse.h"
#include "game/rac3/keyboard_mouse/menus.hpp"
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
int g_mp_last = 0;
// Multiplayer: the view's zoom and whether the player is dead.
float g_mp_zoom = 1.0f;
bool g_mp_dead = false;
// Whether the mouse turns the vehicle itself, how far it did, and how often one was left.
bool g_vehicle_turns = false;
std::array<float, 2> g_vehicle_turned = {0.0f, 0.0f};
int g_vehicle_left = 0;
// Single player: whether the hero flies the Hovership, and the stick it takes.
bool g_ship = false;
std::array<float, 2> g_ship_stick = {0.0f, 0.0f};
// What the game's menu draws, and whether it takes the mouse itself.
std::vector<openrac_rac3_menu_text> g_menu_texts;
std::vector<openrac_rac3_menu_icon> g_menu_icons;
std::vector<openrac_rac3_menu_box> g_menu_boxes;
bool g_menu_own_mouse = false;
// The menus of pictures up.
std::vector<openrac_rac3_menu_grid> g_menu_grids;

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

// Gives the weapon held last.
int openrac_rac3_mp_last_weapon(void) {
    return g_mp_last;
}

// Gives the view's zoom.
float openrac_rac3_mp_zoom(void) {
    return g_mp_zoom;
}

// Answers g_mp_dead.
int openrac_rac3_mp_dead(void) {
    return g_mp_dead ? 1 : 0;
}

// Takes the vehicle's turn when g_vehicle_turns.
int openrac_rac3_vehicle_mouse(const char* touch, float yaw, float down) {
    CHECK(touch != nullptr);
    g_vehicle_turned = {yaw, down};
    return g_vehicle_turns ? 1 : 0;
}

// Counts the ticks outside a vehicle.
void openrac_rac3_vehicle_left(void) {
    ++g_vehicle_left;
}

// Gives the Hovership's stick.
int openrac_rac3_ship_stick(float yaw, float down, float* x, float* y) {
    g_vehicle_turned = {yaw, down};
    *x = g_ship_stick[0];
    *y = g_ship_stick[1];
    return g_ship ? 1 : 0;
}

// Gives the menu's texts.
int openrac_rac3_take_menu_texts(openrac_rac3_menu_text* out) {
    std::copy(g_menu_texts.begin(), g_menu_texts.end(), out);
    return static_cast<int>(g_menu_texts.size());
}

// Gives the menu's button icons.
int openrac_rac3_take_menu_icons(openrac_rac3_menu_icon* out) {
    std::copy(g_menu_icons.begin(), g_menu_icons.end(), out);
    return static_cast<int>(g_menu_icons.size());
}

// Gives the menu's boxes.
int openrac_rac3_take_menu_boxes(openrac_rac3_menu_box* out) {
    std::copy(g_menu_boxes.begin(), g_menu_boxes.end(), out);
    return static_cast<int>(g_menu_boxes.size());
}

// Gives PAL's screen.
int openrac_rac3_menu_screen(float* width, float* height) {
    *width = 512.0f;
    *height = 448.0f;
    return g_menu_own_mouse ? 0 : 1;
}

// Gives the menus of pictures.
int openrac_rac3_menu_grids(openrac_rac3_menu_grid* out) {
    std::copy(g_menu_grids.begin(), g_menu_grids.end(), out);
    return static_cast<int>(g_menu_grids.size());
}

// The tabs' icons are the host's to draw.
void openrac_rac3_menu_tab_icons(int) {}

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
// The context's hint, null for none.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
const char* g_hint = nullptr;

// The game's touch hook: it answers `g_context`, or fails when there is none.
extern "C" int (*openrac_game_touch)(const char**, const char* [OPENRAC_TOUCH_HINTS_MAX]) =
    [](const char** context, const char* hints[OPENRAC_TOUCH_HINTS_MAX]) {
        *context = g_context;
        hints[0] = g_hint;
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
constexpr int kKeyC = 6;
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

    // The stick counts as moved, so the level's own steering lets go, but turns nothing itself.
    const std::uint8_t stick = read_pad().bytes[2];

    CHECK(stick > 0xB0 || stick < 0x50);
    set_float(kTurn, 0.35f);
    g_follow_mouse(kCamera, kTurn, kTilt, kUp);
    CHECK(mem_float(kTurn) == 0.0f);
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

// Left click strikes for a hero with no gun, and shoots in the Hacker's puzzle.
void fire_without_gun() {
    CHECK(kbm3::fire_button("clank", nullptr) == kbm::kSquare);
    CHECK(kbm3::fire_button("vidcomic", nullptr) == kbm::kSquare);
    CHECK(kbm3::fire_button("vidcomic", "blaster") == 0);
    CHECK(kbm3::fire_button("hacker", nullptr) == kbm::kCross);
    CHECK(kbm3::fire_button("foot", nullptr) == 0);
    CHECK(kbm3::fire_button(nullptr, nullptr) == 0);

    g_context = "vidcomic";
    CHECK(load() == 0);
    tick();
    read_pad();
    tick();
    g_input.mouse_held = 1;
    CHECK(read_pad().held(kbm::kSquare));
    g_hint = "blaster";
    tick();
    g_input.mouse_held = 1;
    const Report armed = read_pad();
    CHECK(armed.held(kbm::kCircle) && !armed.held(kbm::kSquare));
    g_input.mouse_held = 0;
    g_hint = nullptr;
}

// In lock-strafe and first person the shoulder buttons do other jobs; the keys keep theirs.
void strafe_buttons() {
    constexpr int kKeyV = 25;
    constexpr int kShift = 225;
    const std::uint16_t shoulders = kbm::kL1 | kbm::kL2 | kbm::kR1 | kbm::kR2;

    // The buttons a key presses in the context.
    const auto pressed = [&](const char* context, int key) {
        g_context = context;
        tick();
        g_input.keys[key] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED;
        const Report r = read_pad();
        std::uint16_t held = 0;

        for (const std::uint16_t b : {kbm::kL1, kbm::kL2, kbm::kR1, kbm::kR2}) {
            held = static_cast<std::uint16_t>(held | (r.held(b) ? b : 0));
        }

        tick();
        read_pad();
        return held & shoulders;
    };

    g_context = "foot";
    CHECK(load() == 0);
    CHECK(pressed("foot", kKeyC) == kbm::kR1);
    CHECK(pressed("foot", kKeyV) == kbm::kL1);
    CHECK(pressed("foot", kShift) == kbm::kL2);
    CHECK(pressed("foot_strafe", kKeyC) == kbm::kR2);
    CHECK(pressed("foot_strafe", kKeyV) == kbm::kL2);
    CHECK(pressed("foot_strafe", kShift) == 0);
}

// The movement keys held through the pause menu go on moving; a button key waits to be let go.
void keys_after_pause() {
    g_context = "foot";
    CHECK(load() == 0);
    Report r{};

    // On foot, in the menu, on foot again, with W and Space held all along.
    for (const char* context : {"foot", "menu", "foot"}) {
        g_context = context;
        tick();
        g_input.keys[kKeyW] = OPENRAC_KEY_HELD;
        g_input.keys[kKeySpace] = OPENRAC_KEY_HELD;
        r = read_pad();
    }

    CHECK(r.bytes[5] < 0x80);
    CHECK(!r.held(kbm::kCross));
}

// Vehicles: the mouse turns the ones it can itself, and no stick moves with it. Any other takes it
// as a speed both ways, at rest when it rests. The keys have the vehicles' jobs.
void vehicle_input() {
    g_context = "turret";
    g_vehicle_turns = true;
    CHECK(load() == 0);
    tick();
    g_input.mouse_dx = 100.0f;
    g_input.mouse_dy = 20.0f;
    Report r = read_pad();
    CHECK(r.bytes[2] == 0x80 && r.bytes[3] == 0x80);
    CHECK(std::abs(g_vehicle_turned[0] + 0.15f) < 1e-5f);
    CHECK(std::abs(g_vehicle_turned[1] - 0.03f) < 1e-5f);

    // The mouse at rest: the vehicle hears of it.
    tick();
    read_pad();
    CHECK(g_vehicle_turned[0] == 0.0f && g_vehicle_turned[1] == 0.0f);

    g_context = "hovership";
    g_vehicle_turns = false;
    tick();
    g_input.mouse_dy = 20.0f;
    CHECK(read_pad().bytes[3] > 0x80);
    tick();
    CHECK(read_pad().bytes[3] == 0x80);

    // Single player's Hovership goes on by its own stick after the mouse rests.
    g_ship = true;
    g_ship_stick = {-0.5f, 0.5f};
    tick();
    r = read_pad();
    CHECK(r.bytes[2] < 0x80 && r.bytes[3] > 0x80);
    g_ship = false;

    // The Turboslider's pedals, the Hovership's way down, and no shot by the crouch key.
    const auto held_with = [](const char* context, int key) {
        g_context = context;
        tick();
        g_input.keys[key] = 0;
        read_pad();
        tick();
        g_input.keys[key] = OPENRAC_KEY_HELD;
        const Report pad = read_pad();
        g_input.keys[key] = 0;
        return pad;
    };

    CHECK(held_with("turboslider", kKeyW).held(kbm::kCross));
    CHECK(held_with("turboslider", kKeySpace).held(kbm::kL1));
    CHECK(!held_with("turboslider", kKeyC).held(kbm::kR1));
    CHECK(held_with("hovership", kKeySpace).held(kbm::kCross));
    CHECK(held_with("hovership", kKeyC).held(kbm::kSquare));
    CHECK(!held_with("gunner", kKeyC).held(kbm::kR1));

    // On foot again.
    g_context = "foot";
    g_vehicle_left = 0;
    tick();
    read_pad();
    CHECK(g_vehicle_left == 1);
}

// A match's scope slows the mouse as it does the stick, and the weapon keys work from the wrench.
void match_input() {
    g_multiplayer = true;
    CHECK(load() == 0);

    // The scope at half the view: half the turn, and no aim help while the mouse aims.
    g_context = "foot_strafe";
    fps_setup();
    tick();
    read_pad();
    CHECK(g_fps_mouse(kFps, 0) == 1);
    const float full = fps_turn(100.0f, 0.0f);

    g_mp_zoom = 0.5f;
    CHECK(std::abs(fps_turn(100.0f, 0.0f) - 0.5f * full) < 1e-6f);
    g_mp_zoom = 1.0f;
    g_keyboard_mouse_in_use = false;
    CHECK(g_fps_mouse(kFps, 0) == 0);
    g_keyboard_mouse_in_use = true;

    // The wrench out: the last weapon's own number and the wheel take it out again.
    g_mp_owned = {1, 5};
    g_mp_held = 10;
    g_mp_last = 5;
    g_mp_equipped.clear();
    press_key(kDigit2);
    CHECK(g_mp_equipped == std::vector<int>{5});
    CHECK(load() == 0);
    g_mp_held = 10;
    g_mp_equipped.clear();
    tick();
    g_input.wheel_y = -1.0f;
    read_pad();
    CHECK(g_mp_equipped == std::vector<int>{5});

    // Dead: a click is Cross, the movement keys and the mouse the d-pad, one step at a time.
    g_context = "default";
    g_mp_dead = true;
    tick();
    g_input.mouse_held = g_input.mouse_pressed = OPENRAC_MOUSE_LEFT;
    CHECK(read_pad().held(kbm::kCross));
    tick();
    g_input.keys[kKeyW] = OPENRAC_KEY_HELD;
    CHECK(read_pad().held(kbm::kUp));
    tick();
    g_input.mouse_dx = 100.0f;
    CHECK(read_pad().held(kbm::kRight));
    tick();
    g_input.mouse_dx = 100.0f;
    CHECK(!read_pad().held(kbm::kRight));
    g_mp_dead = false;
    g_multiplayer = false;
}

// A game's list, for the menus' checks: rows 30 apart from y 100, the selected one with a bar.
struct List {
    int rows = 4;
    int selected = 0;
    int skipped = -1;    // a row the game steps over
    int confirmed = -1;  // the row Cross was pressed on
    std::uint16_t before = 0;

    // Draws it, with a title over the panel and the hints under it.
    void draw() const {
        g_menu_texts = {{200.0f, 26.0f, 310.0f, 42.0f, 0}, {41.0f, 410.0f, 130.0f, 425.0f, 1}};
        g_menu_icons =
            {{0x10, 41.0f, 410.0f, 130.0f, 425.0f}, {0x12, 391.0f, 410.0f, 463.0f, 425.0f}};
        g_menu_boxes = {{38.0f, 55.0f, 471.0f, 391.0f}};

        // Each row's text in the middle.
        for (int i = 0; i < rows; ++i) {
            const float y = 100.0f + 30.0f * static_cast<float>(i);

            g_menu_texts.push_back({200.0f, y - 7.0f, 312.0f, y + 7.0f, 0});
        }

        const float y = 100.0f + 30.0f * static_cast<float>(selected);

        g_menu_boxes.push_back({46.0f, y - 10.0f, 464.0f, y + 10.0f});
    }

    // One tick with the pointer at (`x`, `y`) and the left button `down` (`now`: this tick).
    Report step(float x, float y, bool down = false, bool now = false) {
        draw();
        tick();
        g_input.captured = 0;
        g_input.pointer_inside = 1;
        g_input.pointer_x = x / 512.0f;
        g_input.pointer_y = y / 448.0f;
        g_input.mouse_held = down ? OPENRAC_MOUSE_LEFT : 0;
        g_input.mouse_pressed = now ? OPENRAC_MOUSE_LEFT : 0;
        const Report r = read_pad();
        std::uint16_t held = 0;

        for (const std::uint16_t b : {kbm::kUp, kbm::kDown, kbm::kCross}) {
            held = static_cast<std::uint16_t>(held | (r.held(b) ? b : 0));
        }

        const auto went_down = static_cast<std::uint16_t>(held & ~before);

        before = held;
        move((went_down & kbm::kDown) != 0 ? 1 : (went_down & kbm::kUp) != 0 ? -1 : 0);
        confirmed = (went_down & kbm::kCross) != 0 ? selected : confirmed;

        return r;
    }

    // Moves the selection by `by`, over the skipped row and not past the ends.
    void move(int by) {
        int to = selected + by;

        to += to == skipped ? by : 0;
        selected = to >= 0 && to < rows ? to : selected;
    }

    // Runs `n` ticks with the pointer resting there.
    void rest(float x, float y, int n = 60) {
        for (int i = 0; i < n; ++i) {
            step(x, y);
        }
    }

    // A click there, held for three ticks.
    void click(float x, float y) {
        step(x, y, true, true);
        step(x, y, true);
        step(x, y, true);
        rest(x, y);
    }
};

// The mouse in a list: a row pointed at gets selected and a click confirms it, once; beside the
// rows a click does nothing; a click on a button's words presses that button.
void menu_list() {
    g_context = "menu";
    CHECK(load() == 0);
    List list;

    list.rest(256.0f, 160.0f);
    CHECK(list.selected == 2 && list.confirmed == -1);
    list.click(256.0f, 160.0f);
    CHECK(list.selected == 2 && list.confirmed == 2);

    // A click on another row, at the bar's end, goes there first.
    list.confirmed = -1;
    list.click(60.0f, 100.0f);
    CHECK(list.selected == 0 && list.confirmed == 0);

    // The title, the picture's edge and the space under the rows.
    list.confirmed = -1;

    for (const std::array<float, 2> at :
         {std::array{256.0f, 34.0f}, std::array{20.0f, 160.0f}, std::array{256.0f, 300.0f}}) {
        list.click(at[0], at[1]);
        CHECK(list.selected == 0 && list.confirmed == -1);
    }

    // The words of the two hints.
    CHECK(list.step(430.0f, 417.0f, true, true).held(kbm::kTriangle));
    list.rest(430.0f, 417.0f);
    CHECK(list.confirmed == -1);

    // A row the game steps over is never confirmed, nor the one after it.
    list.selected = 0;
    list.skipped = 1;
    list.click(256.0f, 130.0f);
    CHECK(list.confirmed == -1);

    // Menus that take the mouse themselves: a click is the pad's Cross as before.
    g_menu_own_mouse = true;
    CHECK(list.step(20.0f, 160.0f, true, true).held(kbm::kCross));
    g_menu_own_mouse = false;
}

// The reads of a menu's picture that need no game: a slider, a question over a page, and where a
// click beside every item is Cross.
void menu_reads() {
    kbm3::MenuFrame f;
    const kbm3::Box bar{46.0f, 274.0f, 464.0f, 296.0f};

    f.boxes = {
        bar, {282, 281, 450, 289}, {361, 276, 371, 279}, {361, 279, 363, 291}, {361, 291, 371, 294}
    };
    CHECK(kbm3::slider_on(f, bar).there);
    CHECK(std::abs(kbm3::slider_on(f, bar).knob - 366.0f) < 0.5f);
    CHECK(!kbm3::slider_on({{}, {}, {bar}}, bar).there);

    // "Select" and "Back" of the page, then the question's "Yes" and "No".
    f = {};
    f.icons = {{kbm::kCross, {41, 410, 130, 425}}, {kbm::kTriangle, {391, 410, 463, 425}}};
    CHECK(!kbm3::popup_up(f));
    CHECK(kbm3::click_is_cross(f, false, false));
    CHECK(!kbm3::click_is_cross(f, false, true) && !kbm3::click_is_cross(f, true, false));
    f.icons.push_back({kbm::kCircle, {130, 246, 180, 260}});
    f.icons.push_back({kbm::kTriangle, {355, 246, 395, 260}});
    CHECK(kbm3::popup_up(f));

    // Yes on Circle and no on Triangle: Cross is no answer. No button named: any click goes on.
    f.icons.erase(f.icons.begin(), f.icons.begin() + 2);
    CHECK(!kbm3::click_is_cross(f, false, false));
    f.icons.clear();
    CHECK(kbm3::click_is_cross(f, false, true));
}

// A menu of pictures as the game runs it: `count` items of 20 pixels in rows of ten from (100, 200)
// down, the pad moving the selection by the page's rules.
struct Pictures {
    openrac_rac3_menu_grid grid{};
    int confirmed = -1;  // the item Cross was pressed on
    std::uint16_t before = 0;

    // A grid of `kind`.
    Pictures(openrac_rac3_grid_kind kind, int count) {
        grid.kind = kind;
        grid.count = count;
        grid.ready = 1;

        // Each item's box.
        for (int i = 0; i < count; ++i) {
            const auto x = static_cast<float>(100 + 20 * (i % 10));
            const auto y = static_cast<float>(200 + 20 * (i / 10));

            grid.cells[i] = {x, y, x + 20.0f, y + 20.0f};
        }
    }

    // One tick with the pointer on `cell` (below 0: beside them) and the left button `down`
    // (`now`: this tick), the wheel turned by `wheel`.
    void step(int cell, bool down = false, bool now = false, float wheel = 0.0f) {
        g_menu_texts.clear();
        g_menu_icons.clear();
        g_menu_boxes.clear();
        g_menu_grids = {grid};
        tick();
        g_input.captured = 0;
        g_input.pointer_inside = 1;
        g_input.pointer_x = (cell < 0 ? 20.0f : grid.cells[cell].x0 + 10.0f) / 512.0f;
        g_input.pointer_y = (cell < 0 ? 20.0f : grid.cells[cell].y0 + 10.0f) / 448.0f;
        g_input.mouse_held = down ? OPENRAC_MOUSE_LEFT : 0;
        g_input.mouse_pressed = now ? OPENRAC_MOUSE_LEFT : 0;
        g_input.wheel_y = wheel;

        const Report r = read_pad();
        std::uint16_t held = 0;

        // The buttons these menus read, each on the tick it goes down.
        for (const std::uint16_t b :
             {kbm::kUp, kbm::kDown, kbm::kLeft, kbm::kRight, kbm::kL1, kbm::kR1, kbm::kCross}) {
            const bool on = r.held(b);

            held = static_cast<std::uint16_t>(held | (on ? b : 0));

            // Cross takes the item, the others move.
            if (on && (before & b) == 0) {
                confirmed = b == kbm::kCross ? grid.selected : confirmed;
                grid.selected = kbm3::next_cell(grid, grid.selected, b);
            }
        }

        before = held;
        g_input.wheel_y = 0.0f;
    }

    // Runs `n` ticks with the pointer resting there.
    void rest(int cell, int n = 150) {
        for (int i = 0; i < n; ++i) {
            step(cell);
        }
    }

    // A click there, held for three ticks.
    void click(int cell) {
        step(cell, true, true);
        step(cell, true);
        step(cell, true);
        rest(cell);
    }
};

// The way between any two items of every page of pictures, and the steps at their edges.
void picture_steps() {
    // Each grid with its count.
    for (const auto& [kind, count] :
         {std::pair{OPENRAC_RAC3_GRID_WEAPONS, 20},
          std::pair{OPENRAC_RAC3_GRID_GADGETS, 9},
          std::pair{OPENRAC_RAC3_GRID_QUICK, 28},
          std::pair{OPENRAC_RAC3_GRID_ITEMS, 10},
          std::pair{OPENRAC_RAC3_GRID_RING, 8},
          std::pair{OPENRAC_RAC3_GRID_STRIP, 38},
          std::pair{OPENRAC_RAC3_GRID_SKINS, 8}}) {
        openrac_rac3_menu_grid g{};

        g.kind = kind;
        g.count = count;

        // From every item to every other.
        for (int i = 0; i < count * count; ++i) {
            const int to = i % count;
            int steps = 0;

            g.selected = i / count;

            // Along the way found.
            while (g.selected != to && ++steps <= count) {
                g.selected = kbm3::next_cell(g, g.selected, kbm3::first_step(g, to));
            }

            CHECK(g.selected == to);
        }
    }

    // The fifth gadget goes down to the fourth, not back up to itself.
    CHECK(kbm3::gadgets_step(4, 0, 1) == 8 && kbm3::gadgets_step(8, 0, 1) == 3);
    // Past the weapons' lower rows are the gadgets; the upper ones wrap.
    CHECK(kbm3::quick_step(14, 1, 0) == 20 && kbm3::quick_step(4, 1, 0) == 0);
    CHECK(kbm3::quick_step(20, -1, 0) == 14 && kbm3::quick_step(27, 1, 0) == 15);
}

// The mouse on the menus of pictures: pointing selects on the pages, a click confirms once, and
// beside the pictures it does nothing. The ring and a vendor's strip only answer clicks.
void picture_mouse() {
    g_context = "menu";
    CHECK(load() == 0);
    Pictures page(OPENRAC_RAC3_GRID_WEAPONS, 20);

    page.rest(17);
    CHECK(page.grid.selected == 17 && page.confirmed == -1);
    page.click(17);
    CHECK(page.confirmed == 17);
    page.click(4);
    CHECK(page.grid.selected == 4 && page.confirmed == 4);
    page.confirmed = -1;
    page.click(-1);
    CHECK(page.grid.selected == 4 && page.confirmed == -1);

    // The ring: a click goes to the slot, and nothing is confirmed there.
    CHECK(load() == 0);
    Pictures ring(OPENRAC_RAC3_GRID_RING, 8);

    ring.rest(5);
    CHECK(ring.grid.selected == 0);
    ring.click(5);
    ring.click(5);
    CHECK(ring.grid.selected == 5 && ring.confirmed == -1);

    // A vendor: the first click brings the item to the middle, the second buys, the wheel steps.
    CHECK(load() == 0);
    Pictures strip(OPENRAC_RAC3_GRID_STRIP, 9);

    strip.rest(3);
    CHECK(strip.grid.selected == 0);
    strip.click(3);
    CHECK(strip.grid.selected == 3 && strip.confirmed == -1);
    strip.click(3);
    CHECK(strip.confirmed == 3);
    strip.step(3, false, false, -1.0f);
    strip.rest(3, 20);
    CHECK(strip.grid.selected == 4);

    // While the strip scrolls no step is pressed.
    strip.grid.ready = 0;
    strip.click(0);
    CHECK(strip.grid.selected == 4);
    g_menu_grids.clear();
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
    strafe_buttons();
    fire_without_gun();
    keys_after_pause();
    vehicle_input();
    match_input();
    menu_list();
    menu_reads();
    picture_steps();
    picture_mouse();
    std::puts("keyboard-mouse rac3: all passed");

    return 0;
}
