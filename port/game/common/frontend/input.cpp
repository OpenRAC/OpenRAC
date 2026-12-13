// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The player's input side of the frontend, a slice of frontend/state.h: the on-screen touch pad
// (draw_touch_pad), the cursor the mods capture (apply_mouse_capture, capture_mouse), the keyboard
// and mouse as the mods read them (keyboard_mouse, take_keyboard), and the pad the game reads each
// frame (pad), with the scripted presses of OPENRAC_PRESS and Start's skip of a scene
// (skip_after_mods). The events themselves reach platform::Input in frontend.cpp's frame loop.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>

#include <SDL3/SDL.h>

#include "button_labels.h"
#include "common/env.h"
#include "common/log.h"
#include "debug_menu.h"
#include "debug_overlay.h"
#include "frontend.h"
#include "game/common/frontend/active_input.h"
#include "game/common/frontend/camera_latch.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/input_latency.h"
#include "game/common/frontend/state.h"
#include "game/common/frontend/touch_controls.h"
#include "mod_menu.h"
#include "mod_ui.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "program/control.h"
#include "renderer/ui/touch_overlay.h"
#include "settings.h"

namespace openrac::frontend {
namespace {

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): set_prompt_device and
// set_mouse_with_gamepad are free functions with no state pointer (11.4).

// The player's device for the labels of the pad's buttons (button_labels.h, interface 1.31): the
// keyboard and mouse, or the make of the first controller connected (none: the game's own icons).
// The device the labels show: -1 the one in use, 0 the gamepad's, 1 the keys (set_prompt_device).
// Only the game's thread touches it.
int g_prompt_device = -1;
// True while the mouse may turn the camera beside a gamepad (set_mouse_with_gamepad). Only the
// game's thread touches it.
bool g_mouse_with_gamepad = true;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Tells the button labels which device to show: the keys or a pad, and the make of the first
// controller connected. `keyboard_mouse` is true while the player is on the keyboard and mouse.
void publish_button_device(bool keyboard_mouse) {
    button_labels::Device device;

    // The player's choice, or the device in use when it is -1.
    device.keys = g_prompt_device < 0 ? keyboard_mouse : g_prompt_device == 1;
    int count = 0;

    // SDL's list of gamepads; none connected leaves the pad's labels as they are.
    if (SDL_JoystickID* pads = SDL_GetGamepads(&count)) {
        // The first controller connected decides the labels.
        if (count > 0) {
            // The make SDL reports picks the button names.
            // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the default is every other make
            switch (SDL_GetGamepadTypeForID(pads[0])) {
                // Sony's pads: the shapes.
                case SDL_GAMEPAD_TYPE_PS3:
                case SDL_GAMEPAD_TYPE_PS4:
                case SDL_GAMEPAD_TYPE_PS5:
                    device.pad = button_labels::Pad::PlayStation;
                    break;
                // Nintendo's pads: their letters.
                case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
                case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
                case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
                case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
                    device.pad = button_labels::Pad::Nintendo;
                    break;
                // Any other make reads as Xbox's letters, SDL's own layout.
                default:
                    device.pad = button_labels::Pad::Xbox;
                    break;
            }
        }

        SDL_free(pads);
    }

    button_labels::set_device(device);
}

// Gives the pad the screen's safe area: its left and right margins, in screen heights.
void place_touch_safe_area(platform::TouchPad& touch) {
    SDL_Rect safe{};
    int w = 0;
    int h = 0;

    // The safe area's left and right margins, in screen heights, when SDL can give them.
    if (SDL_GetWindowSafeArea(g->window->sdl(), &safe)
        && SDL_GetWindowSize(g->window->sdl(), &w, &h) && h > 0) {
        const float height = static_cast<float>(h);

        touch.set_safe_area(
            static_cast<float>(safe.x) / height, static_cast<float>(w - safe.x - safe.w) / height
        );
    }
}

// Follows the drawer's editing of the pad's layout: a reset, a layout the settings changed, and
// the end of an edit, which writes the pad's layout to the settings. `applied_layout` and
// `was_editing` are draw_touch_pad's, kept from frame to frame.
void follow_touch_layout(
    platform::TouchPad& touch,
    settings::Settings& set,
    std::string& applied_layout,
    bool& was_editing
) {
    const bool editing = debug_overlay::touch_editing();

    // The drawer's reset puts the default layout back, and the settings' is taken again below.
    if (debug_overlay::take_touch_reset()) {
        touch.reset_layout();
        applied_layout.clear();
    }

    // A layout changed in the settings, not by editing, is given to the pad.
    if (!editing && !was_editing && set.touch_layout != applied_layout) {
        touch.set_layout(set.touch_layout);
        applied_layout = set.touch_layout;
    }

    touch.set_editing(editing);
    debug_overlay::set_touch_guides(touch.guide_x(), touch.guide_y());
    touch.step_selected_size(debug_overlay::take_touch_size_steps());
    // -1 when no group is selected.
    debug_overlay::set_touch_selected(
        touch.selected() != platform::TouchGroup::Count ? touch.selected_size() : -1.0f
    );

    // Editing ended this frame: the pad's layout is written to the settings.
    if (was_editing && !editing) {
        set.touch_layout = touch.layout();
        applied_layout = set.touch_layout;
        settings::save();
    }

    was_editing = editing;
}

// Sets `view`'s pointer: the cursor in window `w`'s points, then in its pixels, then over the
// game's 4:3 picture. Leaves the pointer as it is when the window or the picture has no size.
void point_at_picture(KeyboardMouseView& view, SDL_Window* w) {
    // The cursor in the window's points, then in its pixels, then over the game's 4:3 picture: the
    // picture's box for the aspect setting, and the 4:3 middle of it where it is wider (where the
    // game's 2D screen, its menus, are drawn).
    float mx = 0.0f;
    float my = 0.0f;

    SDL_GetMouseState(&mx, &my);
    int points_w = 0;
    int points_h = 0;

    SDL_GetWindowSize(w, &points_w, &points_h);
    int window_width = 0;
    int window_height = 0;

    g->window->drawable_size(window_width, window_height);

    // A window with no size (minimised) has no cursor place.
    if (points_w <= 0 || points_h <= 0 || window_width <= 0 || window_height <= 0) {
        return;
    }

    const float px = mx * static_cast<float>(window_width) / static_cast<float>(points_w);
    const float py = my * static_cast<float>(window_height) / static_cast<float>(points_h);

    const Box box =
        frame_box(window_width, window_height, picture_aspect(window_width, window_height));

    // No picture drawn: nothing to point at.
    if (box.width <= 0 || box.height <= 0) {
        return;
    }

    const float tv_width =
        std::min(static_cast<float>(box.width), static_cast<float>(box.height) * kTvAspect);
    const float tv_x =
        static_cast<float>(box.x) + (static_cast<float>(box.width) - tv_width) / 2.0f;
    view.pointer_x = (px - tv_x) / tv_width;
    view.pointer_y = (py - static_cast<float>(box.y)) / static_cast<float>(box.height);
    // The menus follow the cursor only while the player is on the keyboard and mouse: a mouse left
    // over the window does not move them under a gamepad.
    view.pointer_inside = g->input.active_device() == platform::ActiveDevice::KeyboardMouse
                          && SDL_GetMouseFocus() == w && view.pointer_x >= 0.0f
                          && view.pointer_x <= 1.0f && view.pointer_y >= 0.0f
                          && view.pointer_y <= 1.0f;
}

// Whether an OPENRAC_PRESS entry of `kind` (0 or its letter: c, k, s or S) holds at this window
// frame, from `frame` for `length` frames (pad).
bool press_holds(char kind, unsigned long frame, unsigned long length) {
    // c: frames since control, once control has come.
    if (kind == 'c') {
        const std::int64_t since = static_cast<std::int64_t>(g->index) - g_route.control;

        return g_route.control >= 0 && since >= static_cast<std::int64_t>(frame)
               && since < static_cast<std::int64_t>(frame + length);
    }

    // k: the first FRAMES of each PERIOD window frames, before control, if skippable.
    if (kind == 'k') {
        return g_route.control < 0 && frame > 0 && skippable() && g->index % frame < length;
    }

    // s and S: as k, counted from the frame it became skippable; S after control too.
    if (kind == 's' || kind == 'S') {
        return (kind == 'S' || g_route.control < 0) && frame > 0 && skippable()
               && g_route.skippable_from >= 0
               && (static_cast<std::int64_t>(g->index) - g_route.skippable_from)
                          % static_cast<std::int64_t>(frame)
                      < static_cast<std::int64_t>(length);
    }

    // No letter: window frames from the start.
    return g->index >= frame && g->index < frame + length;
}

// Presses what the OPENRAC_PRESS entry at `at` holds at this window frame: its buttons into
// `buttons` (cleared, active low) and the sticks it names into `analog` (pad's order).
void press_entry(const char* at, std::uint16_t* buttons, std::uint8_t analog[4]) {
    // A press lasts 5 frames unless the entry says; the sticks rest at 128, the centre.
    unsigned long frame = 0;
    unsigned long mask = 0;
    unsigned long length = 5;
    unsigned int lx = 128;
    unsigned int ly = 128;
    unsigned int rx = 128;
    unsigned int ry = 128;
    // The entry's leading letter, if it has one, says what FRAME counts from.
    const char kind = *at == 'c' || *at == 'k' || *at == 's' || *at == 'S' ? *at : 0;

    // The number after a kind letter starts one character on.
    const int read = std::sscanf(
        at + (kind != 0 ? 1 : 0),
        "%lu:%lx:%lu:%u:%u:%u:%u",
        &frame,
        &mask,
        &length,
        &lx,
        &ly,
        &rx,
        &ry
    );
    const bool active = press_holds(kind, frame, length);

    // An entry needs FRAME and MASK; its buttons are pressed (cleared, active low).
    if (read >= 2 && active) {
        *buttons = static_cast<std::uint16_t>(*buttons & ~mask);

        // The entry names the left stick (fields 4 and 5).
        if (read >= 5) {
            analog[2] = static_cast<std::uint8_t>(lx);
            analog[3] = static_cast<std::uint8_t>(ly);
        }

        // The entry names the right stick too (fields 6 and 7).
        if (read >= 7) {
            analog[0] = static_cast<std::uint8_t>(rx);
            analog[1] = static_cast<std::uint8_t>(ry);
        }
    }
}

// Presses port 1's buttons by OPENRAC_PRESS2's entries `press2` (FRAME:MASK:FRAMES,...), counted
// on the window's frames.
void press_second_player(const std::string& press2, std::uint16_t* buttons) {
    // One entry per pass, separated by commas; the loop ends after the last.
    for (const char* at = press2.c_str(); at && *at;) {
        // A press lasts 5 frames unless the entry says.
        unsigned long frame = 0;
        unsigned long mask = 0;
        unsigned long length = 5;

        // An entry with FRAME and MASK whose frames hold now presses its buttons.
        if (std::sscanf(at, "%lu:%lx:%lu", &frame, &mask, &length) >= 2 && g->index >= frame
            && g->index < frame + length) {
            *buttons = static_cast<std::uint16_t>(*buttons & ~mask);
        }

        // The next entry starts after the comma; none left ends the loop.
        at = std::strchr(at, ',');
        at = at ? at + 1 : nullptr;
    }
}

// Reads `port`'s pad into `buttons` and `analog` (right stick, then left), after the debug chords
// on the first player's pad, and marks its taps read. Returns the pad as the input has it.
const platform::Pad& read_pad(int port, std::uint16_t* buttons, std::uint8_t analog[4]) {
    // The debug chords are on the first player's pad.
    if (port == 0) {
        debug_overlay::camera_pad_chord();  // before the read: its toggle holds the chord back
        debug_overlay::menu_pad_chord();
    }

    const platform::Pad& p = g->input.pad(port);

    *buttons = p.buttons;
    analog[0] = p.right_x;
    analog[1] = p.right_y;
    analog[2] = p.left_x;
    analog[3] = p.left_y;
    g->input.taps_read(port);

    // The latency probe watches the first player's pad.
    if (port == 0) {
        input_latency::pad_read(*buttons, g->index);  // [debug tools] OPENRAC_INPUT_LATENCY
    }

    return p;
}

// The menus, the scene skip, the free camera and the debug tools, which take `port`'s pad after
// the scripts and the mods.
void after_scripts(int port, std::uint16_t* buttons, std::uint8_t analog[4]) {
    // Start skips an in-game scene the way the game itself skips it: a pressed Start also presses
    // what the game's own skip of the scene playing reads (rac1: in a cutscene the four shoulders,
    // since the game skips one on Start with L1, L2, R1 and R2 held, Start alone only once it is
    // beaten, ReRAC cutscenes_transitions.md, "skip"; in the ship's landing and take-off Cross).
    // Bits are active low: 0x8 Start, 0x4000 Cross, 0x0F00 L2 R2 L1 R1.
    // With a mod on the pad's reports, after the mods (skip_after_mods), so a Start a mod presses
    // (a key bound to it) skips as the pad's does.
    // The menus over the game take the pad the same way, after the mods: a key a mod presses (the
    // keyboard and mouse, a controller a mod reads itself) moves their cursor as the pad's does.
    // With a mod on the pad's reports, the mods' hook calls these instead.
    if (openrac_game_pad_report_hook == nullptr) {
        skip_after_mods(port, *buttons);
        menus_after_mods(port, *buttons);
    }

    // Keep the game at its own camera/player pose while the developer flies independently.
    // Nothing pressed (0xffff, active low) and both sticks at the centre, 128.
    if (debug_overlay::free_camera_enabled()) {
        *buttons = 0xffff;
        std::fill_n(analog, 4, std::uint8_t{128});
    }

    // The debug tools read the first player's pad.
    if (port == 0) {
        debug_overlay::pad(*buttons, analog);  // [debug tools]
    }
}

// Logs `port`'s pad when OPENRAC_TRACE_INPUT is on, at most once every 25 window frames a port.
void trace_input(int port, const std::uint16_t* buttons, const std::uint8_t analog[4]) {
    // OPENRAC_TRACE_INPUT logs each port's pad.
    if (env::flag(env::Var::TraceInput)) {
        static std::uint64_t last_frame[platform::kPadPorts]{};

        // At most once every 25 window frames a port, so the log stays readable.
        if (g->index >= last_frame[port] + 25) {
            last_frame[port] = g->index;
            log::info(
                "input frame {} port {}: buttons {:#x}, right {} {}, left {} {}",
                g->index,
                port,
                *buttons,
                analog[0],
                analog[1],
                analog[2],
                analog[3]
            );
        }
    }
}

}  // namespace

// The on-screen pad, kept inside the screen's safe area (a camera's notch at a phone's side).
void draw_touch_pad(int window_width, int window_height) {
    platform::TouchPad& touch = g->input.touch_pad();

    place_touch_safe_area(touch);
    // Mobile options are in a drawer (debug_overlay.h), opened with the pad's own button.
    touch.set_menu_button(debug_overlay::drawer_available());

    // The pad's menu button was pressed since the last frame.
    if (touch.take_menu_press()) {
        debug_overlay::toggle_drawer();
    }

    // The player's size, camera speed and layout (the drawer's Touch controls). The layout is the
    // pad's own while it is edited, and written to the settings when that ends.
    settings::Settings& set = settings::get();
    static std::string applied_layout;
    static bool was_editing = false;

    // What the game is doing picks the buttons (the Arc style), unless the player keeps the
    // DualShock's (touch_controls.h).
    touch_controls::update(touch, set.touch_style);
    // The size and camera speed settings are percents.
    touch.set_scale(static_cast<float>(set.touch_scale) / 100.0f);
    touch.set_look_speed(static_cast<float>(set.touch_camera) / 100.0f);
    follow_touch_layout(touch, set, applied_layout, was_editing);

    // A shown pad is drawn; a hidden one still learns the window's shape for when it shows.
    if (touch.visible()) {
        run_graphics([&] {
            renderer::ui::touch_overlay::draw(touch, window_width, window_height);
        });
    } else if (window_width > 0 && window_height > 0) {
        // A window with no size yet has no shape to give.
        touch.set_aspect(static_cast<float>(window_width) / static_cast<float>(window_height));
    }
}

void set_prompt_device(int device) {
    g_prompt_device = device;
}

void set_mouse_with_gamepad(bool on) {
    g_mouse_with_gamepad = on;
}

void set_gyro_options(const platform::GyroOptions& options) {
    // With no window open there is no input to change.
    if (g) {
        g->input.set_gyro_options(options);
    }
}

bool gyro_turn(float& yaw, float& pitch) {
    yaw = pitch = 0.0f;

    // No window, or no gyro read: no turn.
    if (!g || !g->input.gyro_available()) {
        return false;
    }

    yaw = g->input.gyro_yaw();
    pitch = g->input.gyro_pitch();

    return true;
}

void pending_gyro(float& yaw, float& pitch) {
    yaw = pitch = 0.0f;

    // With no window open there is no input to change.
    if (g) {
        g->input.pending_gyro(yaw, pitch);
    }
}

// The cursor as the mods ask for it, while nothing else has the mouse: captured only with the
// window focused, the overlay's windows, the menu and the debug menu shut, and the player on the
// keyboard and mouse (platform/active_device.h), or on a gamepad too while the mouse plays beside
// it (set_mouse_with_gamepad: a mouse, or a gyro a driver such as Steam Input turns into one).
void apply_mouse_capture() {
    // No window to capture the cursor in.
    if (!g || !g->window || g->window->sdl() == nullptr) {
        return;
    }

    SDL_Window* w = g->window->sdl();
    const SDL_WindowFlags flags = SDL_GetWindowFlags(w);

    // A hidden run (OPENRAC_HIDDEN, or a hidden window) never takes the desktop's mouse or cursor.
    const bool visible = !env::flag(env::Var::Hidden) && (flags & SDL_WINDOW_HIDDEN) == 0;
    const bool focused = visible && (flags & SDL_WINDOW_INPUT_FOCUS) != 0;
    const bool keyboard_mouse = g->input.active_device() == platform::ActiveDevice::KeyboardMouse;

    publish_button_device(keyboard_mouse);
    // On a gamepad too, where a mouse is connected; never on a phone or tablet, whose touch screen
    // SDL may report as a mouse.
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
    const bool mouse_beside_pad = false;
#else
    const bool mouse_beside_pad = g_mouse_with_gamepad && SDL_HasMouse();
#endif
    const bool capture =
        focused && !debug_menu::is_open()
        && (debug_overlay::camera_debug_capturing()
            || (g->capture_wanted && (keyboard_mouse || mouse_beside_pad)
                && !debug_overlay::free_camera_enabled() && !debug_overlay::wants_cursor()));

    // Only a change is sent to SDL.
    if (SDL_GetWindowRelativeMouseMode(w) != capture || SDL_GetWindowMouseGrab(w) != capture) {
        // Captured, the window keeps the cursor as well: no click lands on another window.
        SDL_SetWindowMouseGrab(w, capture);
        SDL_SetWindowRelativeMouseMode(w, capture);
        // The motion SDL reports as it warps or puts back the cursor is not the player's.
        g->input.device_switch().settle(SDL_GetTicksNS());
    }

    g->input.set_captured(capture);
    // The pointer where one of the overlay's windows uses it; over the game's own menus only for
    // a mod that points at them with the mouse (the keyboard and mouse), while the player is on
    // the mouse and has moved it in the last two seconds, as Dusklight does. Hidden otherwise. (A
    // captured mouse hides it anyway; let go, SDL shows it as set here.)
    constexpr std::uint64_t kCursorIdleNs = 2'000'000'000;
    const std::uint64_t moved = g->input.device_switch().last_motion();

    const bool pointer = debug_overlay::wants_cursor()
                         || (keyboard_mouse && g->keyboard_taken && !capture && moved != 0
                             && SDL_GetTicksNS() - moved < kCursorIdleNs);

    // Only a change is sent to SDL.
    if (visible && SDL_CursorVisible() != pointer) {
        pointer ? SDL_ShowCursor() : SDL_HideCursor();
    }
}

bool keyboard_mouse_in_use() {
    return g && g->input.active_device() == platform::ActiveDevice::KeyboardMouse;
}

void set_prompt_keys(const std::string* names, int count) {
    button_labels::KeyNames keys;

    // Every name given, up to the labels' cells; the rest stay empty, the game's own icons.
    for (int i = 0; names != nullptr && i < count && i < static_cast<int>(keys.size()); ++i) {
        keys[static_cast<std::size_t>(i)] = names[i];
    }

    button_labels::set_key_names(keys);
}

KeyboardMouseView keyboard_mouse() {
    // No window: no keyboard or mouse.
    if (!g) {
        return {};
    }

    KeyboardMouseView view{
        &g->input.keyboard_mouse(),
        debug_overlay::visible() || debug_menu::is_open() || debug_overlay::free_camera_enabled()
    };

    // The keyboard is player 2's (players.h): the port's own keyboard table presses its pad, and
    // a mod on pad 0 reads nothing held.
    if (g->input.keyboard_player() == 1) {
        static platform::KeyboardMouse none;

        none.tick = g->input.keyboard_mouse().tick;
        view.state = &none;
        return view;
    }

    // A window that is not open has no cursor.
    SDL_Window* w = g->window ? g->window->sdl() : nullptr;

    // No SDL window.
    if (w == nullptr) {
        return view;
    }

    point_at_picture(view, w);

    return view;
}

void take_keyboard() {
    // With no window open there is no input to change.
    if (g) {
        g->keyboard_taken = true;
        g->input.set_keyboard_table(false);
    }
}

void open_controls(const std::filesystem::path& dir, const std::string& game) {
    // No window: no input to bind.
    if (!g) {
        return;
    }

    // Mappings for controllers SDL does not know as gamepads (SDL's gamecontrollerdb.txt format):
    // with one, a controller is read by position as any other.
    std::error_code error;
    const std::filesystem::path mappings = dir / "gamecontrollerdb.txt";

    // The file is optional; an error reading whether it exists counts as no file.
    if (std::filesystem::exists(mappings, error)) {
        const int added = SDL_AddGamepadMappingsFromFile(mappings.string().c_str());

        // SDL returns -1 for a file it cannot read, else the mappings added.
        if (added < 0) {
            log::warn("controls: {} cannot be read: {}", mappings.string(), SDL_GetError());
        } else {
            log::info("controls: {} controller mapping(s) from {}", added, mappings.string());
        }
    }

    // Called by the store on the game's thread, when a controls file is read or changed.
    const auto apply = [](const controls::Store::PlayerBindings& bindings,
                          const platform::Players& players) {
        g->input.set_bindings(bindings);
        g->input.set_players(players);
    };
    g->controls.open(dir, game, apply);
    settings::Settings& set = settings::get();

    // Bindings of an older settings file move to the game's controls file once, if it is writable.
    if (!set.bindings.empty() && !g->controls.file(controls::Scope::Game).read_only()) {
        const int moved = g->controls.adopt(set.bindings);

        log::info(
            "controls: {} binding(s) of the settings file moved to {}",
            moved,
            g->controls.path(controls::Scope::Game).string()
        );
        set.bindings.clear();
        settings::save();
    }
}

controls::Store* controls_store() {
    // No window: no store.
    return g ? &g->controls : nullptr;
}

platform::Input* input() {
    // No window: no input.
    return g ? &g->input : nullptr;
}

void capture_mouse(bool capture) {
    // With no window open there is no input to change.
    if (g) {
        g->capture_wanted = capture;
    }
}

void menus_after_mods(int port, std::uint16_t& buttons) {
    // Only the first player's pad drives the menus.
    if (port == 0) {
        mod_menu::filter_pad(buttons);  // a mod's menu page has the pad while it is open
        mod_ui::filter_pad(buttons);    // and a mod's page of the game's widgets while shown
        debug_menu::filter_pad(buttons, openrac_game_loaded_overlay());
    }
}

void trace_after_mods(int port, const std::uint8_t* report, int size) {
    static const bool on = env::flag(env::Var::TraceInput);

    // Only with OPENRAC_TRACE_INPUT, and a report with its buttons and sticks.
    if (!on || g == nullptr || port < 0 || port >= platform::kPadPorts || size < 6) {
        return;
    }

    // The last report logged, and when, for each port.
    struct Last {
        std::array<std::uint8_t, 6> report{0xff, 0xff, 0x80, 0x80, 0x80, 0x80};
        std::uint64_t frame = 0;
    };

    static Last last[platform::kPadPorts];
    Last& l = last[port];

    // Logged when the buttons change, when a stick does (at most every 5 frames, a mouse's look
    // moves it every frame) and every 25 frames, so that a quiet report is still there to read.
    const bool buttons = report[0] != l.report[0] || report[1] != l.report[1];
    const bool sticks = !std::equal(report + 2, report + 6, l.report.begin() + 2);

    // Nothing changed, or only a stick within 5 frames of the last line, and the 25-frame heartbeat
    // is not due: no line.
    if (!buttons && !(sticks && g->index >= l.frame + 5) && g->index < l.frame + 25) {
        return;
    }

    std::copy(report, report + 6, l.report.begin());
    l.frame = g->index;
    log::info(
        "input frame {} port {} after mods: buttons {:#x}, right {} {}, left {} {}",
        g->index,
        port,
        static_cast<std::uint16_t>(report[0] | (report[1] << 8)),
        report[2],
        report[3],
        report[4],
        report[5]
    );
}

void skip_after_mods(int port, std::uint16_t& buttons) {
    // A mod's skip (openrac_api.play_skip: a party's scenes ending together) presses as a map's
    // own skip does.
    // OPENRAC_SKIP_SCENES presses it too.
    static const bool skip_scenes = env::flag(env::Var::SkipScenes);
    const bool asked = port == 0 && (mods::play_skipping() || skip_scenes);

    // A skip asked for, or the meat proxy review flying past a flight, calls the game's own skip.
    if (openrac_game_skip != nullptr
        && (asked || (port == 0 && debug_overlay::meat_proxy_review_skips_flight()))) {
        openrac_game_skip();
    }

    // Asked for, the map's own skip, or the review skipping a landing: every other window frame
    // (the frame's bit 0) presses the game's skip buttons, so each press is fresh.
    if (port == 0 && g
        && (asked || (openrac_game_map != nullptr && openrac_game_map->skip_cutscenes)
            || debug_overlay::meat_proxy_review_skips_landing())
        && openrac_game_skip_buttons != nullptr && (g->index & 1) != 0) {
        const int skip = openrac_game_skip_buttons();

        // The game names its skip buttons only while something can be skipped.
        if (skip != 0) {
            // Use the game's scene teardown. Pulse rather than hold: a scene can ignore presses
            // during its first ticks, then needs a fresh Start (or Cross for a ship scene).
            buttons = static_cast<std::uint16_t>(buttons & ~((skip & 0xFFFF) | 0x8));
        }
    }

    // The skip setting with Start held (0x8, active low): the game's skip buttons, and its skip.
    if (port == 0 && settings::get().skip_cutscenes && (buttons & 0x8) == 0) {
        // A game that names skip buttons gets them pressed too.
        if (openrac_game_skip_buttons != nullptr) {
            buttons = static_cast<std::uint16_t>(buttons & ~(openrac_game_skip_buttons() & 0xFFFF));
        }

        // A game with its own skip is told to skip.
        if (openrac_game_skip != nullptr) {
            openrac_game_skip();
        }
    }
}

void set_motors(int port, bool small, std::uint8_t large) {
    // With no window open there is no input to change.
    if (g) {
        g->input.set_motors(port, {small, large});
    }
}

void set_typing(bool on) {
    // With no window open there is no keyboard to type with.
    if (g) {
        g->input.set_typing(on);
    }
}

int take_typed(std::uint32_t* codes, int max) {
    // With no window open nothing was typed.
    return g ? g->input.take_typed(codes, max) : 0;
}

void set_mod_motors(const void* owner, int port, bool small_motor, std::uint8_t large_motor) {
    // With no window open there is no input to change.
    if (g) {
        g->input.set_extra_motors(owner, port, {small_motor, large_motor});
    }
}

void drop_mod_motors(const void* owner) {
    // With no window open there is no input to change.
    if (g) {
        g->input.drop_extra_motors(owner);
    }
}

void refresh_pads() {
    // Only with "responsive controls" on: the pads are read again right before the tick.
    if (g && g->window && settings::get().responsive_controls) {
        g->input.refresh_pads();
        input_latency::sampled(g->input.pad(0).buttons);  // [debug tools] OPENRAC_INPUT_LATENCY
    }
}

bool pad(int port, std::uint16_t* buttons, std::uint8_t analog[4]) {
    // No window, or a port the input does not have.
    if (!g || port < 0 || port >= platform::kPadPorts) {
        return false;
    }

    const platform::Pad& p = read_pad(port, buttons, analog);

    // OPENRAC_PRESS=FRAME:MASK:FRAMES[:LX:LY[:RX:RY]],... holds buttons (mask bits as the pad reports
    // them, 0x4000 cross, 0x8 start) and optionally the left and right sticks (0-255, 128 centred; 0
    // is left or up) for scripted checks. FRAME counts the window's frames (world, 2D and movie frames).
    // cFRAME counts from control instead (Route: the same moment in every version); kPERIOD holds the
    // buttons the first FRAMES of every PERIOD frames while what plays can be skipped and control has
    // not come yet (Start through scenes and the flight), counted on window frames; sPERIOD does the
    // same counted from the frame what plays became skippable, which is the same tick of the scene in
    // every version (k's window frames fall at other ticks of it in PAL and US); SPERIOD as s, before
    // and after control (the scenes and flights a route starts once the player has control).
    static const std::optional<std::string> press = env_string(env::Var::Press);

    // The first player's pad, when OPENRAC_PRESS is set.
    if (port == 0 && press) {
        // One entry per pass, separated by commas; the loop ends after the last.
        for (const char* at = press->c_str(); at && *at;) {
            press_entry(at, buttons, analog);

            // The next entry starts after the comma; none left ends the loop.
            at = std::strchr(at, ',');
            at = at ? at + 1 : nullptr;
        }

        // The late camera latch turns a scripted run's frames by the scripted stick, as the
        // player's by the pad's.
        latch_scripted_stick(analog[0]);
    }

    // OPENRAC_PRESS2=FRAME:MASK:FRAMES,...: port 1's buttons by script (a second local player),
    // counted on the window's frames as OPENRAC_PRESS's plain windows are.
    static const std::optional<std::string> press2 = env_string(env::Var::Press2);

    // The second player's pad, when OPENRAC_PRESS2 is set.
    if (port == 1 && press2) {
        press_second_player(*press2, buttons);
    }

    // The scripts and the control protocol drive the first player's pad.
    if (port == 0) {
        // [debug tools] OPENRAC_RECORD, _REPLAY and _WALK. With a mod on the pad's reports (the
        // keyboard and mouse) they come after the mods instead (scripted_pad_after_mods): a
        // recording is then the pad the game reads, mouse-driven stick and mod-pressed buttons
        // included, and a replay is not changed by the mod's live keys and mouse.
        if (openrac_game_pad_report_hook == nullptr) {
            scripted_pad(*buttons, analog);
        }

        program::control::pad(*buttons, analog);  // --control's step and wait
    }

    // The camera speed is the first player's.
    if (port == 0) {
        // Scripted and replayed sticks turn at normal speed.
        openrac_game_camera_speed = analog[0] == p.right_x ? p.camera_speed : 1.0f;
    }

    after_scripts(port, buttons, analog);
    trace_input(port, buttons, analog);

    return true;
}

}  // namespace openrac::frontend
