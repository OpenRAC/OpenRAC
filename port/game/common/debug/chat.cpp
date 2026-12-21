// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The window owns input. The loaded game's HUD draws the draft, commands and
// history, and publishes the resulting hit areas for touch and mouse.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <imgui.h>
#include <numbers>
#include <string>
#include <string_view>

#include <SDL3/SDL.h>

#include "debug/menu_ui.h"
#ifdef OPENRAC_VOICE
#include "debug/voice.h"
#endif
#include "frontend.h"
#include "frontend/active_input.h"
#include "frontend/geometry.h"
#include "frontend/shortcuts.h"
#include "frontend/state.h"
#include "mpui/edit.h"
#include "mpui/pointer.h"
#include "openrac/game_host.h"
#include "openrac/mp_ui.h"
#include "openrac/openrac_mod.h"
#include "platform/input.h"
#include "settings.h"

namespace openrac::frontend::debug_overlay {
namespace {

struct Press {
    mpui_point start{};
    SDL_FingerID finger = 0;
    int action = -1;
    std::int32_t player = 0;
    std::uint64_t account = 0;
    float last_y = 0;
    bool active = false, touch = false, selecting = false, dragged = false, board = false;
};

struct Source {
    Press press;
    SDL_JoystickID controller = 0;
    SDL_GamepadButton held = SDL_GAMEPAD_BUTTON_INVALID;
    SDL_WindowID keyboard = 0;
    bool touch = false;
    bool players_only = false;
    SDL_Scancode ending = SDL_SCANCODE_UNKNOWN;
    SDL_GamepadButton closing = SDL_GAMEPAD_BUTTON_INVALID;
};

Source& source(int local) {
    static std::array<Source, 2> sources;
    return sources[static_cast<std::size_t>(local)];
}

openrac_chat_editor& editor(int local) {
    return openrac_online.hud.editor[local];
}

int keyboard_player() {
    const platform::Input* input = frontend::input();
    return openrac_online.hud.views == 2 && input && input->keyboard_player() == 1 ? 1 : 0;
}

int pad_player(SDL_JoystickID id) {
    platform::Input* input = frontend::input();
    SDL_Gamepad* pad = SDL_GetGamepadFromID(id);
    if (!pad || !input) {
        return -1;
    }
    if (pad == input->gamepad(0)) {
        return 0;
    }
    return pad == input->gamepad(1) && (openrac_online.staging || openrac_online.hud.views == 2)
               ? 1
               : -1;
}

int option(const char* name, int value, int low, int high) {
    return std::clamp(settings::game_option(name, value), low, high);
}

bool chat_enabled() {
    return option("game_chat", 1, 0, 1)
           && (openrac_online.extended || !option("game_quick_only", 0, 0, 1));
}

bool enabled() {
    return openrac_online.active && (openrac_online.match || openrac_online.staging) && !s.menu_open
           && !s.visible && !s.touch_editing && !s.photo.on
           && (chat_enabled() || (openrac_online.match && openrac_online.count));
}

bool quick_only() {
    return option("game_quick_only", 0, 0, 1) != 0;
}

constexpr std::array directions = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
constexpr std::array quick_keys =
    {"game_quick_n",
     "game_quick_ne",
     "game_quick_e",
     "game_quick_se",
     "game_quick_s",
     "game_quick_sw",
     "game_quick_w",
     "game_quick_nw"};

// The eight wire IDs keep their meaning in every language. A change swaps
// two positions so every command is still reachable on the next machine.
std::array<int, 8> quick_order() {
    constexpr std::array initial = {0, 1, 2, 3, 4, 5, 6, 7};
    auto order = initial;
    std::array<bool, 8> seen{};
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = option(quick_keys[i], order[i], 0, 7);
        const auto id = static_cast<std::size_t>(order[i]);
        if (seen[id]) {
            return initial;
        }
        seen[id] = true;
    }
    return order;
}

void stop_keyboard(int local) {
    auto& id = source(local).keyboard;
    if (id) {
        if (SDL_Window* window = SDL_GetWindowFromID(id)) {
            SDL_StopTextInput(window);
        }
        id = 0;
    }
}

void cancel(int local) {
    stop_keyboard(local);
    source(local) = {};
    editor(local) = {};
}

void start_keyboard(int local) {
    // Touch uses the disc keys. Starting SDL text input here would put a
    // second software keyboard on top of them on phones and tablets.
    if (source(local).touch) {
        return;
    }
    auto* window = SDL_GetKeyboardFocus();
    if (!window && drawer_possible()) {
        window = s.window;
    }
    if (window && !SDL_TextInputActive(window) && SDL_StartTextInput(window)) {
        source(local).keyboard = SDL_GetWindowID(window);
    }
}

void roster_cursor(openrac_chat_editor& c, int step);

enum class ChatEntry {
    Text,
    Team,
    Quick,
    Touch,
    Players
};

void compose(ChatEntry entry, int local = 0, SDL_JoystickID pad = 0) {
    const bool quick = entry == ChatEntry::Quick;
    const auto order = quick_order();
    if (openrac_online.staging) {
        auto& request = openrac_online.room_chat;
        request.quick = openrac_online.extended && (quick || quick_only());
        std::ranges::copy(order, request.order);
        request.pending = request.quick || !quick_only();
        return;
    }
    const bool players_only = entry == ChatEntry::Players || !chat_enabled();
    if (players_only && !openrac_online.count) {
        return;
    }
    cancel(local);
    auto& c = editor(local);
    openrac_online.ping.selection[local] = 0;
    openrac_online.ping.release[local] = 0;
    c.open = true;
    auto& device = source(local);
    device.controller = pad;
    device.touch = entry == ChatEntry::Touch;
    device.players_only = players_only;
    if (players_only) {
        c.player = openrac_online.members[0].session;
        c.account = openrac_online.members[0].account;
        roster_cursor(c, 0);
        return;
    }
    c.team = entry == ChatEntry::Team;
    c.quick = openrac_online.extended && (quick || quick_only());
    c.wheel = c.quick && pad;
    c.choice = c.wheel ? -1 : 0;
    std::ranges::copy(order, c.order);
    if (!pad && !c.quick) {
        start_keyboard(local);
    }
}

void submit(int local, int quick = -1) {
    auto& c = editor(local);
    if (enabled() && chat_enabled() && openrac_online.match
        && openrac_online.send(c.team, quick, c.text)) {
        cancel(local);
    } else {
        c.rejected = true;
        c.wheel = false;
    }
}

mpui_edit draft(openrac_chat_editor& c) {
    return {c.text, static_cast<int>(sizeof c.text - 1), &c.caret, &c.anchor, 0};
}

void erase_last(openrac_chat_editor& c) {
    mpui_edit_key(draft(c), MPUI_BACKSPACE, 0);
    c.rejected = false;
}

void append(openrac_chat_editor& c, const char* text) {
    c.rejected = quick_only() || !mpui_insert_utf8(draft(c), text);
}

const openrac_chat_member* shown_player(const openrac_chat_editor& c) {
    for (int i = 0; i < openrac_online.count; ++i) {
        const auto& member = openrac_online.members[i];
        if (member.session == c.player && member.account == c.account) {
            return &member;
        }
    }
    return nullptr;
}

// The Players panel's cursor, moved `step` entries past the greyed ones as the
// pause menu's is (func_L39_005E4150). Zero keeps it, or finds the next usable one.
void roster_cursor(openrac_chat_editor& c, int step) {
    const auto* player = shown_player(c);
    const int dir = step < 0 ? -1 : 1;
    int row = std::clamp(c.choice, 0, OPENRAC_ROSTER_ROWS - 1);
    if (step) {
        row = (row + dir + OPENRAC_ROSTER_ROWS) % OPENRAC_ROSTER_ROWS;
    }
    for (int i = 0; i < OPENRAC_ROSTER_ROWS && !openrac_roster_row(player, row); ++i) {
        row = (row + dir + OPENRAC_ROSTER_ROWS) % OPENRAC_ROSTER_ROWS;
    }
    c.choice = row;
}

void step_player(openrac_chat_editor& c, int step) {
    const int n = openrac_online.count;
    for (int i = 0; i < n; ++i) {
        const auto& member = openrac_online.members[i];
        if (!c.player || (c.player == member.session && c.account == member.account)) {
            const auto& next = openrac_online.members[(i + n + step) % n];
            c.player = next.session;
            c.account = next.account;
            roster_cursor(c, 0);
            return;
        }
    }
    if (n) {
        // The displayed player left. Only an explicit step selects a replacement.
        c.player = openrac_online.members[0].session;
        c.account = openrac_online.members[0].account;
        roster_cursor(c, 0);
    }
}

void select(int local, int action) {
    auto& c = editor(local);
    auto& hud = openrac_online.hud;
    if (action == OPENRAC_CHAT_PLAYERS || (c.player && action == OPENRAC_CHAT_CANCEL)) {
        if (source(local).players_only) {
            cancel(local);
        } else if (c.player) {
            c.player = 0;
            if (!source(local).controller && !c.quick) {
                start_keyboard(local);
            }
        } else if (openrac_online.count) {
            stop_keyboard(local);
            c.wheel = false;
            c.choice = 0;
            step_player(c, 0);
        }
    } else if (c.player) {
        if (action == OPENRAC_CHAT_OLDER || action == OPENRAC_CHAT_NEWER) {
            step_player(c, action == OPENRAC_CHAT_OLDER ? -1 : 1);
            c.sound = 3;
            return;
        }
        for (int i = 0; i < openrac_online.count; ++i) {
            const auto& player = openrac_online.members[i];
            if (player.session == c.player && c.account == player.account
                && player.session != openrac_online.session) {
                if (action == OPENRAC_CHAT_MUTE && openrac_online.mute) {
                    openrac_online.mute(player.session);
                } else if (action == OPENRAC_CHAT_MUTE_VOICE && player.voice == 2
                           && openrac_online.voice_mute) {
                    openrac_online.voice_mute(&player, 1);
                }
                break;
            }
        }
    } else if (action == OPENRAC_CHAT_CANCEL) {
        cancel(local);
    } else if (action == OPENRAC_CHAT_CHANNEL && openrac_online.extended) {
        c.team = !c.team;
        c.rejected = false;
    } else if (action == OPENRAC_CHAT_SWITCH && openrac_online.extended && !quick_only()) {
        c.quick = !c.quick;
        c.choice = 0;
        c.rejected = false;
        if (c.quick) {
            stop_keyboard(local);
        } else if (!source(local).controller) {
            start_keyboard(local);
        }
    } else if (action == OPENRAC_CHAT_OLDER || action == OPENRAC_CHAT_NEWER) {
        c.offset = std::clamp(c.offset + (action == OPENRAC_CHAT_OLDER ? 1 : -1), 0, 63);
    } else if (c.quick) {
        if (action >= 0 && action < 8) {
            submit(local, c.order[action]);
        }
    } else if (action >= 0 && action < 45) {
        append(c, hud.keys[c.page][action]);
        c.page = c.caps;
    } else if (action == OPENRAC_CHAT_SHIFT) {
        c.page = (c.page + 1) % std::max(2, hud.pages);
    } else if (action == OPENRAC_CHAT_CAPS) {
        c.caps = !c.caps;
        c.page = c.caps;
    } else if (action == OPENRAC_CHAT_SPACE) {
        append(c, " ");
    } else if (action == OPENRAC_CHAT_DONE) {
        submit(local);
    } else if (action == OPENRAC_CHAT_DELETE) {
        erase_last(c);
    }
}

// Cross or Enter on the Players panel: the entry under the cursor, with the
// pause menu's choice sound. A greyed entry does nothing, as in the pause menu.
void roster_choose(int local) {
    auto& c = editor(local);
    const int row = c.choice;
    if (!openrac_roster_row(shown_player(c), row)) {
        return;
    }
    select(
        local,
        row == OPENRAC_ROSTER_MUTE         ? OPENRAC_CHAT_MUTE
        : row == OPENRAC_ROSTER_MUTE_VOICE ? OPENRAC_CHAT_MUTE_VOICE
                                           : OPENRAC_CHAT_CANCEL
    );
    c.sound = 4;  // Kept when CANCEL closed the editor: the map plays it next picture.
}

void move_cursor(openrac_chat_editor& c, int dx, int dy) {
    if (c.player) {
        // Up and down move between the entries, left and right between players.
        if (dx) {
            step_player(c, dx);
        } else {
            roster_cursor(c, dy);
        }
        c.sound = 3;
        return;
    }
    if (c.quick) {
        c.choice = (std::max(0, c.choice) + dx + 2 * dy + 8) % 8;
        return;
    }
    constexpr int first[] = {0, 12, 24, 35, 45, 51};
    int row = 0;
    while (row < 4 && c.choice >= first[row + 1]) {
        ++row;
    }
    const int column = c.choice - first[row];
    const int width = first[row + 1] - first[row];
    const int next = (row + dy + 5) % 5;
    const int cols = first[next + 1] - first[next];
    c.choice = first[next] + (column * cols / width + dx + cols) % cols;
}

int pad_type(SDL_JoystickID id) {
    switch (SDL_GetGamepadTypeForID(id)) {
        case SDL_GAMEPAD_TYPE_XBOX360:
        case SDL_GAMEPAD_TYPE_XBOXONE:
            return 0;
        case SDL_GAMEPAD_TYPE_PS3:
        case SDL_GAMEPAD_TYPE_PS4:
        case SDL_GAMEPAD_TYPE_PS5:
            return 1;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
            return 2;
        default:
            return 3;
    }
}

// The active-device switch handles mouse motion, including the settling
// period after a cursor warp. Retain the exact pad family and distinguish
// the virtual touch pad from a physical controller.
void observe_device(const SDL_Event& event) {
    if (event.type == SDL_EVENT_FINGER_DOWN) {
        openrac_online.input = 5;
    } else if ((event.type == SDL_EVENT_KEY_DOWN && event.key.which != 0)
               || (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN
                   && event.button.which != SDL_TOUCH_MOUSEID)
               || (event.type == SDL_EVENT_MOUSE_MOTION && event.motion.which != SDL_TOUCH_MOUSEID
                   && frontend::keyboard_mouse_in_use())) {
        openrac_online.input = 4;
    } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        openrac_online.input = pad_type(event.gbutton.which);
    } else if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && std::abs(event.gaxis.value) > 16'000
               && openrac_online.input >= 4) {
        openrac_online.input = pad_type(event.gaxis.which);
    }
}

// Start+Select opens the menu, L3+R3 is the developer camera, and the face buttons
// all play. The default chord leaves Select and the d-pad usable separately.
bool quick_button(const SDL_GamepadButtonEvent& button) {
    constexpr std::array buttons =
        {SDL_GAMEPAD_BUTTON_DPAD_UP,
         SDL_GAMEPAD_BUTTON_MISC1,
         SDL_GAMEPAD_BUTTON_TOUCHPAD,
         SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1};
    const int binding = option("game_chat_pad", 0, 0, 3);
    SDL_Gamepad* pad = SDL_GetGamepadFromID(button.which);
    return pad && button.button == buttons[static_cast<std::size_t>(binding)]
           && (binding || SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK));
}

int direction(SDL_JoystickID controller) {
    SDL_Gamepad* pad = SDL_GetGamepadFromID(controller);
    if (!pad) {
        return -1;
    }
    const float x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
    const float y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY);
    if (x * x + y * y < 14000.0f * 14000.0f) {
        return -1;
    }
    const float sector = std::atan2(x, -y) * 4.0f / std::numbers::pi_v<float>;
    return (static_cast<int>(std::round(sector)) + 8) % 8;
}

// The map clears selection on a seat, generation or program change. A release
// from the previous match then has no owner and cannot select a new target.
struct PingHold {
    SDL_Scancode key = SDL_SCANCODE_UNKNOWN;
    SDL_JoystickID pad = 0;
    SDL_GamepadButton button = SDL_GAMEPAD_BUTTON_INVALID;
    SDL_FingerID finger = 0;
    float x = 0, y = 0;
    bool touch = false;
};

bool ping_enabled() {
    return openrac_online.ping.players && !s.menu_open && !s.photo.on && SDL_GetKeyboardFocus();
}

void ping_cancel() {
    auto& ping = openrac_online.ping;
    ping.selection[0] = ping.selection[1] = 0;
    ping.release[0] = ping.release[1] = 0;
    ping.touch = 0;
}

void ping_direction(int& selection, float x, float y, float threshold) {
    if (x * x + y * y > threshold * threshold) {
        selection = std::abs(x) > std::abs(y) ? (x > 0 ? 2 : 4) : (y > 0 ? 3 : 1);
    }
}

// Touch controls belong to player one. Match the game's 4:3 UI within the
// window's letterbox, including the top half of a two-player match.
bool ping_button(const SDL_TouchFingerEvent& finger) {
    int w = 0, h = 0;
    if (!s.window || !SDL_GetWindowSizeInPixels(s.window, &w, &h) || w <= 0 || h <= 0) {
        return false;
    }
    const Box box = frame_box(w, h, picture_aspect(w, h));
    const float height = static_cast<float>(box.height);
    const float width = std::min(static_cast<float>(box.width), height * kTvAspect);
    const float x = 0.5f * static_cast<float>(w) - 0.18f * width;
    const float y =
        static_cast<float>(box.y) + height * (openrac_online.ping.players == 3 ? 0.045f : 0.09f);
    return std::abs(finger.x * static_cast<float>(w) - x) < height * 0.06f
           && std::abs(finger.y * static_cast<float>(h) - y) < height * 0.06f;
}

// Tap for Go. Keep the last direction even if the stick returns to centre
// before release. Neither the input pump nor the menu calls game collision.
bool ping_event(const SDL_Event& e) {
    static std::array<PingHold, 2> holds;
    auto& ping = openrac_online.ping;
    if (!ping_enabled() || e.type == SDL_EVENT_WINDOW_FOCUS_LOST
        || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
        ping_cancel();
        return false;
    }
    for (int i = 0; i < 2; ++i) {
        int& choice = ping.selection[i];
        if (!choice) {
            continue;
        }
        auto& hold = holds[static_cast<std::size_t>(i)];
        if (hold.pad && e.type == SDL_EVENT_GAMEPAD_REMOVED && hold.pad == e.gdevice.which) {
            choice = 0;
            return false;
        }
        if (hold.key != SDL_SCANCODE_UNKNOWN && e.type == SDL_EVENT_KEY_DOWN) {
            switch (e.key.key) {
                case SDLK_UP:
                    choice = 1;
                    break;
                case SDLK_RIGHT:
                    choice = 2;
                    break;
                case SDLK_DOWN:
                    choice = 3;
                    break;
                case SDLK_LEFT:
                    choice = 4;
                    break;
                case SDLK_ESCAPE:
                    choice = 0;
                    break;
                default:
                    return e.key.scancode == hold.key;
            }
            return true;
        }
        if (hold.pad && e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && hold.pad == e.gaxis.which
            && (e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHTX
                || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHTY)) {
            if (SDL_Gamepad* pad = SDL_GetGamepadFromID(hold.pad)) {
                ping_direction(
                    choice,
                    SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX),
                    SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY),
                    14'000
                );
            }
            return true;
        }
        if (hold.touch
            && (e.type == SDL_EVENT_FINGER_MOTION || e.type == SDL_EVENT_FINGER_UP
                || e.type == SDL_EVENT_FINGER_CANCELED)
            && e.tfinger.fingerID == hold.finger) {
            if (e.type == SDL_EVENT_FINGER_CANCELED) {
                choice = 0;
                return true;
            }
            ping_direction(choice, e.tfinger.x - hold.x, e.tfinger.y - hold.y, 0.04f);
            if (e.type == SDL_EVENT_FINGER_MOTION) {
                return true;
            }
        } else if (!(hold.key != SDL_SCANCODE_UNKNOWN && e.type == SDL_EVENT_KEY_UP
                     && e.key.scancode == hold.key)
                   && !(
                       hold.pad && e.type == SDL_EVENT_GAMEPAD_BUTTON_UP
                       && e.gbutton.which == hold.pad && e.gbutton.button == hold.button
                   )) {
            continue;
        }
        ping.release[i] = choice;
        choice = 0;
        return true;
    }

    platform::Input* input = frontend::input();
    int local = 0;
    PingHold start;
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat
        && shortcuts::hit(shortcuts::Id::TeamPing, e.key)) {
        local = input && input->keyboard_player() == 1 ? 1 : 0;
        start.key = e.key.scancode;
    } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && input) {
        constexpr std::array bindings =
            {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
             SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2,
             SDL_GAMEPAD_BUTTON_LEFT_PADDLE2,
             SDL_GAMEPAD_BUTTON_MISC3};
        const auto index = static_cast<std::size_t>(option("game_ping_pad", 0, 0, 3));
        SDL_Gamepad* pad = SDL_GetGamepadFromID(e.gbutton.which);
        if (!pad || e.gbutton.button != bindings[index]
            || (!index && !SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK))) {
            return false;
        }
        local = input->gamepad(0) == pad ? 0 : 1;
        if (input->gamepad(local) != pad) {
            return false;
        }
        start.pad = e.gbutton.which;
        start.button = bindings[index];
    } else if (e.type == SDL_EVENT_FINGER_DOWN && ping.touch
               && e.tfinger.touchID != SDL_MOUSE_TOUCHID && ping_button(e.tfinger)) {
        start.finger = e.tfinger.fingerID;
        start.x = e.tfinger.x;
        start.y = e.tfinger.y;
        start.touch = true;
    } else {
        return false;
    }
    if (chat_captures(local) || !(ping.players & (1u << local)) || ping.selection[local]) {
        return false;
    }
    holds[static_cast<std::size_t>(local)] = start;
    ping.selection[local] = 1;
    return true;
}

// Convert both SDL coordinate systems to the 4:3 picture, independent of
// letterboxing and drawable pixel density.
// SDL delivers finger positions as window fractions and mouse positions
// in window points. Both hit the exact area the map published this frame.
mpui_point picture(float x, float y, bool mouse = false) {
    int w = 0, h = 0;
    if (!s.window) {
        return {-1, -1};
    }
    if (mouse) {
        if (!SDL_GetWindowSize(s.window, &w, &h) || w <= 0 || h <= 0) {
            return {-1, -1};
        }
        x /= static_cast<float>(w);
        y /= static_cast<float>(h);
    }
    if (!SDL_GetWindowSizeInPixels(s.window, &w, &h) || w <= 0 || h <= 0) {
        return {-1, -1};
    }
    const Box box = frame_box(w, h, picture_aspect(w, h));
    return mpui_picture(x, y, w, h, box.x, box.y, box.width, box.height);
}

// The mod snapshot hides player two's keyboard from player one. A shared
// menu still owns the window, including touch focus. Read the current poll
// on demand, since presentation can occur less often than game updates.
const openrac_input* shared_menu_input() {
    const auto* device = frontend::input();
    if (!device || device->keyboard_player() != 1 || !s.window || openrac_online.match) {
        return nullptr;
    }
    const auto& raw = device->keyboard_mouse();
    static openrac_input result{};
    result.size = sizeof result;
    result.tick = raw.tick;
    static_assert(sizeof result.keys == platform::kKeyCount);
    std::memcpy(result.keys, raw.keys.data(), sizeof result.keys);
    result.mouse_held = raw.mouse_held;
    result.mouse_pressed = raw.mouse_pressed;
    result.mouse_dx = raw.mouse_dx;
    result.mouse_dy = raw.mouse_dy;
    result.wheel_x = raw.wheel_x;
    result.wheel_y = raw.wheel_y;
    result.focused = raw.focused;
    result.captured = raw.captured;
    result.overlay = keyboard_mouse().overlay;
    float x = 0, y = 0;
    SDL_GetMouseState(&x, &y);
    const auto p = picture(x, y, true);
    result.pointer_x = p.x;
    result.pointer_y = p.y;
    result.pointer_inside = device->active_device() == platform::ActiveDevice::KeyboardMouse
                            && SDL_GetMouseFocus() == s.window && p.x >= 0 && p.x <= 1 && p.y >= 0
                            && p.y <= 1;
    return &result;
}

int action_at(int local, mpui_point p) {
    for (int i = 0; i < OPENRAC_CHAT_ACTIONS; ++i) {
        const auto& hit = openrac_online.hud.hit[local][i];
        if (std::abs(p.x - hit.x) < hit.half_w && std::abs(p.y - hit.y) < hit.half_h) {
            return i;
        }
    }
    return -1;
}

bool paste_key(const SDL_KeyboardEvent& key) {
    return ((key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) && key.key == SDLK_V)
           || ((key.mod & SDL_KMOD_SHIFT) && key.key == SDLK_INSERT);
}

// Only a local, active editor can ask for the clipboard. Never send a
// shortcut or its synthetic mouse counterpart to a second input device.
bool menu_event(const SDL_Event& e) {
    if (s.menu_open || s.visible || s.touch_editing || s.photo.on || openrac_online.match
        || e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
        openrac_mp_ui_blur();
        return false;
    }
    const int overlay = openrac_game_loaded_overlay();
    if (e.type == SDL_EVENT_KEY_DOWN && paste_key(e.key) && openrac_mp_ui_editing(overlay)) {
        if (!e.key.repeat) {
            char* text = SDL_GetClipboardText();
            openrac_mp_ui_paste(overlay, text);
            SDL_free(text);
        }
        return true;
    }
    int phase;
    switch (e.type) {
        case SDL_EVENT_FINGER_DOWN:
            phase = OPENRAC_MP_UI_DOWN_TOUCH;
            break;
        case SDL_EVENT_FINGER_MOTION:
            phase = OPENRAC_MP_UI_MOVE_TOUCH;
            break;
        case SDL_EVENT_FINGER_UP:
            phase = OPENRAC_MP_UI_UP_TOUCH;
            break;
        case SDL_EVENT_FINGER_CANCELED:
            phase = OPENRAC_MP_UI_CANCEL_TOUCH;
            break;
        default:
            return false;
    }
    const auto& finger = e.tfinger;
    if (finger.touchID == SDL_MOUSE_TOUCHID) {
        return false;
    }
    const auto p = picture(finger.x, finger.y);
    return openrac_mp_ui_touch(overlay, finger.fingerID, phase, p.x, p.y);
}

void place_caret(openrac_chat_editor& c, float x, bool extend) {
    int at = 0;
    while (c.text[at]) {
        const int next = mpui_next(c.text, at, 0);
        if (x < (c.edit_x[at] + c.edit_x[next]) * 0.5f) {
            break;
        }
        at = next;
    }
    mpui_move(draft(c), at, extend);
}

// The board is drawn by the game, independently of overlay presentation.
// Only a page actually displayed for this input poll can take a click.
bool paged_board() {
    const auto& hud = openrac_online.hud;
    if (hud.score_pages <= 1 || !hud.visible || chat_captures()) {
        return false;
    }
    const auto* device = frontend::input();
    return device && device->keyboard_mouse().focused
           && hud.score_tick == device->keyboard_mouse().tick;
}

// A drag stays in the view where it began, even across the split. A tap
// activates only if the same command is still under the finger at release.
bool hud_pointer(const SDL_Event& e) {
    const int views = std::clamp(openrac_online.hud.views, 0, 2);
    mpui_point p;
    bool down = false, up = false, touch = false, cancel_press = false;
    float wheel = 0;
    switch (e.type) {
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            if (e.tfinger.touchID == SDL_MOUSE_TOUCHID) {
                return false;
            }
            touch = true;
            down = e.type == SDL_EVENT_FINGER_DOWN;
            up = e.type == SDL_EVENT_FINGER_UP;
            cancel_press = e.type == SDL_EVENT_FINGER_CANCELED;
            p = picture(e.tfinger.x, e.tfinger.y);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.which == SDL_TOUCH_MOUSEID) {
                return false;
            }
            down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            up = !down;
            p = picture(e.button.x, e.button.y, true);
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (e.motion.which == SDL_TOUCH_MOUSEID) {
                return false;
            }
            p = picture(e.motion.x, e.motion.y, true);
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            wheel = e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.y : e.wheel.y;
            p = picture(e.wheel.mouse_x, e.wheel.mouse_y, true);
            break;
        default:
            return false;
    }
    for (int local = 0; local < views; ++local) {
        auto& hold = source(local).press;
        auto& c = editor(local);
        const bool owner =
            hold.active && hold.touch == touch && (!touch || hold.finger == e.tfinger.fingerID);
        if (!owner || down || wheel != 0 || (!touch && up && e.button.button != SDL_BUTTON_LEFT)) {
            continue;
        }
        if (cancel_press) {
            hold = {};
            return true;
        }
        const float dx = p.x - hold.start.x, dy = p.y - hold.start.y;
        hold.dragged |= std::abs(dx) > 0.016f || std::abs(dy) > 0.016f;
        if (hold.board) {
            if (up) {
                if (paged_board() && !c.open) {
                    openrac_online.hud.score_step =
                        hold.dragged ? (dy < 0 ? 1 : -1) : (p.x < 0.5f ? -1 : 1);
                }
                hold = {};
            }
            return true;
        }
        if (hold.selecting) {
            place_caret(c, p.x, true);
        } else if (hold.dragged && c.open) {
            const float line = 0.05f / static_cast<float>(views);
            for (int i = 0; i < 64 && std::abs(p.y - hold.last_y) >= line; ++i) {
                const bool older = p.y > hold.last_y;
                select(local, older ? OPENRAC_CHAT_OLDER : OPENRAC_CHAT_NEWER);
                hold.last_y += older ? line : -line;
            }
        }
        if (up) {
            const int action = hold.action;
            const bool tap = !hold.dragged && action >= 0 && action == action_at(local, p)
                             && c.player == hold.player && c.account == hold.account;
            const bool back = !hold.selecting && dx > 0.22f && std::abs(dy) < 0.05f;
            hold = {};
            const int row = action == OPENRAC_CHAT_MUTE         ? OPENRAC_ROSTER_MUTE
                            : action == OPENRAC_CHAT_MUTE_VOICE ? OPENRAC_ROSTER_MUTE_VOICE
                            : action == OPENRAC_CHAT_CANCEL     ? OPENRAC_ROSTER_CANCEL
                                                                : -1;
            if (tap && action == OPENRAC_CHAT_OPEN && !c.open) {
                compose(ChatEntry::Touch, local);
            } else if (tap && c.open && c.player && row >= 0) {
                c.choice = row;
                roster_choose(local);
            } else if (c.open && (back || (tap && action < OPENRAC_CHAT_OPEN))) {
                select(local, back ? OPENRAC_CHAT_CANCEL : action);
            }
        }
        return true;
    }
    if (touch && !down) {
        return false;
    }
    if (!views || !(p.x >= 0 && p.x < 1 && p.y >= 0 && p.y < 1)) {
        return false;
    }
    const int local = views == 2 && p.y >= 0.5f ? 1 : 0;
    auto& c = editor(local);
    auto& hold = source(local).press;
    const int action = action_at(local, p);
    const float view_y = p.y * static_cast<float>(views) - static_cast<float>(local);
    if (!c.open && action < 0 && paged_board() && p.x >= 0.15f && p.x < 0.88f && view_y >= 0.20f
        && view_y < 0.85f) {
        if (wheel != 0) {
            openrac_online.hud.score_step = wheel < 0 ? 1 : -1;
            return true;
        }
        if (down && !hold.active && (touch || e.button.button == SDL_BUTTON_LEFT)) {
            hold = {};
            hold.active = hold.board = true;
            hold.touch = touch;
            hold.finger = touch ? e.tfinger.fingerID : 0;
            hold.start = p;
            return true;
        }
    }
    if (!c.open && action != OPENRAC_CHAT_OPEN) {
        return false;
    }
    if (!touch && down && e.button.button != SDL_BUTTON_LEFT) {
        if (c.open && e.button.button == SDL_BUTTON_RIGHT) {
            select(local, OPENRAC_CHAT_CANCEL);
        }
        return c.open || e.button.button == SDL_BUTTON_RIGHT;
    }
    if (wheel != 0 && c.open) {
        select(local, wheel > 0 ? OPENRAC_CHAT_OLDER : OPENRAC_CHAT_NEWER);
        return true;
    }
    if (!hold.active && (down || (!touch && !up)) && c.open && !c.player && !c.wheel && action >= 0
        && action < (c.quick ? 8 : OPENRAC_CHAT_CHANNEL)) {
        c.choice = action;
    }
    if (!hold.active && (down || (!touch && !up)) && c.open && c.player) {
        const int row = action == OPENRAC_CHAT_MUTE         ? OPENRAC_ROSTER_MUTE
                        : action == OPENRAC_CHAT_MUTE_VOICE ? OPENRAC_ROSTER_MUTE_VOICE
                        : action == OPENRAC_CHAT_CANCEL     ? OPENRAC_ROSTER_CANCEL
                                                            : -1;
        if (row >= 0 && row != c.choice && openrac_roster_row(shown_player(c), row)) {
            c.choice = row;
            c.sound = 3;
        }
    }
    if (down && !hold.active) {
        hold = {};
        hold.active = true;
        hold.touch = touch;
        hold.start = p;
        hold.last_y = p.y;
        hold.action = action;
        hold.player = c.player;
        hold.account = c.account;
        hold.finger = touch ? e.tfinger.fingerID : 0;
        if (c.open && !c.quick && !c.player && std::abs(p.y - c.edit_y) < c.edit_half_h) {
            hold.selecting = true;
            place_caret(c, p.x, !touch && (SDL_GetModState() & SDL_KMOD_SHIFT));
        }
        return true;
    }
    return c.open;
}

void pad_action(int local, int button) {
    auto& c = editor(local);
    switch (button) {
        case SDL_GAMEPAD_BUTTON_EAST:
        case SDL_GAMEPAD_BUTTON_NORTH:
            select(local, OPENRAC_CHAT_CANCEL);
            break;
        case SDL_GAMEPAD_BUTTON_BACK:
            select(local, OPENRAC_CHAT_PLAYERS);
            break;
        case SDL_GAMEPAD_BUTTON_WEST:
            select(local, c.player ? OPENRAC_CHAT_MUTE_VOICE : OPENRAC_CHAT_DELETE);
            break;
        case SDL_GAMEPAD_BUTTON_SOUTH:
            if (c.player) {
                roster_choose(local);
            } else {
                select(local, c.choice);
            }
            break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
            move_cursor(c, -1, 0);
            break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
            move_cursor(c, 1, 0);
            break;
        case SDL_GAMEPAD_BUTTON_DPAD_UP:
            move_cursor(c, 0, -1);
            break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
            move_cursor(c, 0, 1);
            break;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
            select(local, OPENRAC_CHAT_OLDER);
            break;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
            select(local, OPENRAC_CHAT_NEWER);
            break;
        case SDL_GAMEPAD_BUTTON_LEFT_STICK:
            select(local, OPENRAC_CHAT_CHANNEL);
            break;
        case SDL_GAMEPAD_BUTTON_RIGHT_STICK:
            select(local, OPENRAC_CHAT_SWITCH);
            break;
        case SDL_GAMEPAD_BUTTON_START:
            if (c.player) {
                roster_choose(local);
            } else {
                select(local, c.quick ? c.choice : OPENRAC_CHAT_DONE);
            }
            break;
    }
}

void key_action(int local, const SDL_KeyboardEvent& key) {
    auto& c = editor(local);
    auto& device = source(local);
    device.press = {};
    if (!c.player && !c.quick) {
        device.touch = false;
        start_keyboard(local);
        const bool shift = key.mod & SDL_KMOD_SHIFT;
        if (paste_key(key)) {
            if (!key.repeat) {
                if (char* text = SDL_GetClipboardText()) {
                    append(c, text);
                    SDL_free(text);
                }
            }
            return;
        }
        if ((key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) && key.key == SDLK_A) {
            mpui_edit_key(draft(c), MPUI_ALL, 0);
            return;
        }
        switch (key.key) {
            case SDLK_LEFT:
                mpui_edit_key(draft(c), MPUI_LEFT, shift);
                return;
            case SDLK_RIGHT:
                mpui_edit_key(draft(c), MPUI_RIGHT, shift);
                return;
            case SDLK_HOME:
                mpui_edit_key(draft(c), MPUI_HOME, shift);
                return;
            case SDLK_END:
                mpui_edit_key(draft(c), MPUI_END, shift);
                return;
            case SDLK_DELETE:
                mpui_edit_key(draft(c), MPUI_DELETE, 0);
                c.rejected = false;
                return;
            default:
                break;
        }
    }
    switch (key.key) {
        case SDLK_ESCAPE:
        case SDLK_AC_BACK:
            select(local, OPENRAC_CHAT_CANCEL);
            break;
        case SDLK_F2:
            select(local, OPENRAC_CHAT_PLAYERS);
            break;
        case SDLK_PAGEUP:
            select(local, OPENRAC_CHAT_OLDER);
            break;
        case SDLK_PAGEDOWN:
            select(local, OPENRAC_CHAT_NEWER);
            break;
        case SDLK_TAB:
            select(local, OPENRAC_CHAT_SWITCH);
            break;
        case SDLK_BACKSPACE:
            if (c.player) {
                select(local, OPENRAC_CHAT_MUTE_VOICE);
            } else {
                erase_last(c);
            }
            break;
        case SDLK_LEFT:
            move_cursor(c, -1, 0);
            break;
        case SDLK_RIGHT:
            move_cursor(c, 1, 0);
            break;
        case SDLK_UP:
            move_cursor(c, 0, -1);
            break;
        case SDLK_DOWN:
            move_cursor(c, 0, 1);
            break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            if (!key.repeat && c.player) {
                roster_choose(local);
            } else if (!key.repeat) {
                select(local, c.quick ? c.choice : OPENRAC_CHAT_DONE);
            }
            break;
        default:
            if (c.quick && key.key >= SDLK_1 && key.key <= SDLK_8 && !key.repeat) {
                select(local, static_cast<int>(key.key - SDLK_1));
            }
            break;
    }
}

void toggle(const char* key, const char* label, int fallback) {
    const int current = option(key, fallback, 0, 1);
    if (menu_switch(label, current != 0)) {
        settings::set_game_option(key, !current);
    }
}

void choice(
    const char* key, const char* label, const char* suffix, int base, int low, int high, int step
) {
    const int current = option(key, base, low, high);
    const int by =
        menu_choice(label, std::format("{}{}", current, suffix), current > low, current < high);
    if (by) {
        settings::set_game_option(key, std::clamp(current + by * step, low, high));
    }
}

}  // namespace

// SDL polls the state even when its event was consumed. Suppress the chord
// and the aiming stick only for the player choosing a marker.
void ping_controls(int port, std::uint16_t& buttons, std::uint8_t* right) {
    const auto& ping = openrac_online.ping;
    if (port >= 0 && port < 2 && (ping.selection[port] || ping.release[port])) {
        buttons |= 0xF1;
        if (right) {
            right[0] = right[1] = 128;
        }
    }
}

bool chat_roster_key(const SDL_Event& event) {
    return event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_F2 && openrac_online.match
           && openrac_online.count && enabled();
}

bool chat_captures(int port) {
    if (!openrac_online.match || !enabled()) {
        return false;
    }
    for (int i = 0; i < 2; i++) {
        if ((port < 0 || port == i)
            && (editor(i).open || source(i).ending != SDL_SCANCODE_UNKNOWN
                || source(i).closing != SDL_GAMEPAD_BUTTON_INVALID)) {
            return true;
        }
    }
    return false;
}

void update_chat() {
    openrac_mp_ui_set_input_source(shared_menu_input);
    auto& hud = openrac_online.hud;
    hud.visible = openrac_online.active && openrac_online.match && !s.menu_open && !s.photo.on;
    hud.touch = hud.visible && drawer_possible();
    if (!hud.visible) {
        hud.score_pages = hud.score_step = 0;
    }
#ifdef OPENRAC_VOICE
    update_voice_hud();
#endif
    if (ping_enabled()) {
        openrac_online.ping.touch = hud.touch && !chat_captures(0);
    } else {
        ping_cancel();
    }
    for (int i = 0; i < 2; ++i) {
        auto& c = editor(i);
        if (!hud.visible || !enabled() || (i && hud.views < 2)) {
            cancel(i);
        } else if (c.wheel) {
            c.choice = direction(source(i).controller);
        }
    }
}

bool chat_event(const SDL_Event& event) {
    observe_device(event);
    if (menu_event(event)) {
        return true;
    }
    int keyboard = keyboard_player();
    if (source(1 - keyboard).keyboard) {
        keyboard = 1 - keyboard;
    }
    if (ping_event(event)) {
        return true;
    }
#ifdef OPENRAC_VOICE
    bool talk = false;
    if (event.type == SDL_EVENT_FINGER_DOWN && event.tfinger.touchID != SDL_MOUSE_TOUCHID
        && openrac_online.hud.talk) {
        for (int i = 0; i < openrac_online.hud.views; ++i) {
            talk |= !chat_captures(i)
                    && action_at(i, picture(event.tfinger.x, event.tfinger.y)) == OPENRAC_CHAT_TALK;
        }
    }
    // Push-to-talk belongs to its device. The other player can keep
    // talking while the editor owns this pad or its physical keyboard.
    const bool editing = (event.type == SDL_EVENT_KEY_DOWN && chat_captures(keyboard))
                         || (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN
                             && chat_captures(pad_player(event.gbutton.which)));
    if (!editing && voice_event(event, talk)) {
        return true;
    }
#endif
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_WILL_ENTER_BACKGROUND
        || !enabled()) {
        cancel(0);
        cancel(1);
        return false;
    }
    if (event.type == SDL_EVENT_GAMEPAD_REMOVED) {
        for (int i = 0; i < 2; ++i) {
            if (source(i).controller == event.gdevice.which) {
                cancel(i);
            }
        }
        return false;
    }
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
        const auto& b = event.gbutton;
        const int local = pad_player(b.which);
        if (local < 0) {
            return false;
        }
        auto& c = editor(local);
        auto& device = source(local);
        if (event.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
            if (b.button == device.closing) {
                device.closing = SDL_GAMEPAD_BUTTON_INVALID;
            }
            if (c.wheel && b.which == device.controller && b.button == device.held) {
                const int selected = direction(b.which);
                c.wheel = false;
                c.choice = std::max(0, selected);
                if (selected >= 0) {
                    submit(local, c.order[selected]);
                } else if (!quick_only()) {
                    c.quick = false;
                }
                return true;
            }
            return false;
        }
        if (!c.open && quick_button(b)) {
            compose(ChatEntry::Quick, local, b.which);
            if (c.open) {
                device.held = static_cast<SDL_GamepadButton>(b.button);
            }
            return true;
        }
        if (c.open) {
            device.press = {};
            pad_action(local, b.button);
            if (!c.open) {
                device.controller = b.which;
                device.closing = static_cast<SDL_GamepadButton>(b.button);
            }
            return true;
        }
        return false;
    }
    if (openrac_online.match && hud_pointer(event)) {
        return true;
    }
    const int local = keyboard;
    auto& c = editor(local);
    if (event.type == SDL_EVENT_KEY_UP) {
        // A submit can release SDL's text input before its key comes up.
        for (int i = 0; i < 2; ++i) {
            if (event.key.scancode == source(i).ending) {
                source(i).ending = SDL_SCANCODE_UNKNOWN;
            }
        }
        return false;
    }
    if (event.type == SDL_EVENT_KEY_DOWN && !c.open && !event.key.repeat) {
        if (openrac_online.match && paged_board()
            && (event.key.key == SDLK_PAGEUP || event.key.key == SDLK_PAGEDOWN)) {
            openrac_online.hud.score_step = event.key.key == SDLK_PAGEUP ? -1 : 1;
            return true;
        }
        if (chat_roster_key(event)) {
            compose(ChatEntry::Players, local);
            return true;
        }
        if (!chat_enabled()) {
            return false;
        }
        const bool team = openrac_online.match && openrac_online.extended
                          && shortcuts::hit(shortcuts::Id::TeamChat, event.key);
        const bool quick = shortcuts::hit(shortcuts::Id::QuickChat, event.key);
        if (team || quick || shortcuts::hit(shortcuts::Id::Chat, event.key)) {
            compose(team ? ChatEntry::Team : quick ? ChatEntry::Quick : ChatEntry::Text, local);
            return true;
        }
    }
    if (!c.open) {
        return false;
    }
    if (event.type == SDL_EVENT_TEXT_INPUT && !c.quick && !c.player) {
        append(c, event.text.text);
        return true;
    }
    if (event.type == SDL_EVENT_KEY_DOWN) {
        key_action(local, event.key);
        if (!c.open) {
            source(local).ending = event.key.scancode;
        }
        return true;
    }
    return false;
}

void chat_panel(bool controls_only) {
#ifdef OPENRAC_VOICE
    voice_panel(controls_only);
#endif
    if (controls_only) {
        constexpr std::array labels = {"Select + D-pad up", "Misc 1", "Touchpad", "Right paddle"};
        const int current = option("game_chat_pad", 0, 0, 3);
        const int by = menu_choice("Quick chat", labels[static_cast<std::size_t>(current)]);
        if (by) {
            settings::set_game_option("game_chat_pad", (current + 4 + by) % 4);
        }
        constexpr std::array ping =
            {"Select + D-pad right", "Right paddle 2", "Left paddle 2", "Misc 3"};
        const int pad = option("game_ping_pad", 0, 0, 3);
        if (const int change = menu_choice("Team ping", ping[static_cast<std::size_t>(pad)])) {
            settings::set_game_option("game_ping_pad", (pad + change + 4) % 4);
        }
        menu_note(
            "Tap to ping. Hold and use the right stick, arrow keys or swipe to choose. Ping the "
            "same spot to cancel."
        );
        return;
    }
    if ((openrac_online.match || openrac_online.staging) && option("game_chat", 1, 0, 1)
        && menu_button("Open chat")) {
        set_menu(false);
        compose(ChatEntry::Text);
    }
    toggle("game_chat", "Chat", 1);
    toggle("game_quick_only", "Quick chat only", 0);
    toggle("game_chat_filter", "Swear filter", 1);
    choice("game_chat_lines", "Lines", "", 5, 1, 10, 1);
    choice("game_chat_seconds", "Show for", " s", 8, 2, 30, 1);
    choice("game_chat_size", "Text size", "%", 100, 75, 160, 5);
    choice("game_chat_background", "Background", "%", 0, 0, 100, 5);
    if (openrac_online.extended) {
        static bool arrange = false;
        if (menu_button(arrange ? "Done arranging quick chat" : "Arrange quick chat")) {
            arrange = !arrange;
        }
        if (arrange) {
            const auto order = quick_order();
            for (std::size_t i = 0; i < order.size(); ++i) {
                const int by = menu_choice(directions[i], openrac_online.quick[order[i]]);
                if (by) {
                    const int next = (order[i] + by + 8) % 8;
                    const auto other = std::find(order.begin(), order.end(), next) - order.begin();
                    settings::set_game_option(
                        quick_keys[static_cast<std::size_t>(other)], order[i]
                    );
                    settings::set_game_option(quick_keys[i], next);
                }
            }
        }
        toggle("game_card_visible", "Show my player card", 1);
    } else {
        menu_note("Legacy server. Only party text is available.");
    }
    auto& filters = openrac_online.filters;
    if (filters.label) {
        if (menu_switch("Show open games I can join", filters.available)) {
            filters.available = !filters.available;
        }
        if (menu_switch("Show games with voice", filters.voice)) {
            filters.voice = !filters.voice;
        }
        if (filters.run && !openrac_online.host) {
            if (menu_switch("Hide my games from listings", filters.hidden)) {
                filters.hidden = !filters.hidden;
            }
            if (menu_switch("Host for my platform only", filters.same_platform)) {
                filters.same_platform = !filters.same_platform;
            }
            if (menu_switch("Host for my input only", filters.same_input)) {
                filters.same_input = !filters.same_input;
            }
            if (menu_switch("Host for trusted players only", filters.trusted)) {
                filters.trusted = !filters.trusted;
            }
        }
    }
    if (menu_button("Bindings in Controls")) {
        if (drawer_possible()) {
            drawer_chat_controls();
        } else {
            open_chat_controls();
        }
    }
    for (int i = 0; i < openrac_online.count; ++i) {
        const auto& player = openrac_online.members[i];
        // The server supplies a permission mask. Labels and handlers are local.
        if (player.session == openrac_online.session) {
            continue;
        }
        ImGui::PushID(player.session);
        ImGui::TextUnformatted(player.name);
#ifdef OPENRAC_VOICE
        voice_player(player);
#endif
        if (filters.label && filters.run) {
            auto& selected = filters.selected;
            auto& action = filters.action;
            if (menu_button(selected == player.session ? "Close actions" : "Player actions")) {
                selected = selected == player.session ? 0 : player.session;
                action = -1;
            }
            if (selected == player.session) {
                for (int op = 0; op < filters.actions; ++op) {
                    const auto label = filters.label(player.session, op);
                    if (label && menu_button(label)) {
                        action = op;
                    }
                }
                if (action >= 0 && filters.label(player.session, action)) {
                    menu_note(filters.label(player.session, action));
                    if (menu_button("Confirm action")) {
                        filters.run(player.session, action);
                        selected = 0;
                        action = -1;
                    }
                }
            }
        }
        if (openrac_online.mute_ping && openrac_online.host) {
            const bool pair = std::any_of(
                std::begin(openrac_online.seats),
                std::end(openrac_online.seats),
                [&](const auto& seat) { return seat.session == player.session && seat.local == 1; }
            );
            for (int local = 0; local < (pair ? 2 : 1); ++local) {
                const char* label = !pair   ? "Mute pings"
                                    : local ? "Mute P2 pings"
                                            : "Mute P1 pings";
                if (menu_switch(label, (player.ping_muted & (1u << local)) != 0)) {
                    openrac_online.mute_ping(player.session, local);
                }
            }
        }
        ImGui::PopID();
    }
}

}  // namespace openrac::frontend::debug_overlay
