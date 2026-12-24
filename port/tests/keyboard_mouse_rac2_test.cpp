// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Going Commando's built-in keyboard and mouse (game/rac2/keyboard_mouse) loaded as the port loads
// it, against a host table of the test's own: where the game is (the on-screen pad's context)
// decides what the keys press; WASD is the left stick, the mouse the right stick in play only, the
// ship swaps fire and the wrench, the title's confirm presses Start too, and the button icons show
// the keys only while the keyboard and mouse are in use. The expected values are the pad's button
// bits and the turns worked out from the mouse's motion; the addresses are each disc's.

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
#include "game/common/key_prompts.h"
#include "game/common/keyboard_mouse/core.hpp"
#include "game/common/keyboard_mouse/kbm.hpp"
#include "game/common/mods.h"
#include "game/rac2/host/follow_mouse.h"
#include "game/rac2/host/gui_texts.h"
#include "game/rac2/host/ui_quads.h"
#include "game/rac2/keyboard_mouse/keyboard_mouse.h"
#include "game/rac2/keyboard_mouse/places.hpp"
#include "key_prompts_fonts.h"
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

// What keyboard_mouse_in_use() answers: whether the keyboard and mouse were used last.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
bool g_keyboard_mouse_in_use = false;

namespace {

// The standalone host retains the vignette's activity predicate as the mod loader would.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
bool (*g_aim_overlay_active)() = nullptr;

}  // namespace

namespace openrac::mods {

// Keeps the vignette's activity predicate, as the mod loader does.
void set_builtin_overlay_activity(openrac_mod*, bool (*active)()) {
    g_aim_overlay_active = active;
}

}  // namespace openrac::mods

namespace openrac::frontend {
// Returns whether the checks set the keyboard and mouse as in use.
bool keyboard_mouse_in_use() {
    return g_keyboard_mouse_in_use;
}

// Returns no text entry of the game's; the checks open none.
bool typing() {
    return false;
}

// The keys the mod hands on for the mods' button labels (interface 1.31), cell by cell.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
std::array<std::string, 10> g_prompt_keys;

// Keeps the first `count` key names (at most 10) the mod hands on for the button labels.
void set_prompt_keys(const std::string* names, int count) {
    g_prompt_keys = {};

    // The cells past the names given, or past the table, stay empty.
    for (int i = 0; names != nullptr && i < count && i < 10; ++i) {
        g_prompt_keys[static_cast<std::size_t>(i)] = names[i];
    }
}

// The rest of the frontend's side (frontend/active_input.h): the gyro and the device options, kept
// here for the checks.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
float g_gyro_yaw = 0.0f;                        // The gyro's turn this frame, across.
float g_gyro_pitch = 0.0f;                      // The gyro's turn this frame, up and down.
bool g_gyro_available = false;                  // Whether a gyro is there to read.
openrac::platform::GyroOptions g_gyro_options;  // The options the mod set last.

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Takes the device the labels show; the checks do not read it.
void set_prompt_device(int) {}

// Takes the mouse-with-gamepad option; the checks do not read it.
void set_mouse_with_gamepad(bool) {}

// Keeps the gyro options the mod set, for the checks to read.
void set_gyro_options(const openrac::platform::GyroOptions& options) {
    g_gyro_options = options;
}

// Gives the gyro's turn the checks set, or none without a gyro; returns whether there is one.
bool gyro_turn(float& yaw, float& pitch) {
    yaw = g_gyro_available ? g_gyro_yaw : 0.0f;
    pitch = g_gyro_available ? g_gyro_pitch : 0.0f;
    return g_gyro_available;
}

// Gives no turn waiting to be read.
void pending_gyro(float& yaw, float& pitch) {
    yaw = pitch = 0.0f;
}
}  // namespace openrac::frontend

// What the game drew (rac2/host/font.c, ui2d.c, map_markers.c): nothing in these checks.
extern "C" {
// The texts the next take returns (a menu's list when set).
int g_texts = 0;

// Writes `g_texts` texts of a menu's list, one under the other, and returns how many.
int openrac_rac2_take_gui_texts(openrac_rac2_gui_text* out) {
    // Each text is one row of the list, 20 units below the one before.
    for (int i = 0; i < g_texts; ++i) {
        // The first is the selected one: a colour of its own.
        const std::uint32_t colour = i == 0 ? 0x80F0F0F0u : 0x80808080u;

        out[i] = openrac_rac2_gui_text{
            1u,
            colour,
            200.0f,
            100.0f + 20.0f * static_cast<float>(i),
            300.0f,
            112.0f + 20.0f * static_cast<float>(i),
            -1
        };
    }

    return g_texts;
}

// Returns no button prompt spots.
int openrac_rac2_take_prompt_spots(openrac_rac2_prompt_spot*) {
    return 0;
}

// Returns no UI quads.
int openrac_rac2_take_ui_quads(openrac_rac2_ui_quad*) {
    return 0;
}

// Does nothing: there are no UI quads.
void openrac_rac2_ui_quads_tick(void) {}

// Returns no map.
int openrac_rac2_take_map(float*) {
    return 0;
}

// Does nothing: there is no map.
void openrac_rac2_map_move(float, float, float) {}

// Does nothing: the checks need no screen size.
void openrac_rac2_screen_size(float*, float*) {}

// The follow camera's hook (follow_mouse.h), as the host keeps it.
openrac_rac2_follow_mouse_fn g_follow_mouse = nullptr;

// Keeps the follow camera's mouse hook the mod set.
void openrac_rac2_set_follow_mouse(openrac_rac2_follow_mouse_fn fn) {
    g_follow_mouse = fn;
}

// The aligned camera's hook (follow_mouse.h), as the host keeps it.
openrac_rac2_aligned_mouse_fn g_aligned_mouse = nullptr;

// Keeps the aligned camera's mouse hook the mod set.
void openrac_rac2_set_aligned_mouse(openrac_rac2_aligned_mouse_fn fn) {
    g_aligned_mouse = fn;
}

// Gives straight up as the follow camera's axis; returns 1 for an axis given.
int openrac_rac2_follow_axis(float up[3]) {
    up[0] = 0.0f;
    up[1] = 0.0f;
    up[2] = 1.0f;
    return 1;
}

// Returns the follow camera's tilt range: 40 degrees, in radians.
float openrac_rac2_follow_tilt_range(void) {
    return 0.69813168f;
}
}

namespace openrac::frontend {
// The mouse turn hook the mod set (frontend/mouse_turn.h).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
MouseTurnFn g_mouse_turn = nullptr;

// Keeps the mouse turn hook the mod set.
void set_mouse_turn(MouseTurnFn fn) {
    g_mouse_turn = fn;
}
}  // namespace openrac::frontend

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

// The host's state as the mod sees it, set and read by the checks.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
std::vector<std::uint8_t> g_memory(kMemorySize);
std::string g_version = "ntsc";        // the game version
openrac_input g_input{};               // this frame's keys and mouse
openrac_pad_fn g_pad = nullptr;        // the mod's pad callback
void* g_pad_user = nullptr;            // the pad callback's user pointer
int g_capture = -1;                    // the mouse capture asked last, -1 for none
std::uint32_t g_taken = 0;             // the devices the mod took
bool g_prompts = true;                 // the "key_prompts" setting
const char* g_gyro = "off";            // the "gyro" setting
const char* g_prompt_device = "auto";  // the "prompt_device" setting

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Prints a message of the mod's.
void host_log(openrac_mod*, int level, const char* text) {
    std::printf("[%d] keyboard-mouse: %s\n", level, text);
}

// Prints the reason the mod gave for failing to load.
void host_fail(openrac_mod*, const char* reason) {
    std::printf("failed: %s\n", reason);
}

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
bool g_low_latency = true;  // the "mouse_low_latency" setting

// The settings the mod wrote (setting_set_*), as their JSON-less text: they read back as written.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
std::map<std::string, std::string> g_written;

// Returns the text the mod wrote for `key`, or null when it wrote none.
const std::string* written(const char* key) {
    const auto it = g_written.find(key);

    return it != g_written.end() ? &it->second : nullptr;
}

// Returns the setting `key` as the mod wrote it, or the test's default.
int setting_bool(openrac_mod*, const char* key) {
    // A setting the mod wrote reads back as written.
    if (const std::string* w = written(key)) {
        return *w == "true" ? 1 : 0;
    }

    // The button labels follow the check's choice.
    if (std::strcmp(key, "key_prompts") == 0) {
        return g_prompts ? 1 : 0;
    }

    // Low-latency mouse follows the check's choice.
    if (std::strcmp(key, "mouse_low_latency") == 0) {
        return g_low_latency ? 1 : 0;
    }

    // The aim vignette is on, so its overlay can be checked.
    if (std::strcmp(key, "aim_vignette") == 0) {
        return 1;
    }

    return std::strcmp(key, "capture_cursor") == 0 || std::strcmp(key, "menu_mouse") == 0 ? 1 : 0;
}

// Returns 0 for every whole-number setting.
std::int64_t setting_int(openrac_mod*, const char*) {
    return 0;
}

// Returns the setting `key` as the mod wrote it, or the test's default.
double setting_float(openrac_mod*, const char* key) {
    // A setting the mod wrote reads back as written.
    if (const std::string* w = written(key)) {
        return std::stod(*w);
    }

    // Both mouse sensitivities at 1, so a turn is the mouse's motion.
    if (std::strcmp(key, "mouse_sensitivity") == 0
        || std::strcmp(key, "mouse_sensitivity_y") == 0) {
        return 1.0;
    }

    // Walking is half the stick.
    if (std::strcmp(key, "walk_speed") == 0) {
        return 0.5;
    }

    // The quick select's dead zone, in the mouse's units.
    if (std::strcmp(key, "quick_select_dead_zone") == 0) {
        return 30.0;
    }

    return 0.0;  // stick_ramp_ms: at once
}

// The Aim bind (none by default; the Modern preset's right click is the Quick Select's here).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
const char* g_aim_bind = "";

// Returns the setting `key` as the mod wrote it, or the test's default.
const char* setting_string(openrac_mod*, const char* key) {
    // A setting the mod wrote reads back as written.
    if (const std::string* w = written(key)) {
        return w->c_str();
    }

    // The Aim bind follows the check's choice.
    if (std::strcmp(key, "aim") == 0) {
        return g_aim_bind;
    }

    // Every other bind is its default key.
    for (const kbm::ActionInfo& a : kbm::kActions) {
        // The action named by `key` gives its default.
        if (std::strcmp(a.key, key) == 0) {
            return a.fallback;
        }
    }

    // The gyro mode follows the check's choice.
    if (std::strcmp(key, "gyro") == 0) {
        return g_gyro;
    }

    // The labels' device follows the check's choice.
    if (std::strcmp(key, "prompt_device") == 0) {
        return g_prompt_device;
    }

    // Strafing while firing is off.
    if (std::strcmp(key, "strafe_fire") == 0) {
        return "off";
    }

    return std::strcmp(key, "camera_tilt") == 0 ? "hold" : "";
}

// Keeps the yes or no the mod wrote for `key`.
int set_bool(openrac_mod*, const char* key, int value) {
    g_written[key] = value != 0 ? "true" : "false";
    return OPENRAC_HOOK_OK;
}

// Keeps the whole number the mod wrote for `key`.
int set_int(openrac_mod*, const char* key, std::int64_t value) {
    g_written[key] = std::to_string(value);
    return OPENRAC_HOOK_OK;
}

// Keeps the number the mod wrote for `key`.
int set_float(openrac_mod*, const char* key, double value) {
    g_written[key] = std::to_string(value);
    return OPENRAC_HOOK_OK;
}

// Keeps the text the mod wrote for `key`.
int set_string(openrac_mod*, const char* key, const char* value) {
    g_written[key] = value;
    return OPENRAC_HOOK_OK;
}

// The mod's pages of the game's menus (openrac_api.ui_page ...): each page's callback, flags and
// what it last showed; the pause menu's row; the page opened last and the question asked last.
struct Page {
    openrac_ui_fn fn = nullptr;                     // The page's callback.
    void* user = nullptr;                           // The callback's user pointer.
    std::uint32_t flags = 0;                        // The page's flags.
    std::string title;                              // The title it last showed.
    std::vector<std::string> labels;                // Its items' labels.
    std::vector<std::vector<std::string>> choices;  // Each item's choices.
    std::vector<std::uint32_t> chosen;              // Each item's chosen choice.
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
std::vector<Page> g_pages;  // the pages, by number
std::string g_pause_item;   // the pause menu row's label
int g_pause_page = -1;      // the page the pause menu row opens
int g_opened = -2;          // the page opened last, -2 for none
std::string g_question;     // the question asked last

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Adds a page and returns its number.
int host_ui_page(openrac_mod*, std::uint32_t flags, openrac_ui_fn fn, void* user) {
    g_pages.push_back(Page{fn, user, flags, {}, {}, {}, {}});
    return static_cast<int>(g_pages.size()) - 1;
}

// Keeps the pause menu row and the page it opens.
int host_ui_pause_item(openrac_mod*, const char* label, int page) {
    g_pause_item = label;
    g_pause_page = page;
    return OPENRAC_HOOK_OK;
}

// Keeps what page `page` shows: its title, labels, choices and chosen choices.
int host_ui_set(openrac_mod*, int page, const openrac_ui_content* c) {
    Page& p = g_pages.at(static_cast<std::size_t>(page));

    p.title = c->title;
    p.labels.clear();
    p.choices.clear();
    p.chosen.clear();

    // Each item keeps its label, its choices and the chosen one.
    for (std::uint32_t i = 0; i < c->item_count; ++i) {
        p.labels.emplace_back(c->items[i].label);
        std::vector<std::string> values;

        values.reserve(c->items[i].choice_count);

        // The item's choices, in order.
        for (std::uint32_t k = 0; k < c->items[i].choice_count; ++k) {
            values.emplace_back(c->items[i].choices[k]);
        }

        p.choices.push_back(values);
        p.chosen.push_back(c->items[i].choice);
    }

    return OPENRAC_HOOK_OK;
}

// Keeps the page the mod opened.
int host_ui_open(openrac_mod*, int page) {
    g_opened = page;
    return OPENRAC_HOOK_OK;
}

// Keeps the question the mod asked.
int host_ui_confirm(openrac_mod*, int, const char* question, std::uint32_t) {
    g_question = question;
    return OPENRAC_HOOK_OK;
}

// Returns the item asked for as the cursor's.
int host_ui_cursor(openrac_mod*, int, int item) {
    return item;
}

// Plays no sound.
int host_ui_sound(openrac_mod*, int) {
    return OPENRAC_HOOK_OK;
}

// An event of page `page`: its kind, item, value and tag.
void page_event(int page, std::uint32_t kind, int item = -1, int value = 0, std::uint32_t tag = 0) {
    openrac_ui_event e{};

    e.size = sizeof e;
    e.kind = kind;
    e.item = item;
    e.value = value;
    e.tag = tag;
    e.cursor = item;
    const Page& p = g_pages.at(static_cast<std::size_t>(page));

    p.fn(p.user, page, &e);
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

// Item_Equip as the disc's build would give it (rac2.item.equip): the items it was asked for, and
// the name the mod looked it up by.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
std::vector<std::int32_t> g_equipped;
std::string g_equip_name;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Records the item asked for and returns 1 for equipped.
std::int32_t fake_equip(std::int32_t item) {
    g_equipped.push_back(item);
    return 1;
}

// Records the name looked up and returns the test's Item_Equip.
void* host_function(const char* name) {
    g_equip_name = name;
    return reinterpret_cast<void*>(&fake_equip);
}

// The mod's overlay (openrac_api.on_overlay), drawn by the checks on a picture of their own: how
// many rectangles it drew, and how far the nearest one's middle is from a point the check names.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
openrac_overlay_fn g_overlay = nullptr;  // the mod's overlay callback
void* g_overlay_user = nullptr;          // the overlay callback's user pointer
int g_rects = 0;                         // the rectangles drawn
float g_nearest = 1e9f;                  // the nearest middle's distance, far before any
float g_near_x = 0.0f;                   // the point measured from, across
float g_near_y = 0.0f;                   // the point measured from, down

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Keeps the mod's overlay callback.
int host_on_overlay(openrac_mod*, openrac_overlay_fn fn, void* user) {
    g_overlay = fn;
    g_overlay_user = user;
    return OPENRAC_HOOK_OK;
}

// Answers that the play status is unknown.
int host_play_status(openrac_play_status*) {
    return OPENRAC_HOOK_UNKNOWN;
}

// Draws the mod's overlay and measures its rectangles from (`near_x`, `near_y`).
void draw_overlay(float near_x, float near_y) {
    g_rects = 0;
    g_nearest = 1e9f;
    g_near_x = near_x;
    g_near_y = near_y;
    openrac_overlay o{};

    o.size = sizeof o;
    // The overlay calls it on the test's thread for each rectangle it draws.
    o.rect = [](void*, float x, float y, float w, float h, std::uint32_t) {
        ++g_rects;
        g_nearest =
            std::min(g_nearest, std::hypot(x + w * 0.5f - g_near_x, y + h * 0.5f - g_near_y));
    };
    g_overlay(g_overlay_user, &o);
}

// Returns the host table the mod loads with: the test's game, memory and callbacks.
openrac_api make_api() {
    openrac_api api{};

    api.size = sizeof api;
    api.api_major = OPENRAC_MOD_API_MAJOR;
    api.api_minor = OPENRAC_MOD_API_MINOR;
    api.game = "rac2";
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
    api.function = host_function;
    api.on_overlay = host_on_overlay;
    api.setting_set_bool = set_bool;
    api.setting_set_int = set_int;
    api.setting_set_float = set_float;
    api.setting_set_string = set_string;
    api.ui_page = host_ui_page;
    api.ui_pause_item = host_ui_pause_item;
    api.ui_set = host_ui_set;
    api.ui_open = host_ui_open;
    api.ui_confirm = host_ui_confirm;
    api.ui_cursor = host_ui_cursor;
    api.ui_sound = host_ui_sound;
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

// Holds `key` this frame.
void hold(int key) {
    g_input.keys[key] = OPENRAC_KEY_HELD;
}

// The pad report the mod writes: the buttons (pressed is 0) and the sticks.
struct Report {
    std::uint8_t bytes[18];  // The report's bytes, as the game reads them.

    // Returns the button bits.
    [[nodiscard]] std::uint16_t buttons() const {
        return static_cast<std::uint16_t>(bytes[0] | (bytes[1] << 8));
    }

    // Returns whether `button` is pressed.
    [[nodiscard]] bool held(std::uint16_t button) const { return (buttons() & button) == 0; }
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
constexpr int kKeyF = 9;
constexpr int kShiftLeft = 225;

// The table lives on: the mod keeps it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): stubs get no context.
openrac_api g_api{};

// Loads the mod with the test's host table and checks it took the keyboard and mouse.
void load_ok() {
    g_pages.clear();
    g_aim_overlay_active = nullptr;
    g_api = make_api();
    CHECK(openrac::keyboard_mouse::load(&g_api, reinterpret_cast<openrac_mod*>(1)) == 0);
    CHECK(g_taken == (OPENRAC_INPUT_KEYBOARD | OPENRAC_INPUT_MOUSE));
    CHECK(g_aim_overlay_active != nullptr);
}

// Checks which keys and buttons each of the game's places stands for.
void contexts() {
    CHECK(kbm2::context_of("foot") == kbm::Context::Play);
    CHECK(kbm2::context_of("ship") == kbm::Context::Play);
    // The free camera closes only with Select or R3: the map key must press Select there.
    CHECK(kbm2::context_of("look_around") == kbm::Context::Play);
    CHECK(
        kbm::buttons_for(kbm2::context_of("look_around"), kbm::bit(kbm::Action::Map), -1)
        == kbm::kSelect
    );
    CHECK(kbm2::context_of("menu") == kbm::Context::Menu);
    CHECK(kbm2::context_of("front_end") == kbm::Context::Menu);
    CHECK(kbm2::context_of("vendor") == kbm::Context::Vendor);
    CHECK(kbm2::context_of("dialog") == kbm::Context::Dialog);
    CHECK(kbm2::context_of("cutscene") == kbm::Context::Cutscene);
    CHECK(kbm2::context_of(nullptr) == kbm::Context::Cutscene);
    CHECK(kbm2::ship_swap(kbm::kCircle) == kbm::kSquare);
    CHECK(kbm2::ship_swap(kbm::kSquare | kbm::kCross) == (kbm::kCircle | kbm::kCross));
    const auto ship = kbm2::prompt_actions("ship");

    CHECK(ship[1] == kbm::Action::Fire);    // Square
    CHECK(ship[3] == kbm::Action::Wrench);  // Circle
}

// Checks the keys and the mouse in play, on foot and in the ship.
void play() {
    g_context = "foot";
    load_ok();
    // W: the left stick forward; Space: Cross; Shift: L2, Going Commando's own strafe.
    tick();
    hold(kKeyW);
    hold(kKeySpace);
    hold(kShiftLeft);
    Report r = read_pad();

    CHECK(r.bytes[5] < 0x40);
    CHECK(r.held(kbm::kCross));
    CHECK(r.held(kbm::kL2));
    CHECK(g_capture == 1);

    // The mouse turns the right stick in play.
    tick();
    g_input.mouse_dx = 20.0f;
    r = read_pad();
    CHECK(r.bytes[2] > 0x80);

    // The left click fires: Circle on foot, Square in the ship.
    tick();
    g_input.mouse_held = OPENRAC_MOUSE_LEFT;
    CHECK(read_pad().held(kbm::kCircle));
    g_context = "ship";
    tick();
    g_input.mouse_held = OPENRAC_MOUSE_LEFT;
    r = read_pad();
    CHECK(r.held(kbm::kSquare) && !r.held(kbm::kCircle));
    tick();
    hold(kKeyF);
    CHECK(read_pad().held(kbm::kCircle));
}

// In a menu the cursor is free, the mouse moves no stick, Enter is Cross.
void test_a_menu_frees_the_cursor() {
    g_context = "menu";
    tick();
    g_input.mouse_dx = 20.0f;
    hold(kKeyEnter);
    const Report r = read_pad();

    CHECK(g_capture == 0);
    CHECK(r.bytes[2] == 0x80);
    CHECK(r.held(kbm::kCross) && !r.held(kbm::kStart));
}

// The title: confirming presses Start as well; in the title's menus (a list shown) Start would go
// back, so confirming is Cross only.
void test_the_title_confirm_presses_start() {
    g_context = "front_end";
    tick();
    tick();
    hold(kKeyEnter);
    Report r = read_pad();

    CHECK(r.held(kbm::kCross) && r.held(kbm::kStart));
    g_texts = 3;
    tick();
    tick();
    hold(kKeyEnter);
    r = read_pad();
    CHECK(r.held(kbm::kCross) && !r.held(kbm::kStart));
}

// Clicks at (`x`, `y`) on the 512 by 416 screen and returns whether Cross was pressed in the
// click's frame or the three after it.
bool click(float x, float y) {
    const auto point = [&] {
        tick();
        g_input.pointer_x = x / 512.0f;
        g_input.pointer_y = y / 416.0f;
        g_input.pointer_inside = 1;
    };
    point();
    g_input.mouse_held = g_input.mouse_pressed = OPENRAC_MOUSE_LEFT;
    bool cross = read_pad().held(kbm::kCross);

    // A few frames more, so a press the mod sends late still counts.
    for (int i = 0; i < 3; ++i) {
        point();
        cross = read_pad().held(kbm::kCross) || cross;
    }

    return cross;
}

// A click beside the list's items confirms nothing; one on the selected item confirms it.
void test_a_click_confirms_only_the_selected_item() {
    g_context = "menu";
    tick();
    tick();
    CHECK(!click(450.0f, 380.0f));
    CHECK(click(250.0f, 106.0f));
    g_texts = 0;
    CHECK(
        kbm2::confirm_presses_start("front_end", 2) && !kbm2::confirm_presses_start("front_end", 3)
    );
    CHECK(!kbm2::confirm_presses_start("menu", 0) && !kbm2::confirm_presses_start(nullptr, 0));
}

// A dialog: Escape goes back (Triangle), never Cross. No context (a load): only skips.
void test_a_dialog_and_a_load() {
    g_context = "dialog";
    tick();
    tick();
    hold(41);  // Escape
    Report r = read_pad();

    CHECK(r.held(kbm::kTriangle) && !r.held(kbm::kCross));
    g_context = nullptr;
    tick();
    tick();
    hold(kKeyW);
    r = read_pad();
    CHECK(!r.held(kbm::kCross));
}

// Checks Enter, Escape and clicks in the menus, the title and a dialog.
void menus() {
    test_a_menu_frees_the_cursor();
    test_the_title_confirm_presses_start();
    test_a_click_confirms_only_the_selected_item();
    test_a_dialog_and_a_load();
}

namespace kp = openrac::key_prompts;

// Where the checks place the game's three button fonts and their palette (the bank), the word
// that points to the bank, and the game's texture table (the disc's addresses).
constexpr std::uint32_t kFontBank = 0x00100000u;
constexpr std::uint32_t kFontBankWord = 0x001B1604u;
constexpr std::uint32_t kTextureTable = 0x001B9740u;

// Returns the test's memory at guest address `address`.
std::uint8_t* guest(std::uint32_t address) {
    return g_memory.data() + address;
}

// Writes the game's three button fonts as the mod finds them: a pattern with the tabs it looks
// for, a grey palette after them, and the texture table and bank word that point there.
void write_prompt_fonts() {
    std::memcpy(guest(kFontBankWord), &kFontBank, 4);

    // Each of the three fonts gets its texels and the shared palette in the game's table.
    for (std::uint32_t f = 0; f < 3; ++f) {
        const auto texels = static_cast<std::uint16_t>(f * kp::kFontBytes / 16);
        const auto clut = static_cast<std::uint16_t>(3 * kp::kFontBytes / 16);

        std::memcpy(guest(kTextureTable + 16 * (f + 1) + 8), &texels, 2);
        std::memcpy(guest(kTextureTable + 16 * (f + 1) + 0xA), &clut, 2);
    }

    // A pattern in the fonts, so any change the mod makes shows.
    for (std::uint32_t i = 0; i < 3 * kp::kFontBytes; ++i) {
        g_memory[kFontBank + i] = static_cast<std::uint8_t>(i % 32);
    }

    // Each font gets the tabs the mod looks for.
    for (std::uint32_t f = 0; f < 3; ++f) {
        draw_tabs(guest(kFontBank + f * openrac::key_prompts::kFontBytes));
    }

    // A grey ramp palette, opaque, past its first entry.
    for (std::uint32_t i = 1; i < 256; ++i) {
        std::uint8_t* e = guest(kFontBank + 3 * kp::kFontBytes + 4 * i);

        e[0] = e[1] = e[2] = static_cast<std::uint8_t>(i);
        e[3] = 0x80;
    }
}

// Checks that the button icons show the keys only while the keyboard and mouse are in use.
void prompts() {
    g_context = "foot";
    write_prompt_fonts();

    const std::vector<std::uint8_t> game(
        g_memory.begin() + kFontBank,
        g_memory.begin() + kFontBank + (std::ptrdiff_t{3} * kp::kFontBytes)
    );
    const auto unchanged = [&] {
        return std::equal(game.begin(), game.end(), g_memory.begin() + kFontBank);
    };
    load_ok();
    g_keyboard_mouse_in_use = false;
    tick();
    read_pad();
    CHECK(unchanged());
    g_keyboard_mouse_in_use = true;
    tick();
    read_pad();
    CHECK(!unchanged());
    CHECK(!openrac::frontend::g_prompt_keys[0].empty());  // handed on for the mods' labels
    g_keyboard_mouse_in_use = false;
    tick();
    read_pad();
    CHECK(unchanged());
    CHECK(openrac::frontend::g_prompt_keys[0].empty());

    // Button icons fixed to the gamepad: never the keys.
    g_prompt_device = "gamepad";
    load_ok();
    g_keyboard_mouse_in_use = true;
    tick();
    read_pad();
    CHECK(unchanged());
    // Fixed to the keys: they stay on the gamepad too (a mouse or gyro beside it).
    g_prompt_device = "keyboard";
    load_ok();
    g_keyboard_mouse_in_use = false;
    tick();
    read_pad();
    CHECK(!unchanged());
    g_keyboard_mouse_in_use = false;
    g_prompt_device = "auto";
    load_ok();
}

// Checks that the mod does not load for another game or version.
void other_games() {
    // Not Going Commando, or a disc it has no addresses for: it does not load.
    g_version = "jp";
    g_api = make_api();
    CHECK(openrac::keyboard_mouse::load(&g_api, reinterpret_cast<openrac_mod*>(1)) != 0);
    g_version = "ntsc";
}

// Where the checks place the follow camera's records in the test's memory: the camera, its data
// (pointed to from the camera's 0x70), its tilt target and its turn.
constexpr std::uint32_t kCamera = 0x00150000u;
constexpr std::uint32_t kData = 0x00160000u;
constexpr std::uint32_t kTilt = 0x00170000u;
constexpr std::uint32_t kTurn = 0x00170010u;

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

// Once the camera has been seen, sideways motion turns both of its offsets and the stick stays at
// rest.
void test_the_mouse_turns_the_follow_camera() {
    g_context = "foot";
    load_ok();
    CHECK(g_follow_mouse != nullptr);
    std::memcpy(g_memory.data() + kCamera + 0x70u, &kData, 4);

    // Both of the camera's offsets start 5 units behind, level.
    for (const std::uint32_t off : {0x160u, 0x170u}) {
        set_float(kData + off, -5.0f);
        set_float(kData + off + 4u, 0.0f);
        set_float(kData + off + 8u, 0.0f);
    }

    set_float(kTilt, 0.0f);

    // The first tick the camera is not known yet: the mouse is the right stick.
    tick();
    g_input.mouse_dx = 20.0f;
    CHECK(read_pad().bytes[2] != 0x80);
    g_follow_mouse(kCamera, kTurn, kTilt);

    // Once seen, sideways motion turns both offsets about up, the stick stays at rest.
    tick();
    g_input.mouse_dx = 100.0f;
    CHECK(read_pad().bytes[2] == 0x80);
    g_follow_mouse(kCamera, kTurn, kTilt);
    const float yaw = -100.0f * kbm::kRadiansPerPixel;

    CHECK(std::abs(mem_float(kData + 0x160u) - (-5.0f * std::cos(yaw))) < 1e-4f);
    CHECK(std::abs(mem_float(kData + 0x164u) - (-5.0f * std::sin(yaw))) < 1e-4f);
    CHECK(std::abs(mem_float(kData + 0x174u) - mem_float(kData + 0x164u)) < 1e-6f);
    CHECK(mem_float(kData + 0x168u) == 0.0f);
}

// Mouse down raises the eye, and the tilt is held as the game's target.
void test_mouse_down_raises_the_eye() {
    tick();
    g_input.mouse_dy = 100.0f;
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    CHECK(mem_float(kData + 0x168u) > 0.5f && mem_float(kData + 0x178u) > 0.5f);
    const float w = mem_float(kData + 0x1C8u);

    CHECK(w > 0.0f && mem_float(kTilt) > 0.3f);
    tick();
    read_pad();
    set_float(kTilt, 0.0f);
    g_follow_mouse(kCamera, kTurn, kTilt);
    CHECK(mem_float(kData + 0x1C8u) == w && mem_float(kTilt) > 0.3f);
}

// A turn the game locks, or a menu, leaves the camera where it is.
void test_a_lock_or_a_menu_leaves_the_camera() {
    // The game locks the turn: the mouse leaves it be.
    std::int32_t lock = 1;

    std::memcpy(g_memory.data() + kData + 0x1D0u, &lock, 4);
    const float x = mem_float(kData + 0x160u);

    tick();
    g_input.mouse_dx = 100.0f;
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    CHECK(mem_float(kData + 0x160u) == x);
    lock = 0;
    std::memcpy(g_memory.data() + kData + 0x1D0u, &lock, 4);

    // A menu: the camera is not the mouse's.
    g_context = "menu";
    tick();
    g_input.mouse_dx = 100.0f;
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    CHECK(mem_float(kData + 0x160u) == x);
}

// With the Mirrored Levels cheat on, the mouse turns the cameras the other way round, so the
// mirrored picture still turns the way the mouse moves: as the right stick and on the follow camera.
void test_mirrored_levels_turn_the_mouse_around() {
    constexpr std::uint32_t kMirror = 0x001A7A44u;  // the cheat's byte on NTSC-U v1.01

    // The right stick before the camera is seen, without the cheat and then with it.
    g_context = "foot";
    load_ok();
    tick();
    g_input.mouse_dx = 20.0f;
    const int plain = read_pad().bytes[2] - 0x80;

    load_ok();
    g_memory[kMirror] = 1;
    tick();
    g_input.mouse_dx = 20.0f;
    const int mirrored = read_pad().bytes[2] - 0x80;

    CHECK(plain * mirrored < 0);

    // Both of the camera's offsets start 5 units behind, level; the camera is seen.
    for (const std::uint32_t off : {0x160u, 0x170u}) {
        set_float(kData + off, -5.0f);
        set_float(kData + off + 4u, 0.0f);
        set_float(kData + off + 8u, 0.0f);
    }

    g_follow_mouse(kCamera, kTurn, kTilt);

    // The follow camera turns by the other sign than test_the_mouse_turns_the_follow_camera's.
    tick();
    g_input.mouse_dx = 100.0f;
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    const float yaw = 100.0f * kbm::kRadiansPerPixel;

    CHECK(std::abs(mem_float(kData + 0x160u) - (-5.0f * std::cos(yaw))) < 1e-4f);
    CHECK(std::abs(mem_float(kData + 0x164u) - (-5.0f * std::sin(yaw))) < 1e-4f);
    g_memory[kMirror] = 0;
}

// The mouse turns the follow camera itself once the camera has been seen: no right stick, the
// eye's offsets turned at once, and the tilt held through the game's target.
void follow_camera() {
    test_the_mouse_turns_the_follow_camera();
    test_mouse_down_raises_the_eye();
    test_a_lock_or_a_menu_leaves_the_camera();
    test_mirrored_levels_turn_the_mouse_around();
}

// The mouse turning the first-person view (L1) writes its rows as the game builds them: the side
// up x view, which the hero's aim copies and places his gun by, the up view x side.
void first_person_rows() {
    constexpr std::uint32_t kView = 0x00158000u;
    constexpr std::uint32_t kViewState = 0x00159000u;
    const float world_up[3] = {0.0f, 0.0f, 1.0f};

    g_context = "foot";
    load_ok();
    CHECK(g_aligned_mouse != nullptr);
    set_float(kView, 1.0f);
    set_float(kView + 4u, 0.0f);
    set_float(kView + 8u, 0.0f);
    set_float(kViewState + 0x10u, 0.0f);
    tick();
    read_pad();
    g_aligned_mouse(kView, kViewState, world_up, 0, 0);
    tick();
    g_input.mouse_dx = 100.0f;
    read_pad();
    g_aligned_mouse(kView, kViewState, world_up, 0, 0);
    const kbm::Vec3 view{mem_float(kView), mem_float(kView + 4u), mem_float(kView + 8u)};

    const kbm::Vec3 side{
        mem_float(kView + 0x10u), mem_float(kView + 0x14u), mem_float(kView + 0x18u)
    };
    const kbm::Vec3 game_side = kbm::cross(kbm::kWorldUp, view);

    CHECK(std::abs(view.y) > 0.01f);
    CHECK(std::abs(side.x - game_side.x) < 1e-5f && std::abs(side.y - game_side.y) < 1e-5f);
    CHECK(std::abs(mem_float(kView + 0x28u) - 1.0f) < 1e-5f);
}

using openrac::frontend::g_gyro_available;
using openrac::frontend::g_gyro_yaw;

// Puts both of the camera's offsets 5 units behind, level.
void reset_offsets() {
    // Both of the camera's offsets start 5 units behind, level.
    for (const std::uint32_t off : {0x160u, 0x170u}) {
        set_float(kData + off, -5.0f);
        set_float(kData + off + 4u, 0.0f);
        set_float(kData + off + 8u, 0.0f);
    }
}

// Runs one frame with the cursor free and what `setup` sets, and returns whether the camera did
// not turn.
template <typename Setup>
bool no_gyro_turn(Setup&& setup) {
    reset_offsets();
    tick();
    g_input.captured = 0;
    setup();
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);

    return mem_float(kData + 0x164u) == 0.0f;
}

// With the gyro always on, the controller turning turns the follow camera, the cursor free.
void test_the_gyro_turns_the_camera() {
    g_context = "foot";
    g_gyro = "always";
    load_ok();
    CHECK(openrac::frontend::g_gyro_options.enabled);
    std::memcpy(g_memory.data() + kCamera + 0x70u, &kData, 4);
    reset_offsets();
    g_gyro_available = true;
    g_gyro_yaw = 0.0f;
    tick();
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);  // the camera is seen

    // The controller turned 0.1 rad left: the camera too, with the cursor free.
    tick();
    g_input.captured = 0;
    g_gyro_yaw = 0.1f;
    CHECK(read_pad().bytes[2] == 0x80);
    g_follow_mouse(kCamera, kTurn, kTilt);
    CHECK(std::abs(mem_float(kData + 0x164u) - (-5.0f * std::sin(0.1f))) < 1e-4f);
}

// In a menu it does nothing.
void test_the_gyro_turns_nothing_in_a_menu() {
    reset_offsets();
    g_context = "menu";
    tick();
    g_input.captured = 0;
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    CHECK(mem_float(kData + 0x164u) == 0.0f);
}

// Only while aiming: not while walking, yes while L2 strafes.
void test_aiming_gyro_turns_only_while_strafing() {
    g_context = "foot";
    g_gyro = "aiming";
    load_ok();
    tick();
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    tick();
    g_input.captured = 0;
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    CHECK(mem_float(kData + 0x164u) == 0.0f);
    tick();
    g_input.captured = 0;
    hold(kShiftLeft);  // the strafe key: L2
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    CHECK(std::abs(mem_float(kData + 0x164u) - (-5.0f * std::sin(0.1f))) < 1e-4f);
}

// Edges, gyro always on: none of these turn the camera.
void test_the_gyro_edges_turn_nothing() {
    g_gyro = "always";
    load_ok();
    tick();
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    // The Quick Select held open: the gyro does not move the ring or the camera.
    CHECK(no_gyro_turn([] {
        g_input.captured = 1;
        g_input.mouse_held = OPENRAC_MOUSE_RIGHT;
    }));
    // The port's overlay open, or the window not focused.
    CHECK(no_gyro_turn([] { g_input.overlay = 1; }));
    CHECK(no_gyro_turn([] { g_input.focused = 0; }));
    // No gyro read (no controller with one).
    CHECK(no_gyro_turn([] { g_gyro_available = false; }));
    g_gyro_available = true;
    // The cursor free: the mouse's motion is not the camera's, the gyro's still is.
    g_gyro_yaw = 0.0f;
    CHECK(no_gyro_turn([] { g_input.mouse_dx = 100.0f; }));
}

// The pad's right stick out: it wins, as over the mouse.
void test_the_right_stick_wins_over_the_gyro() {
    reset_offsets();
    tick();
    g_input.captured = 0;
    g_gyro_yaw = 0.1f;
    {
        Report r{};
        r.bytes[0] = r.bytes[1] = 0xFF;
        r.bytes[2] = 0xFF;  // right stick fully right
        r.bytes[3] = r.bytes[4] = r.bytes[5] = 0x80;
        g_pad(g_pad_user, 0, r.bytes, 18);
    }
    g_follow_mouse(kCamera, kTurn, kTilt);
    CHECK(mem_float(kData + 0x164u) == 0.0f);
}

// The frames between ticks: with the cursor free they leave the mouse's motion out.
void test_the_frames_between_ticks() {
    tick();
    g_input.captured = 0;
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    openrac::frontend::MouseTurn turn;

    CHECK(openrac::frontend::g_mouse_turn != nullptr);
    CHECK(openrac::frontend::g_mouse_turn(200.0f, 0.0f, &turn));
    CHECK(turn.yaw == 0.0f);
    // Captured, they show it.
    tick();
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    CHECK(openrac::frontend::g_mouse_turn(200.0f, 0.0f, &turn) && turn.yaw != 0.0f);
}

// The gyro button's names: each choice of the manifest is a button, "none" none.
void test_the_gyro_button_names() {
    CHECK(kbm::gyro_button_of("none") == -1 && kbm::gyro_button_of("") == -1);

    // Every button the manifest offers has a number.
    for (const char* name :
         {"touchpad",
          "rightstick",
          "leftstick",
          "rightshoulder",
          "leftshoulder",
          "paddle1",
          "paddle2",
          "paddle3",
          "paddle4",
          "misc1"}) {
        CHECK(kbm::gyro_button_of(name) >= 0);
    }

    g_gyro_available = false;
    g_gyro_yaw = 0.0f;
    g_gyro = "off";
}

// The gyro turns the follow camera as the mouse does, with the cursor free (a gamepad player), in
// play only, and for "aiming" only while strafing.
void gyro_follow() {
    test_the_gyro_turns_the_camera();
    test_the_gyro_turns_nothing_in_a_menu();
    test_aiming_gyro_turns_only_while_strafing();
    test_the_gyro_edges_turn_nothing();
    test_the_right_stick_wins_over_the_gyro();
    test_the_frames_between_ticks();
    test_the_gyro_button_names();
}

// The hero's facing, in radians, on the NTSC disc (the hero's record, seen in game code).
constexpr std::uint32_t kHeroYaw = 0x00189E20u + 0x98u;

// USB HID key codes of the Q and G keys: the camera reset and the Aim bind the checks set.
constexpr int kKeyQ = 20;
constexpr int kKeyG = 10;

// Runs `ticks` frames, each with what `input` sets held, and the follow camera's hook after each.
template <typename Input>
void run_ticks(int ticks, Input&& input) {
    // One frame a tick, with the input the check gives held in each.
    for (int i = 0; i < ticks; ++i) {
        tick();
        input();
        read_pad();
        g_follow_mouse(kCamera, kTurn, kTilt);
    }
}

// Holds nothing.
void no_input() {}

// Holds the Aim key.
void hold_aim() {
    g_input.keys[kKeyG] = OPENRAC_KEY_HELD;
}

// Q swings the follow camera round behind a hero facing +y.
void test_q_swings_the_camera_behind() {
    g_version = "ntsc";
    g_context = "foot";
    g_aim_bind = "KeyG";
    std::fill(g_memory.begin(), g_memory.end(), 0);
    load_ok();
    std::memcpy(g_memory.data() + kCamera + 0x70u, &kData, 4);

    // Both of the camera's offsets start 5 units behind, level.
    for (const std::uint32_t off : {0x160u, 0x170u}) {
        set_float(kData + off, -5.0f);
        set_float(kData + off + 4u, 0.0f);
        set_float(kData + off + 8u, 1.0f);
    }

    // Ratchet faces +y: behind him is -y.
    set_float(kHeroYaw, 1.5707964f);
    run_ticks(1, no_input);

    // Q: after the swing the eye is behind him, at the same distance and height.
    run_ticks(1, [] { g_input.keys[kKeyQ] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED; });
    run_ticks(40, no_input);
    CHECK(std::abs(mem_float(kData + 0x160u)) < 1e-3f);
    CHECK(std::abs(mem_float(kData + 0x164u) - (-5.0f)) < 1e-3f);
    CHECK(std::abs(mem_float(kData + 0x168u) - 1.0f) < 1e-4f);
    CHECK(std::abs(mem_float(kData + 0x174u) - (-5.0f)) < 1e-3f);
}

// Ratchet turns round (faces -y): Q again, and the mouse moving sideways stops the swing short.
void test_the_mouse_stops_the_swing() {
    set_float(kHeroYaw, -1.5707964f);
    run_ticks(1, [] { g_input.keys[kKeyQ] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED; });
    run_ticks(3, no_input);
    run_ticks(1, [] { g_input.mouse_dx = 1.0f; });
    const float stopped = mem_float(kData + 0x164u);

    run_ticks(40, no_input);
    CHECK(stopped < 0.0f && mem_float(kData + 0x164u) == stopped);
}

// Aim held: L1 (the first-person view), the follow camera left as it was, the picture's edges
// darkened (the crosshair is the game's own).
void test_aim_presses_l1_and_darkens_the_edges() {
    const float before = mem_float(kData + 0x164u);

    tick();
    hold_aim();
    const Report r = read_pad();

    CHECK(r.held(kbm::kL1) && !r.held(kbm::kL2));
    run_ticks(10, hold_aim);
    CHECK(mem_float(kData + 0x164u) == before);
    CHECK(g_overlay != nullptr);
    CHECK(g_aim_overlay_active());
    draw_overlay(256.0f, 224.0f);
    CHECK(g_rects == 4 * 12 && g_nearest > 100.0f);
}

// The movement keys leave the stick alone while aiming: the first-person view turns with it.
void test_aiming_leaves_the_stick_alone() {
    tick();
    hold_aim();
    g_input.keys[kKeyW] = OPENRAC_KEY_HELD;
    const Report r = read_pad();

    CHECK(r.bytes[4] == 0x80 && r.bytes[5] == 0x80);
}

// Let go: the look fades, then the overlay draws nothing; L1 up.
void test_letting_go_of_aim() {
    run_ticks(10, no_input);
    draw_overlay(256.0f, 224.0f);
    CHECK(g_rects == 0);
    CHECK(!g_aim_overlay_active());
    tick();
    CHECK(!read_pad().held(kbm::kL1));
}

// Not on foot (swimming): Aim is L1 only, no look on the picture.
void test_aim_when_swimming() {
    g_context = "swim";
    run_ticks(10, hold_aim);
    draw_overlay(256.0f, 224.0f);
    CHECK(g_rects == 0);
    g_context = "foot";
    g_aim_bind = "";
}

// Q swings the follow camera round behind Ratchet over its ticks, and the mouse turning sideways
// stops the swing. Aim held on foot presses L1 (the first-person view) and darkens the picture's
// edges, the movement keys leaving the stick alone; let go, the overlay draws nothing.
void camera_reset_and_aim() {
    test_q_swings_the_camera_behind();
    test_the_mouse_stops_the_swing();
    test_aim_presses_l1_and_darkens_the_edges();
    test_aiming_leaves_the_stick_alone();
    test_letting_go_of_aim();
    test_aim_when_swimming();
}

// Where one disc keeps what the mod reads (seen in game code).
struct Where {
    const char* version;  // The game version.
    std::uint32_t hero;   // The hero's record.
    std::uint32_t slots;  // The Quick Select's slots.
    const char* equip;    // Item_Equip's name in the decompilation.
};

// The held item's offset in the hero's record (seen in game code).
constexpr std::uint32_t kHeld = 0x1248u;

// USB HID key codes of the number keys 1 to 3 and X (Last weapon).
constexpr int kDigit1 = 30;
constexpr int kDigit2 = 31;
constexpr int kDigit3 = 32;
constexpr int kKeyX = 27;

// Writes `item` as the item in the hero's hand on disc `w`.
void set_held(const Where& w, std::int32_t item) {
    std::memcpy(&g_memory[w.hero + kHeld], &item, sizeof item);
}

// Presses `key` for one frame.
void press_key(int key) {
    tick();
    g_input.keys[key] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED;
    read_pad();
}

// Turns the mouse wheel by `notches` for one frame.
void turn_wheel(float notches) {
    tick();
    g_input.wheel_y = notches;
    read_pad();
}

// Loads the mod on disc `w` with slots 1, 2 and 4 holding items (30, 42, 12), 30 in hand, X bound
// to Last weapon, and checks it looked Item_Equip up by the disc's name.
void load_with_slots(const Where& w) {
    g_version = w.version;
    g_context = "foot";
    std::fill(g_memory.begin(), g_memory.end(), 0);
    // Slots 1, 2 and 4 hold items (30, 42, 12); 3 and the rest are empty. 30 is in hand.
    const std::int32_t slots[8] = {30, 42, 0, 12, 0, 0, 0, 0};

    std::memcpy(&g_memory[w.slots], slots, sizeof slots);
    set_held(w, 30);
    g_written = {{"weapon_last", "KeyX"}};
    load_ok();
    CHECK(g_equip_name == w.equip);
    g_equipped.clear();
}

// 2: slot 2's item. 3: an empty slot, nothing. 1: the item in hand, nothing. The wheel down: the
// next slot that holds an item (slot 4's 12); a second notch before he has it out goes on from
// it, round to slot 1's 30. Up: back the other way.
void check_number_keys_and_wheel(const Where& w) {
    press_key(kDigit2);
    CHECK(g_equipped == std::vector<std::int32_t>{42});
    press_key(kDigit3);
    CHECK(g_equipped.size() == 1);
    // The hero dropped the request (he was still switching): 2 again asks again.
    press_key(kDigit2);
    CHECK(g_equipped == (std::vector<std::int32_t>{42, 42}));
    set_held(w, 42);
    press_key(kDigit2);
    CHECK(g_equipped.size() == 2);
    set_held(w, 42);
    turn_wheel(-1.0f);
    CHECK(g_equipped.back() == 12);
    turn_wheel(-1.0f);
    CHECK(g_equipped.back() == 30);
    set_held(w, 30);
    turn_wheel(1.0f);
    CHECK(g_equipped.back() == 12);
}

// Not with the Quick Select held open, nor in the ship, swimming or in a menu; on foot again 1
// takes slot 1's item, and with 30 out and 12 before it, X takes 12 back.
void check_where_no_weapon_is_taken(const Where& w) {
    const std::size_t asked = g_equipped.size();

    set_held(w, 12);
    tick();
    g_input.mouse_held = OPENRAC_MOUSE_RIGHT;
    g_input.keys[kDigit1] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED;
    read_pad();
    CHECK(g_equipped.size() == asked);

    // The places where no weapon is taken: the ship, swimming and the menus.
    for (const char* c : {"ship", "swim", "menu"}) {
        g_context = c;
        press_key(kDigit1);
        turn_wheel(-1.0f);
        CHECK(g_equipped.size() == asked);
    }

    g_context = "foot";
    press_key(kDigit1);
    CHECK(g_equipped.size() == asked + 1 && g_equipped.back() == 30);

    // 30 out now, 12 before it: X takes 12 back.
    set_held(w, 30);
    tick();
    read_pad();
    press_key(kKeyX);
    CHECK(g_equipped.size() == asked + 2 && g_equipped.back() == 12);
}

// The number keys and the wheel take a Quick Select slot's item through Item_Equip, on each disc at
// its own addresses: on foot only, not with the ring open, and never the item already in hand. Last
// weapon takes the item held before the one in hand.
void weapons() {
    // Each disc, with the addresses of its own build.
    for (const Where& w :
         {Where{"ntsc", 0x00189E20u, 0x001A73B8u, "func_002AD860"},
          Where{"pal", 0x00189EA0u, 0x001A7438u, "func_002AE3C0"},
          Where{"ntsc2", 0x00189E20u, 0x001A73B8u, "func_002AE6C8"}}) {
        load_with_slots(w);
        check_number_keys_and_wheel(w);
        check_where_no_weapon_is_taken(w);
    }

    g_written.clear();
    g_version = "ntsc";
}

// Returns page `page` of the mod's pages.
const Page& page_of(int page) {
    return g_pages[static_cast<std::size_t>(page)];
}

// Loads the mod in a menu and shows its Keyboard and mouse page, checks the page's first state,
// and returns its number.
int open_controls_page() {
    g_context = "menu";
    g_written.clear();
    load_ok();
    CHECK(g_pause_item == "Keyb. and Mouse" && g_pause_page >= 0);
    const int main_page = g_pause_page;

    page_event(main_page, OPENRAC_UI_SHOW);
    const Page& m = page_of(main_page);

    CHECK(m.title == "Keyboard and mouse" && m.labels.size() == 10);
    CHECK(m.labels[0] == "Device" && m.chosen[0] == 0);
    CHECK(m.labels[5] == "Key icons" && m.chosen[5] == 1);
    CHECK(m.labels[6] == "Keys" && m.choices[6][m.chosen[6]] == "Default");

    return main_page;
}

// A stepped choice is its setting at once, and the Modern preset sets every key.
void test_choices_and_the_modern_preset(int main_page) {
    const Page& m = page_of(main_page);

    // The device: the gamepad's icons, and the mouse no longer the camera's on the pad.
    page_event(main_page, OPENRAC_UI_CHANGE, 0, 2);
    CHECK(g_written["prompt_device"] == "gamepad" && g_written["mouse_with_gamepad"] == "false");
    CHECK(m.chosen[0] == 2);
    // The sensitivity, by tenths.
    page_event(main_page, OPENRAC_UI_CHANGE, 1, 19);
    CHECK(std::abs(std::stod(g_written["mouse_sensitivity"]) - 2.0) < 1e-6);

    // The Modern preset: right click aims, middle click the Quick Select, F the wrench, Left Shift
    // dodges (the strafe's key left free), X the last weapon; the strafe while firing.
    page_event(main_page, OPENRAC_UI_CHANGE, 6, 3);
    CHECK(g_written["aim"] == "MouseRight" && g_written["quick_select"] == "MouseMiddle");
    CHECK(g_written["wrench"] == "KeyF" && g_written["jump"] == "Space");
    CHECK(g_written["dodge"] == "ShiftLeft" && g_written["strafe"].empty());
    CHECK(g_written["weapon_last"] == "KeyX" && g_written["strafe_fire"] == "firing");
    CHECK(m.choices[6][m.chosen[6]] == "Modern");
}

// Aim and combat: the aim's toggle and sensitivity, the vignette, the strafe while firing.
void test_the_aim_and_combat_page(int main_page) {
    page_event(main_page, OPENRAC_UI_CHOOSE, 7);
    const int combat = g_opened;

    page_event(combat, OPENRAC_UI_SHOW);
    const Page& a = page_of(combat);

    CHECK(a.title == "Aim and combat" && a.labels.size() == 4 && a.chosen[3] == 1);
    page_event(combat, OPENRAC_UI_CHANGE, 0, 1);
    CHECK(g_written["aim_toggle"] == "true" && a.chosen[0] == 1);
    page_event(combat, OPENRAC_UI_CHANGE, 1, 8);
    CHECK(std::abs(std::stod(g_written["aim_sensitivity"]) - 0.5) < 1e-6);
    page_event(combat, OPENRAC_UI_CHANGE, 2, 0);
    CHECK(g_written["aim_vignette"] == "false");
}

// Change keys opens the keys' page; its first row the page of moving keys, whose number it
// returns.
int open_moving_keys(int main_page) {
    page_event(main_page, OPENRAC_UI_CHOOSE, 8);
    const int keys_page = g_opened;

    page_event(keys_page, OPENRAC_UI_SHOW);
    page_event(keys_page, OPENRAC_UI_CHOOSE, 0);
    const int moving = g_opened;

    page_event(moving, OPENRAC_UI_SHOW);
    const Page& k = page_of(moving);

    CHECK(k.title == "Moving" && k.labels[5] == "Jump: Space");

    return moving;
}

// Jump chosen with Enter: Enter still down is not taken; once all is up, J is.
void test_a_key_is_taken_once_all_keys_are_up(int moving) {
    constexpr int kKeyJ = 13;
    const Page& k = page_of(moving);

    page_event(moving, OPENRAC_UI_CHOOSE, 5);
    CHECK(k.labels[5].find("press a key") != std::string::npos);
    tick();
    g_input.keys[kKeyEnter] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED;
    page_event(moving, OPENRAC_UI_FRAME);
    tick();
    page_event(moving, OPENRAC_UI_FRAME);
    tick();
    g_input.keys[kKeyJ] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED;
    page_event(moving, OPENRAC_UI_FRAME);
    CHECK(g_written["jump"] == "KeyJ" && k.labels[5] == "Jump: J");
}

// W for Jump: Move forward, of the same group, loses it. Escape (Triangle, the page's own back)
// while a key is being taken keeps it, and stays; not taking one, Triangle goes back.
void test_a_key_moves_within_its_group(int moving) {
    const Page& k = page_of(moving);

    page_event(moving, OPENRAC_UI_CHOOSE, 5);
    tick();
    page_event(moving, OPENRAC_UI_FRAME);
    tick();
    g_input.keys[kKeyW] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED;
    page_event(moving, OPENRAC_UI_FRAME);
    CHECK(g_written["jump"] == "KeyW" && g_written["move_forward"].empty());
    CHECK(k.labels[0] == "Move forward: None");

    // Escape (Triangle, the page's own back) while a key is being taken keeps it, and stays.
    page_event(moving, OPENRAC_UI_CHOOSE, 5);
    g_opened = -2;
    page_event(moving, OPENRAC_UI_BACK);
    CHECK(k.labels[5] == "Jump: W" && g_opened == -2);
    // Not taking one, Triangle goes back.
    page_event(moving, OPENRAC_UI_BACK);
    CHECK(g_opened == OPENRAC_UI_GO_BACK);
}

// From the player's own keys a preset asks first; the reset asks too, and puts it all back.
void test_the_reset_puts_it_all_back(int main_page) {
    const Page& m = page_of(main_page);

    page_event(main_page, OPENRAC_UI_SHOW);
    CHECK(m.choices[6][m.chosen[6]] == "Custom");
    g_question.clear();
    page_event(main_page, OPENRAC_UI_CHOOSE, 9);
    CHECK(!g_question.empty());
    page_event(main_page, OPENRAC_UI_ANSWER, -1, 1, 1u);
    CHECK(g_written["jump"] == "Space" && g_written["move_forward"] == "KeyW");
    CHECK(g_written["prompt_device"] == "auto" && g_written["mouse_with_gamepad"] == "true");
    CHECK(std::abs(std::stod(g_written["mouse_sensitivity"]) - 1.0) < 1e-6);
    CHECK(m.choices[6][m.chosen[6]] == "Default" && m.chosen[0] == 0);
    CHECK(g_written["aim_toggle"] == "false" && g_written["aim_vignette"] == "true");
    CHECK(g_written["strafe_fire"] == "off");

    g_written.clear();
    g_context = "foot";
}

// The pause menu's Keyboard and mouse page: a stepped choice is its setting at once; the Modern preset sets
// every key; a page of keys takes the next key pressed once the one that chose the row is let go,
// and takes it from any other action of the group; Escape keeps the key; the reset asks first.
void controls_page() {
    const int main_page = open_controls_page();

    test_choices_and_the_modern_preset(main_page);
    test_the_aim_and_combat_page(main_page);
    const int moving = open_moving_keys(main_page);

    test_a_key_is_taken_once_all_keys_are_up(moving);
    test_a_key_moves_within_its_group(moving);
    test_the_reset_puts_it_all_back(main_page);
}

// Strafe while firing: L2 held with Fire on foot and for half a second after (30 ticks at 60 a
// second), or always; not when off, nor while aiming (L1) or swimming.
void strafe_while_firing() {
    g_context = "foot";
    g_aim_bind = "KeyG";
    const auto with = [](const char* mode) {
        g_written.clear();
        g_written["strafe_fire"] = mode;
        load_ok();
    };
    const auto l2 = [](bool fire, bool aim = false) {
        tick();

        // Fire is the left click.
        if (fire) {
            g_input.mouse_held = OPENRAC_MOUSE_LEFT;
        }

        // Aim is the G key the check binds.
        if (aim) {
            g_input.keys[kKeyG] = OPENRAC_KEY_HELD;
        }

        return read_pad().held(kbm::kL2);
    };

    with("firing");
    CHECK(!l2(false));
    CHECK(l2(true));
    bool held_after = true;

    // The 29 ticks after the fire's own make up the half second.
    for (int i = 0; i < 29; ++i) {
        held_after = held_after && l2(false);
    }

    CHECK(held_after && !l2(false));
    // Aiming (first person) or swimming: no strafe of ours.
    CHECK(!l2(true, true));
    g_context = "swim";
    CHECK(!l2(true));
    g_context = "foot";

    with("always");
    CHECK(l2(false));
    with("off");
    CHECK(!l2(true));

    g_written.clear();
    g_aim_bind = "";
}

// Loads the mod afresh with `settings` written and the memory cleared.
void fresh_load(std::map<std::string, std::string> settings) {
    g_written = std::move(settings);
    std::fill(g_memory.begin(), g_memory.end(), 0);
    load_ok();
}

// Presses `key` in this frame.
void press_now(int key) {
    g_input.keys[key] = OPENRAC_KEY_HELD | OPENRAC_KEY_PRESSED;
}

// Aim toggles: a press aims (L1) and it stays without the key; another press stops.
void test_aim_toggles() {
    g_version = "ntsc";
    g_context = "foot";
    g_aim_bind = "KeyG";
    fresh_load({{"aim_toggle", "true"}});
    tick();
    press_now(kKeyG);
    CHECK(read_pad().held(kbm::kL1));
    tick();
    CHECK(read_pad().held(kbm::kL1));
    tick();
    press_now(kKeyG);
    read_pad();
    tick();
    CHECK(!read_pad().held(kbm::kL1));
}

// Dodge: right held, the strafe and right a tick, then jump, the flip over in eight ticks; with
// no key held it goes back.
void test_dodge() {
    constexpr int kKeyH = 11;
    constexpr int kKeyD = 7;

    fresh_load({{"dodge", "KeyH"}});
    tick();
    press_now(kKeyH);
    g_input.keys[kKeyD] = OPENRAC_KEY_HELD;
    Report r = read_pad();

    CHECK(r.held(kbm::kL2) && !r.held(kbm::kCross) && r.bytes[4] > 0xC0);
    tick();
    r = read_pad();
    CHECK(r.held(kbm::kL2) && r.held(kbm::kCross) && r.bytes[4] > 0xC0);

    // The flip's remaining ticks, with no key held.
    for (int i = 0; i < 6; ++i) {
        tick();
        r = read_pad();
    }

    CHECK(r.held(kbm::kL2) && !r.held(kbm::kCross));
    tick();
    CHECK(!read_pad().held(kbm::kL2));
    tick();
    press_now(kKeyH);
    r = read_pad();
    CHECK(r.held(kbm::kL2) && r.bytes[5] > 0xC0);
}

// Aiming at half the sensitivity: the camera the mouse turns (here the follow camera) turns by
// half the mouse's turn, and the vignette is drawn.
void test_aiming_at_half_the_sensitivity() {
    fresh_load({{"aim_sensitivity", "0.5"}});
    std::memcpy(g_memory.data() + kCamera + 0x70u, &kData, 4);

    // Both of the camera's offsets start 5 units behind.
    for (const std::uint32_t off : {0x160u, 0x170u}) {
        set_float(kData + off, -5.0f);
    }

    tick();
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    tick();
    g_input.keys[kKeyG] = OPENRAC_KEY_HELD;
    g_input.mouse_dx = 100.0f;
    read_pad();
    g_follow_mouse(kCamera, kTurn, kTilt);
    const float yaw = -50.0f * kbm::kRadiansPerPixel;

    CHECK(std::abs(mem_float(kData + 0x164u) - (-5.0f * std::sin(yaw))) < 1e-4f);

    // Aim held for eight ticks brings the vignette in.
    for (int i = 0; i < 8; ++i) {
        tick();
        g_input.keys[kKeyG] = OPENRAC_KEY_HELD;
        read_pad();
    }

    draw_overlay(256.0f, 224.0f);
    CHECK(g_rects == 4 * 12);

    g_written.clear();
    g_aim_bind = "";
}

// The comforts of a modern shooter: Aim toggles with a press; the mouse turns by aim_sensitivity's
// share while aiming; Dodge holds the strafe and the way the keys go (back when none) and presses
// jump a tick in.
void modern_comforts() {
    test_aim_toggles();
    test_dodge();
    test_aiming_at_half_the_sensitivity();
}

}  // namespace

int main() {
    contexts();
    weapons();

    // Play and the menus on both discs the mod has addresses for.
    for (const char* v : {"ntsc", "pal"}) {
        g_version = v;
        play();
        menus();
    }

    g_version = "ntsc";
    prompts();
    follow_camera();
    first_person_rows();
    gyro_follow();
    other_games();
    camera_reset_and_aim();
    controls_page();
    strafe_while_firing();
    modern_comforts();
    std::puts("keyboard-mouse rac2: all passed");

    return 0;
}
