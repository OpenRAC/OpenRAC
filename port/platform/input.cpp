// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "platform/input.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <SDL3/SDL.h>

#include "common/log.h"
#include "platform/bindings.h"
#include "platform/key_layout.h"
#include "platform/modifier_keys.h"
#include "platform/raw_mouse.h"

namespace openrac::platform {
namespace {

// The most codes typed and not taken (set_typing()) kept: more are dropped.
constexpr std::size_t kTypedMax = 64;

// A button of the gamepad down, a stick or a trigger well out (a trigger only pressed in: some
// rest below zero).
bool held(SDL_Gamepad* g) {
    // Any button down counts.
    for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b) {
        // This button is down.
        if (SDL_GetGamepadButton(g, static_cast<SDL_GamepadButton>(b))) {
            return true;
        }
    }

    // Then any axis pushed well out from the centre.
    for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a) {
        const auto axis = static_cast<SDL_GamepadAxis>(a);
        const int value = SDL_GetGamepadAxis(g, axis);

        const bool trigger =
            axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;

        // A stick past about half way either side, or a trigger pressed past about half way.
        if (value > 16000 || (!trigger && value < -16000)) {
            return true;
        }
    }

    return false;
}

// A device's own sensor reads along its natural way up (a phone's portrait); the game shows in
// landscape. Turns `d` (x, y, z) into the axes of the screen as shown now.
void device_axes(float* d) {
    const SDL_DisplayID display = SDL_GetPrimaryDisplay();

    const auto quarter = [](SDL_DisplayOrientation o) {
        // How many quarter turns clockwise each orientation is from portrait.
        switch (o) {
            case SDL_ORIENTATION_LANDSCAPE:
                return 1;
            case SDL_ORIENTATION_PORTRAIT_FLIPPED:
                return 2;
            case SDL_ORIENTATION_LANDSCAPE_FLIPPED:
                return 3;
            case SDL_ORIENTATION_UNKNOWN:
            case SDL_ORIENTATION_PORTRAIT:
                break;
        }

        // Portrait, or no orientation known: none.
        return 0;
    };
    const int turns = (quarter(SDL_GetCurrentDisplayOrientation(display))
                       - quarter(SDL_GetNaturalDisplayOrientation(display)) + 4)
                      % 4;
    const float x = d[0];
    const float y = d[1];

    // As Android's remapCoordinateSystem for the screen turned 90, 180 or 270 degrees.
    switch (turns) {
        case 1:
            d[0] = y;
            d[1] = -x;
            break;
        case 2:
            d[0] = -x;
            d[1] = -y;
            break;
        case 3:
            d[0] = -y;
            d[1] = x;
            break;
        default:
            break;
    }
}

// The gamepad's gyro and accelerometer (SDL_SensorType), 0 for none: the one in its middle, or a
// Joy-Con's own.
std::pair<int, int> gamepad_sensors(SDL_Gamepad* g) {
    // No gamepad has no sensors.
    if (g == nullptr) {
        return {0, 0};
    }

    // A gyro in the pad's middle comes first, with its accelerometer if it has one.
    if (SDL_GamepadHasSensor(g, SDL_SENSOR_GYRO)) {
        return {SDL_SENSOR_GYRO, SDL_GamepadHasSensor(g, SDL_SENSOR_ACCEL) ? SDL_SENSOR_ACCEL : 0};
    }

    // Then a right Joy-Con's own.
    if (SDL_GamepadHasSensor(g, SDL_SENSOR_GYRO_R)) {
        return {
            SDL_SENSOR_GYRO_R, SDL_GamepadHasSensor(g, SDL_SENSOR_ACCEL_R) ? SDL_SENSOR_ACCEL_R : 0
        };
    }

    // Then a left Joy-Con's own.
    if (SDL_GamepadHasSensor(g, SDL_SENSOR_GYRO_L)) {
        return {
            SDL_SENSOR_GYRO_L, SDL_GamepadHasSensor(g, SDL_SENSOR_ACCEL_L) ? SDL_SENSOR_ACCEL_L : 0
        };
    }

    return {0, 0};
}

void gamepad_sensors_on(SDL_Gamepad* g, std::pair<int, int> sensors, bool on) {
    // No gamepad to turn sensors on or off in.
    if (g == nullptr) {
        return;
    }

    // The gyro, where the pad has one.
    if (sensors.first != 0) {
        SDL_SetGamepadSensorEnabled(g, static_cast<SDL_SensorType>(sensors.first), on);
    }

    // The accelerometer, where the pad has one.
    if (sensors.second != 0) {
        SDL_SetGamepadSensorEnabled(g, static_cast<SDL_SensorType>(sensors.second), on);
    }
}

// True while the window has the keyboard and no Cmd/Win is held: a system shortcut (Cmd+Shift+4
// takes a screenshot) is not the game's L1, and the key-up of a key held when another window took
// the keyboard never comes.
bool keyboard_is_ours() {
    return SDL_GetKeyboardFocus() != nullptr && (SDL_GetModState() & SDL_KMOD_GUI) == 0;
}

// Whether the picture is on a touch screen (a laptop's touch pad is not one).
bool touch_screen_there() {
    int count = 0;

    SDL_TouchID* const ids = SDL_GetTouchDevices(&count);
    bool found = false;

    // Any device touched where it shows; the loop ends with SDL's list.
    for (int n = 0; ids != nullptr && n < count; ++n) {
        found = found || SDL_GetTouchDeviceType(ids[n]) == SDL_TOUCH_DEVICE_DIRECT;
    }

    SDL_free(ids);

    return found;
}

// The keys held now, by scancode; none while the keyboard is not ours. A modifier whose key-up
// the system took (modifier_keys.h) reads as let go.
std::array<bool, kKeyCount> keys_held_now() {
    std::array<bool, kKeyCount> held{};
    int key_count = 0;
    const bool* state = SDL_GetKeyboardState(&key_count);

    // Nothing held while the keyboard is someone else's.
    if (state == nullptr || !keyboard_is_ours()) {
        return held;
    }

    std::copy_n(state, std::min(static_cast<std::size_t>(key_count), kKeyCount), held.begin());
    drop_released_modifiers(held, system_holds_key);

    return held;
}

}  // namespace

void Input::set_gyro_options(const GyroOptions& options) {
    const GyroOptions was = m_gyro.options();

    m_gyro.set_options(options);

    // Only turning the gyro on or off changes which sensor is read.
    if (was.enabled != options.enabled) {
        choose_gyro();
    }
}

void Input::open_device_sensors() {
    // The sensor subsystem may be missing; then the device has no gyro to read.
    if (!SDL_InitSubSystem(SDL_INIT_SENSOR)) {
        return;
    }

    int count = 0;
    SDL_SensorID* ids = SDL_GetSensors(&count);

    // Open the first gyro and the first accelerometer the device lists.
    for (int i = 0; ids != nullptr && i < count; ++i) {
        const SDL_SensorType type = SDL_GetSensorTypeForID(ids[i]);

        // Keep the first of each kind and skip the rest.
        if (type == SDL_SENSOR_GYRO && m_device_gyro == nullptr) {
            m_device_gyro = SDL_OpenSensor(ids[i]);
        } else if (type == SDL_SENSOR_ACCEL && m_device_accel == nullptr) {
            m_device_accel = SDL_OpenSensor(ids[i]);
        }
    }

    SDL_free(ids);
    log::info("gyro: the device's own {}", m_device_gyro != nullptr ? "sensor" : "(none)");
    m_gyro.reset();
}

void Input::close_device_sensors() {
    SDL_CloseSensor(m_device_gyro);
    m_device_gyro = nullptr;

    // The accelerometer goes with it.
    if (m_device_accel != nullptr) {
        SDL_CloseSensor(m_device_accel);
        m_device_accel = nullptr;
    }
}

void Input::choose_gyro() {
    SDL_Gamepad* const player = gamepad(0);
    const bool on = m_gyro.options().enabled;

    SDL_Gamepad* const want = on && gamepad_sensors(player).first != 0 ? player : nullptr;
    m_gyro_for = player;

    // The sensors to read have changed: close the old pad's, open the new one's, and start the
    // filter over.
    if (want != m_gyro_pad) {
        gamepad_sensors_on(m_gyro_pad, {m_gyro_sensor, m_accel_sensor}, false);
        m_gyro_pad = want;
        const auto sensors = gamepad_sensors(want);

        m_gyro_sensor = sensors.first;
        m_accel_sensor = sensors.second;
        gamepad_sensors_on(want, sensors, true);
        m_gyro.reset();

        // Name the pad whose gyro is read now, for the log.
        if (want != nullptr) {
            const char* name = SDL_GetGamepadName(want);

            log::info("gyro: {}", name != nullptr ? name : "controller");
        }
    }

    // No gamepad with a gyro: a phone's or a handheld's own, on those only (a desktop's sensors,
    // where it has any, are not held in the hands).
#if defined(SDL_PLATFORM_ANDROID) || defined(SDL_PLATFORM_IOS)
    const bool device = on && m_gyro_pad == nullptr;

    // The device's own sensors are wanted and not opened yet: open them, once.
    if (device && m_device_gyro == nullptr && !m_sensors_tried) {
        m_sensors_tried = true;
        open_device_sensors();
    } else if (!device && m_device_gyro != nullptr) {
        // Closed while not read: a phone's sensors cost battery.
        close_device_sensors();
        m_sensors_tried = false;
    }
#endif
}

void Input::gyro_sample(const float* data, std::uint64_t ns) {
    SDL_Gamepad* const pad = m_gyro_pad != nullptr ? m_gyro_pad : gamepad(0);
    const int button = m_gyro.options().button;

    m_gyro.button(
        pad != nullptr && button >= 0 && button < SDL_GAMEPAD_BUTTON_COUNT
        && SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(button))
    );
    m_gyro.gyro({data[0], data[1], data[2]}, ns);
}

void apply_keyboard(Pad& pad, std::span<const bool> keys) {
    static const Bindings defaults = default_bindings();

    apply_keys(defaults, keys, pad);
}

void Input::set_bindings(const std::array<Bindings, kPadPorts>& bindings) {
    // Each player's bindings in turn.
    for (int port = 0; port < kPadPorts; ++port) {
        const auto p = static_cast<std::size_t>(port);

        // Bindings that press nothing differently are left alone, so nothing held is held back.
        if (!differ(bindings[p], m_bindings[p])) {
            continue;
        }

        latch_held(m_last[p], m_bindings[p].tuning.trigger_threshold, m_latch[p]);

        // The keyboard's keys held now are held back too, for the player who has it.
        if (m_assignment.keyboard == port) {
            latch_held_keys(m_last_keys, m_key_latch);
        }

        m_bindings[p] = bindings[p];
    }
}

Input::~Input() {
    stop_rumble();

    // Close the device's own gyro if it was opened.
    if (m_device_gyro != nullptr) {
        SDL_CloseSensor(m_device_gyro);
    }

    // And its accelerometer.
    if (m_device_accel != nullptr) {
        SDL_CloseSensor(m_device_accel);
    }

    // And the device's own vibrator.
    if (m_vibrator != nullptr) {
        SDL_CloseHaptic(m_vibrator);
    }

    // Close every gamepad still open.
    for (const Connected& c : m_gamepads) {
        SDL_CloseGamepad(c.gamepad);
    }
}

void Input::gamepad_added(std::uint32_t which) {
    SDL_Gamepad* const g = SDL_OpenGamepad(which);

    // A gamepad SDL cannot open is left out.
    if (g == nullptr) {
        return;
    }

    const char* name = SDL_GetGamepadName(g);
    Device device{new_controller_id(which, g), name != nullptr ? name : "Controller", -1};

    log::info("gamepad connected: {} ({})", device.name, device.id);
    // While two play, one that a player had is back: it counts as pressed, as when it left.
    const bool back = m_local_players > 1 && m_seats.keeps(device.id);

    m_gamepads.push_back({g});
    m_devices.push_back(std::move(device));

    // Behind those pressed so far, as its first press would put it.
    if (back) {
        move_gamepad(m_gamepads.size() - 1, m_used);
        ++m_used;
    }

    assign_players();
}

std::string Input::new_controller_id(std::uint32_t which, SDL_Gamepad* g) {
    // Its id is its model's GUID and its serial, which stay the same from one run to
    // the next, where SDL's instance number does not (players.h).
    char guid[33] = {};

    SDL_GUIDToString(SDL_GetGamepadGUIDForID(which), guid, sizeof guid);
    const char* const serial = SDL_GetGamepadSerial(g);
    const char* const path = SDL_GetGamepadPath(g);

    SeenController seen;

    seen.model = std::string(guid) + "-" + (serial != nullptr ? serial : "");
    seen.path = path != nullptr ? path : "";

    // The ids already in use, so a second pad of one model gets the next number.
    const std::vector<std::string> taken = controller_ids();

    // While two play, two of one model that both left get their own ids back.
    if (m_local_players > 1) {
        seen.id = returning_id(seen.model, seen.path, m_seen, taken);
    }

    // A new one, or one player: the first id free.
    if (seen.id.empty()) {
        seen.id = controller_id(guid, serial != nullptr ? serial : "", taken);
    }

    // One entry for each place a model was plugged in, the last id it had there.
    if (!seen.path.empty()) {
        std::erase_if(m_seen, [&seen](const SeenController& s) {
            return s.path == seen.path && s.model == seen.model;
        });
        m_seen.push_back(seen);
    }

    return seen.id;
}

void Input::gamepad_removed(std::uint32_t which) {
    const auto it = find(which);

    // A gamepad the port never opened has nothing to close.
    if (it == m_gamepads.end()) {
        return;
    }

    const auto index = it - m_gamepads.begin();

    log::info("gamepad disconnected: {}", m_devices[static_cast<std::size_t>(index)].name);

    // One of the used gamepads left, so one fewer is counted as used.
    if (static_cast<std::size_t>(index) < m_used) {
        --m_used;
    }

    // A gamepad opened later at the same address is another one: its sticks start
    // afresh.
    std::replace(
        m_gates_of.begin(), m_gates_of.end(), it->gamepad, static_cast<SDL_Gamepad*>(nullptr)
    );

    // Nothing more is sent to it; the port it played on starts afresh.
    for (Rumble& r : m_rumble) {
        // The motors that were playing on it.
        if (r.gamepad == it->gamepad) {
            r = Rumble{};
        }
    }

    // It was the gyro's pad: the gyro stops and its filter starts over.
    if (it->gamepad == m_gyro_pad) {
        m_gyro_pad = nullptr;
        m_gyro.reset();
    }

    // It was the pad the gyro was chosen for.
    if (it->gamepad == m_gyro_for) {
        m_gyro_for = nullptr;
    }

    SDL_CloseGamepad(it->gamepad);
    m_gamepads.erase(it);
    m_devices.erase(m_devices.begin() + index);
    assign_players();
}

void Input::gamepad_sensor(const SDL_Event& event) {
    // A sample from the gamepad whose gyro is read.
    if (m_gyro_pad != nullptr && SDL_GetGamepadID(m_gyro_pad) == event.gsensor.which) {
        // Its gyro is read for the aim, its accelerometer for the way up.
        if (event.gsensor.sensor == m_gyro_sensor) {
            gyro_sample(event.gsensor.data, event.gsensor.sensor_timestamp);
        } else if (event.gsensor.sensor == m_accel_sensor) {
            m_gyro.accel({event.gsensor.data[0], event.gsensor.data[1], event.gsensor.data[2]});
        }
    }
}

void Input::device_sensor(const SDL_Event& event) {
    // No gamepad's gyro is read, and the device has its own.
    if (m_gyro_pad == nullptr && m_device_gyro != nullptr) {
        float d[3] = {event.sensor.data[0], event.sensor.data[1], event.sensor.data[2]};

        device_axes(d);

        // The device's gyro is read for the aim, its accelerometer for the way up.
        if (event.sensor.which == SDL_GetSensorID(m_device_gyro)) {
            gyro_sample(d, event.sensor.sensor_timestamp);
        } else if (m_device_accel != nullptr
                   && event.sensor.which == SDL_GetSensorID(m_device_accel)) {
            m_gyro.accel({d[0], d[1], d[2]});
        }
    }
}

void Input::finger_event(const SDL_Event& event) {
    // A finger SDL makes of the mouse is not a finger.
    if (event.tfinger.touchID == SDL_MOUSE_TOUCHID) {
        return;
    }

    // A real finger puts a finger on the on-screen pad, and switches to it; or moves.
    if (event.type == SDL_EVENT_FINGER_DOWN) {
        m_touch.finger_down(event.tfinger.fingerID, event.tfinger.x, event.tfinger.y);
        m_switch.touch(event.tfinger.timestamp);
    } else {
        m_touch.finger_move(event.tfinger.fingerID, event.tfinger.x, event.tfinger.y);
    }
}

void Input::key_down(const SDL_Event& event) {
    // A key going down, not the key's repeat: noted for this frame and the device switch.
    if (!event.key.repeat && static_cast<std::size_t>(event.key.scancode) < kKeyCount) {
        const auto scancode = static_cast<int>(event.key.scancode);

        m_went_down[static_cast<std::size_t>(event.key.scancode)] = 1;

        // Player 2's keys do not change which device player 1 uses.
        if (!second_has_keyboard()) {
            m_switch.key(scancode, event.key.timestamp);
        }

        // A phone's own keyboard sends keys as text is typed: those are not a keyboard's.
        m_key_seen = m_key_seen || (plays_with_key(scancode) && !m_typing);
    }

    // Typing: the keys that edit the text rather than type a character, repeats too (a held
    // Backspace keeps deleting), but for the two that end it: the Return that opened a text entry,
    // held a little long, would close it again. SDL's text input gives the characters.
    if (m_typing && m_typed.size() < kTypedMax) {
        switch (event.key.key) {
            case SDLK_BACKSPACE:
                m_typed.push_back(8);
                break;
            case SDLK_TAB:
                m_typed.push_back(9);
                break;
            case SDLK_RETURN:
            case SDLK_KP_ENTER:
            case SDLK_ESCAPE:
                // Only as it goes down.
                if (!event.key.repeat) {
                    m_typed.push_back(event.key.key == SDLK_ESCAPE ? 27 : 10);
                }

                break;
            default:
                break;
        }
    }

    // Player 1 may play on the screen while player 2 has the keyboard.
    if (!second_has_keyboard()) {
        m_touch.hide();
    }
}

void Input::text_input(const SDL_Event& event) {
    // Not typing: text input SDL had on for another (the overlay's text fields) is not the game's.
    if (!m_typing || event.text.text == nullptr) {
        return;
    }

    // The text is UTF-8: each character's code point, a malformed byte skipped.
    const auto* s = reinterpret_cast<const unsigned char*>(event.text.text);

    while (*s != 0 && m_typed.size() < kTypedMax) {
        const unsigned char lead = *s++;
        int more = 0;
        std::uint32_t code = 0;

        // The lead byte says how many continuation bytes follow.
        if (lead < 0x80) {
            code = lead;
        } else if ((lead & 0xE0) == 0xC0) {
            code = lead & 0x1Fu;
            more = 1;
        } else if ((lead & 0xF0) == 0xE0) {
            code = lead & 0x0Fu;
            more = 2;
        } else if ((lead & 0xF8) == 0xF0) {
            code = lead & 0x07u;
            more = 3;
        } else {
            continue;  // a stray continuation byte
        }

        bool whole = true;

        // The continuation bytes, each 10xxxxxx.
        for (int i = 0; i < more; ++i) {
            if ((*s & 0xC0) != 0x80) {
                whole = false;
                break;
            }

            code = (code << 6) | (*s++ & 0x3Fu);
        }

        // A character cut short is dropped.
        if (whole) {
            m_typed.push_back(code);
        }
    }
}

void Input::set_typing(bool on) {
    SDL_Window* window = SDL_GetKeyboardFocus();

    // On: SDL's text input in the window with the keyboard (again, if something else turned it
    // off since). With no window focused it waits for the next call.
    if (on) {
        if (window != nullptr && !SDL_TextInputActive(window) && SDL_StartTextInput(window)) {
            m_started_text = true;
        }

        // From the frame typing starts, what the keys held press is held back.
        if (!m_typing) {
            m_typing = true;
            m_typed.clear();
        }

        return;
    }

    // Already off.
    if (!m_typing) {
        return;
    }

    m_typing = false;
    m_typed.clear();

    // SDL's text input off again, if this turned it on.
    if (m_started_text) {
        if (window != nullptr) {
            SDL_StopTextInput(window);
        }

        m_started_text = false;
    }

    // The Return or Escape that ended the typing is not also Start, nor a letter still held a
    // button.
    hold_back_held();
}

int Input::take_typed(std::uint32_t* out, int max) {
    const int n = std::min(max, static_cast<int>(m_typed.size()));

    std::copy_n(m_typed.begin(), n, out);
    m_typed.erase(m_typed.begin(), m_typed.begin() + n);

    return n;
}

void Input::gamepad_button_down(const SDL_Event& event) {
    // A button press is shown to the game for a few reads at least, however short it is.
    if (const auto it = find(event.gbutton.which);
        it != m_gamepads.end() && event.gbutton.button < SDL_GAMEPAD_BUTTON_COUNT) {
        it->tapped[event.gbutton.button] = kTapReads;
    }

    pressed(event.gbutton.which, event.gbutton.timestamp);

    // The device in use and the on-screen pad are player 1's.
    if (plays_first(event.gbutton.which)) {
        m_switch.gamepad(event.gbutton.timestamp);
        m_touch.hide();
    }
}

void Input::mouse_motion(const SDL_Event& event) {
    // The mouse itself, not a finger or a pen SDL reports as the mouse.
    if (event.motion.which != SDL_TOUCH_MOUSEID && event.motion.which != SDL_PEN_MOUSEID) {
        // Captured, the mouse's own motion stands in for SDL's where it reads one.
        if (!(m_km.captured && raw_mouse::active())) {
            m_dx += event.motion.xrel;
            m_dy += event.motion.yrel;
            m_rate.add(event.motion.timestamp, event.motion.xrel, event.motion.yrel);
        }

        // While player 2 has the keyboard, the mouse is nobody's.
        if (!second_has_keyboard()) {
            m_switch.mouse_motion(event.motion.xrel, event.motion.yrel, event.motion.timestamp);
        }
    }
}

void Input::mouse_button_down(const SDL_Event& event) {
    // The mouse's five buttons, not a finger SDL reports as the mouse.
    if (event.button.which != SDL_TOUCH_MOUSEID && event.button.button >= 1
        && event.button.button <= 5) {
        m_mouse_went_down |= 1u << (event.button.button - 1);

        // While player 2 has the keyboard, the mouse is nobody's.
        if (!second_has_keyboard()) {
            m_switch.mouse_button(event.button.timestamp);
        }
    }
}

void Input::mouse_wheel(const SDL_Event& event) {
    const float flip = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;

    m_wheel_x += event.wheel.x * flip;
    m_wheel_y += event.wheel.y * flip;

    // A real wheel, not a finger's scroll, switches to the mouse, unless the mouse is nobody's.
    if (event.wheel.which != SDL_TOUCH_MOUSEID && !second_has_keyboard()) {
        m_switch.wheel(event.wheel.timestamp);
    }
}

void Input::gamepad_axis(const SDL_Event& event) {
    // A stick pushed well past its dead zone, not a resting stick's drift.
    if (event.gaxis.value > 16000 || event.gaxis.value < -16000) {
        // Note when the gamepad was last used, for the device switch.
        if (const auto it = find(event.gaxis.which); it != m_gamepads.end()) {
            it->active_ns = event.gaxis.timestamp;
        }

        // The device in use and the on-screen pad are player 1's.
        if (plays_first(event.gaxis.which)) {
            m_switch.gamepad(event.gaxis.timestamp);
            m_touch.hide();
        }
    }
}

// NOLINTNEXTLINE(readability-function-size): a dispatch, one statement a case
void Input::handle_event(const SDL_Event& event) {
    // Each event the port reads input from; the rest pass by.
    switch (event.type) {
        case SDL_EVENT_GAMEPAD_ADDED:
            gamepad_added(event.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            gamepad_removed(event.gdevice.which);
            break;
        // The on-screen pad: real fingers only (SDL can report the mouse as a finger too).
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
            finger_event(event);
            break;
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            m_touch.finger_up(event.tfinger.fingerID);
            break;
        // The keyboard's layout changed: the keys' names follow it (key_layout.h).
        case SDL_EVENT_KEYMAP_CHANGED:
            refresh_key_layout();
            break;
        // Another device in use: the on-screen pad is put away until the screen is touched again.
        case SDL_EVENT_KEY_DOWN:
            key_down(event);
            break;
        // Typed text, while the game types (set_typing()).
        case SDL_EVENT_TEXT_INPUT:
            text_input(event);
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            gamepad_button_down(event);
            break;
        // The mouse, for the mods (KeyboardMouse): gathered until the next update(). A touch
        // screen's fingers that SDL also reports as the mouse are not the mouse.
        case SDL_EVENT_MOUSE_MOTION:
            mouse_motion(event);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            mouse_button_down(event);
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            mouse_wheel(event);
            break;
        // The gyro read (gyro.h): its own gamepad's, or the device's sensors.
        case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
            gamepad_sensor(event);
            break;
        case SDL_EVENT_SENSOR_UPDATE:
            device_sensor(event);
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            gamepad_axis(event);
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        case SDL_EVENT_DID_ENTER_BACKGROUND:
            m_touch.release_all();
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            // Back from another window: what the pad and the keys held over there (an Alt+Tab, a
            // button held while switching) is not a press in the game until let go.
            hold_back_held();
            break;
        default:
            break;
    }
}

std::vector<Input::Connected>::iterator Input::find(std::uint32_t which) {
    return std::find_if(m_gamepads.begin(), m_gamepads.end(), [&](const Connected& c) {
        return SDL_GetGamepadID(c.gamepad) == which;
    });
}

void Input::pressed(std::uint32_t which, std::uint64_t ns) {
    auto it = find(which);

    // A press from a gamepad the port never opened counts for nothing.
    if (it == m_gamepads.end()) {
        return;
    }

    // Its first press puts it behind the gamepads used before it and ahead of those never used: a
    // device that only looks like a gamepad (a USB-C dock's or hub's, a keyboard's arrow keys) and
    // was found before the controller no longer holds port 0. A button only: such a device may
    // rest off centre.
    if (static_cast<std::size_t>(it - m_gamepads.begin()) >= m_used) {
        move_gamepad(static_cast<std::size_t>(it - m_gamepads.begin()), m_used);
        it = m_gamepads.begin() + static_cast<std::ptrdiff_t>(m_used);
        ++m_used;

        // Two play, and this one is no player's: one that nobody has pressed makes room for it.
        if (m_local_players > 1 && m_devices[m_used - 1].player < 0) {
            m_seats.give_way();
        }

        assign_players();
    }

    // While two play, a player who stands still keeps their controller.
    if (m_local_players > 1) {
        it->active_ns = ns;
        return;
    }

    // Port 0 changes hands when its gamepad has been left alone a while, nothing on it pressed or
    // pushed (a stick held all the way sends nothing more): the player has picked up another
    // controller. Two players playing at once keep their ports.
    const Connected& front = m_gamepads.front();

    // Another gamepad pressed while port 0's lies idle and nothing on it is held: it takes port 0.
    if (it != m_gamepads.begin() && ns >= front.active_ns + kHandOverNs && !held(front.gamepad)) {
        move_gamepad(static_cast<std::size_t>(it - m_gamepads.begin()), 0);
        it = m_gamepads.begin();
        assign_players();
        log::info(
            "gamepad on port 0: {}",
            SDL_GetGamepadName(it->gamepad) ? SDL_GetGamepadName(it->gamepad) : "?"
        );
    }

    it->active_ns = ns;
}

void Input::move_gamepad(std::size_t from, std::size_t to) {
    const auto rotate = [&](auto& v) {
        const auto a = v.begin() + static_cast<std::ptrdiff_t>(std::min(from, to));
        const auto b = v.begin() + static_cast<std::ptrdiff_t>(std::max(from, to));

        // Moving back, the one at `from` goes to `to` and the ones between move up one.
        if (from > to) {
            std::rotate(a, b, b + 1);
        } else {
            std::rotate(a, a + 1, b + 1);
        }
    };
    rotate(m_gamepads);
    rotate(m_devices);
}

SDL_Gamepad* Input::gamepad(int port) const {
    const int index = m_assignment.pad[static_cast<std::size_t>(port)];

    return index >= 0 && static_cast<std::size_t>(index) < m_gamepads.size()
               ? m_gamepads[static_cast<std::size_t>(index)].gamepad
               : nullptr;
}

std::array<SDL_Gamepad*, kPadPorts> Input::port_gamepads() const {
    std::array<SDL_Gamepad*, kPadPorts> out{};

    // Each port's, in order.
    for (int port = 0; port < kPadPorts; ++port) {
        out[static_cast<std::size_t>(port)] = gamepad(port);
    }

    return out;
}

const Device* Input::controller(int port) const {
    // A port the game does not have reads nothing.
    if (port < 0 || port >= kPadPorts) {
        return nullptr;
    }

    const int index = m_assignment.pad[static_cast<std::size_t>(port)];

    return index >= 0 ? &m_devices[static_cast<std::size_t>(index)] : nullptr;
}

bool Input::plays_first(std::uint32_t which) const {
    SDL_Gamepad* const first = gamepad(0);

    return m_local_players < 2 || (first != nullptr && SDL_GetGamepadID(first) == which);
}

bool Input::second_has_keyboard() const {
    return m_local_players > 1 && m_assignment.keyboard == 1;
}

bool Input::keyboard_there() const {
    return m_key_seen || SDL_HasKeyboard();
}

PlayerInput Input::player_input(int port) const {
    const Device* const pad = controller(port);

    // Player 1 may have several at hand: the one used last is the one they play with.
    if (port == 0 && m_touch.visible()) {
        return PlayerInput::Touch;
    }

    // The mouse and keys are player 1's too, beside a controller, unless player 2 has them.
    if (port == 0 && m_assignment.keyboard != 1
        && m_switch.active() == ActiveDevice::KeyboardMouse) {
        return PlayerInput::Keyboard;
    }

    // A controller comes before a keyboard the player has beside it.
    if (pad != nullptr) {
        return PlayerInput::Controller;
    }

    // The keyboard is this player's, and there is one.
    if (port >= 0 && m_assignment.keyboard == port && keyboard_there()) {
        return PlayerInput::Keyboard;
    }

    // A touch screen nobody has touched yet is still player 1's to play on.
    return port == 0 && touch_screen_there() ? PlayerInput::Touch : PlayerInput::None;
}

void Input::set_players(const Players& players) {
    // The same players again: nothing to assign.
    if (players == m_players) {
        return;
    }

    const auto was = port_gamepads();

    m_players = players;
    assign_players();

    // The button that chose another controller in the menu is not that player's in the game.
    if (m_local_players > 1) {
        hold_back_moved(was);
    }
}

void Input::set_local_players(int count) {
    const int players = std::clamp(count, 1, kPadPorts);

    // Every frame but the one it changes on.
    if (players == m_local_players) {
        return;
    }

    const auto was = port_gamepads();
    const int keyboard_was = m_assignment.keyboard;

    log::info("local players: {}", players);
    m_local_players = players;

    // The second player joins what the first has been playing with; or leaves the first alone.
    if (players > 1) {
        const std::vector<std::string> ids = controller_ids();

        m_seats = Seats(m_assignment, {ids, m_used});

        // Player 1 was last on the screen: a lone controller is player 2's from the start.
        if (m_touch.visible() && !keyboard_there()) {
            m_seats.play_on_screen(m_players, m_assignment);
        } else if (active_device() == ActiveDevice::KeyboardMouse && keyboard_there()) {
            // Likewise when player 1 plays on the keyboard and mouse.
            m_seats.play_on_keyboard(m_players, m_assignment);
        }
    } else {
        order_by_player();
    }

    assign_players();
    hold_back_moved(was);

    // A key player 2 holds as they leave is not player 1's, on the pad or for the mods.
    if (keyboard_was != m_assignment.keyboard) {
        hold_back_keyboard_mouse();
    }
}

void Input::order_by_player() {
    std::size_t place = 0;

    // Each player's controller goes behind those of the players before.
    for (const SDL_Gamepad* const g : port_gamepads()) {
        const auto it = std::find_if(m_gamepads.begin(), m_gamepads.end(), [g](const Connected& c) {
            return c.gamepad == g;
        });
        const auto from = static_cast<std::size_t>(it - m_gamepads.begin());

        // No controller, or one nobody has pressed: it stays behind those pressed.
        if (it == m_gamepads.end() || from >= m_used) {
            continue;
        }

        move_gamepad(from, place);
        ++place;
    }
}

bool Input::take_devices_changed() {
    return std::exchange(m_devices_changed, false);
}

namespace {

// SDL's reading of one gamepad, every button and axis.
PadInputs read_gamepad(SDL_Gamepad* g) {
    PadInputs inputs;

    // Every button, down or up.
    for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b) {
        inputs.buttons[static_cast<std::size_t>(b)] =
            SDL_GetGamepadButton(g, static_cast<SDL_GamepadButton>(b));
    }

    // Every axis's value.
    for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a) {
        inputs.axes[static_cast<std::size_t>(a)] =
            SDL_GetGamepadAxis(g, static_cast<SDL_GamepadAxis>(a));
    }

    return inputs;
}

// The pad inputs a capture counts as pressed on one gamepad: the buttons, the triggers past
// `threshold`, the sticks past most of the way.
std::vector<Binding> pressed_inputs(const PadInputs& inputs, std::uint8_t threshold) {
    std::vector<Binding> out;

    // Every button that is down.
    for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b) {
        // This button is down.
        if (inputs.buttons[static_cast<std::size_t>(b)]) {
            out.push_back({Binding::Kind::PadButton, b, 0});
        }
    }

    // Each trigger pressed past the threshold.
    for (const auto axis : {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER}) {
        // This trigger is past it.
        if (trigger_byte(inputs.axes[axis]) >= threshold) {
            out.push_back({Binding::Kind::PadTrigger, axis, 0});
        }
    }

    constexpr int kFar = 24000;  // about three quarters of the way

    // Each stick axis pushed far either way, with its direction.
    for (int axis = SDL_GAMEPAD_AXIS_LEFTX; axis <= SDL_GAMEPAD_AXIS_RIGHTY; ++axis) {
        const int value = inputs.axes[static_cast<std::size_t>(axis)];

        // This axis is pushed far enough to count.
        if (value <= -kFar || value >= kFar) {
            out.push_back({Binding::Kind::PadAxis, axis, value < 0 ? -1 : 1});
        }
    }

    return out;
}

}  // namespace

PadInputs Input::read_device(std::size_t index) const {
    return index < m_gamepads.size() ? read_gamepad(m_gamepads[index].gamepad) : PadInputs{};
}

void Input::taps_read(int port) {
    m_menu_chord[static_cast<std::size_t>(port)].read();
    const SDL_Gamepad* g = gamepad(port);

    // Clear the taps of the gamepad on that port, now that the game has seen them.
    for (Connected& c : m_gamepads) {
        // This is the port's gamepad.
        if (g != nullptr && c.gamepad == g) {
            c.tapped = {};
        }
    }
}

void Input::set_menu_chord(bool on) {
    // Turning the chord on or off drops whatever each port's chord was waiting on.
    if (on != m_menu_chord_on) {
        m_menu_chord_on = on;
        m_menu_chord = {};
    }
}

bool Input::take_menu_chord() {
    bool fired = false;

    // Read every port's chord, so each one's flag is cleared.
    for (MenuChord& chord : m_menu_chord) {
        fired = chord.take_fired() || fired;
    }

    return fired;
}

void Input::hold_back_held() {
    SDL_UpdateGamepads();

    // Whatever the chords were waiting on is dropped.
    for (MenuChord& chord : m_menu_chord) {
        chord.reset();
    }

    // And every gamepad's taps.
    for (Connected& c : m_gamepads) {
        c.tapped = {};  // a tap before this was not the game's either
    }

    // Hold back what each port's gamepad holds now.
    for (int port = 0; port < kPadPorts; ++port) {
        const auto p = static_cast<std::size_t>(port);

        // A port with a gamepad.
        if (SDL_Gamepad* g = gamepad(port)) {
            latch_held(read_gamepad(g), m_bindings[p].tuning.trigger_threshold, m_latch[p]);
        }
    }

    hold_back_keyboard_mouse();
}

void Input::hold_back_moved(const std::array<SDL_Gamepad*, kPadPorts>& was) {
    SDL_UpdateGamepads();

    // Port by port, those that read another gamepad now.
    for (int port = 0; port < kPadPorts; ++port) {
        const auto p = static_cast<std::size_t>(port);

        SDL_Gamepad* const g = gamepad(port);

        // None, or the one it had.
        if (g == nullptr || g == was[p]) {
            continue;
        }

        take_port(port, g);
        latch_held(read_gamepad(g), m_bindings[p].tuning.trigger_threshold, m_latch[p]);

        // Nor is a tap the game has not read yet.
        if (const auto it = find(SDL_GetGamepadID(g)); it != m_gamepads.end()) {
            it->tapped = {};
        }
    }
}

void Input::hold_back_keyboard_mouse() {
    int key_count = 0;

    // Every key held now, when SDL has the keyboard's state.
    if (const bool* state = SDL_GetKeyboardState(&key_count)) {
        std::array<bool, kKeyCount> keys{};

        std::copy_n(state, std::min(static_cast<std::size_t>(key_count), kKeyCount), keys.begin());
        latch_held_keys(keys, m_key_latch);
        latch_held_keys(keys, m_mod_key_latch);
    }

    // And the mouse's buttons.
    m_mouse_latch = static_cast<std::uint32_t>(SDL_GetMouseState(nullptr, nullptr)) & 0x1Fu;
    m_mouse_went_down = 0;
}

void Input::begin_capture() {
    // What is held as it begins does not count until let go: the press that asked for the capture
    // is not what it captures.
    SDL_UpdateGamepads();
    m_capture_held.clear();

    // A tap before the capture is not the game's either.
    for (Connected& c : m_gamepads) {
        c.tapped = {};
    }

    // Note what each gamepad holds as the capture begins.
    for (const Connected& c : m_gamepads) {
        m_capture_held.push_back(
            pressed_inputs(read_gamepad(c.gamepad), m_bindings[0].tuning.trigger_threshold)
        );
    }

    m_captured.reset();
    m_capturing = true;
}

void Input::end_capture() {
    m_capturing = false;
    m_capture_held.clear();
}

void Input::poll_capture() {
    // Only while a capture runs.
    if (m_capturing) {
        SDL_UpdateGamepads();
        capture_step();
    }
}

void Input::capture_step() {
    // A controller came or went: what each holds now is where the capture starts again.
    if (m_capture_held.size() != m_gamepads.size()) {
        begin_capture();
        return;
    }

    // Look for the first input on any gamepad that was not held before; stop once one is found.
    for (std::size_t d = 0; d < m_gamepads.size() && !m_captured; ++d) {
        const std::vector<Binding> now = pressed_inputs(
            read_gamepad(m_gamepads[d].gamepad), m_bindings[0].tuning.trigger_threshold
        );
        std::vector<Binding>& held = m_capture_held[d];

        // The first input pressed now that was not held before is the one captured.
        for (const Binding& b : now) {
            // Not held as the capture began: a new press.
            if (std::find(held.begin(), held.end(), b) == held.end()) {
                m_captured = b;
                break;
            }
        }

        // What was held and is let go counts again when pressed again.
        std::erase_if(held, [&now](const Binding& b) {
            return std::find(now.begin(), now.end(), b) == now.end();
        });
    }
}

std::vector<std::string> Input::controller_ids() const {
    std::vector<std::string> ids;

    ids.reserve(m_devices.size());

    // The ids of the connected controllers, in connection order.
    for (const Device& d : m_devices) {
        ids.push_back(d.id);
    }

    return ids;
}

void Input::assign_players() {
    const std::vector<std::string> ids = controller_ids();
    const Assignment was = m_assignment;

    // Two players keep what they play with; one is given what is there.
    m_assignment =
        m_local_players > 1 ? m_seats.assign(m_players, {ids, m_used}) : assign(m_players, ids);

    // The keyboard moved (a controller came or went, and the keyboard was a fallback): what is held
    // on it waits for its release, so a key held for one player does not press for the other, or
    // press at all the moment a controller leaves.
    if (was.keyboard != m_assignment.keyboard) {
        latch_held_keys(m_last_keys, m_key_latch);

        // From or to player 2: the mods, who play as player 1, wait for the release too.
        if (m_local_players > 1) {
            hold_back_keyboard_mouse();
        }

        // Player 1 has no keyboard or mouse any more: the game shows them a controller's buttons.
        if (second_has_keyboard()) {
            m_switch.gamepad(SDL_GetTicksNS());
        }
    }

    // Each device's player is found again from the new assignment.
    for (Device& d : m_devices) {
        d.player = -1;
    }

    // Mark each player's controller with its player.
    for (int p = 0; p < kPlayers; ++p) {
        const int index = m_assignment.pad[static_cast<std::size_t>(p)];

        // A player with a controller.
        if (index >= 0) {
            m_devices[static_cast<std::size_t>(index)].player = p;
        }
    }

    // Log who has what, when it changed.
    if (!(was == m_assignment)) {
        // One line for each player.
        for (int p = 0; p < kPlayers; ++p) {
            const int index = m_assignment.pad[static_cast<std::size_t>(p)];

            log::info(
                "player {}: {}{}",
                p + 1,
                index >= 0 ? m_devices[static_cast<std::size_t>(index)].name
                           : std::string("no controller"),
                m_assignment.keyboard == p ? " and the keyboard" : ""
            );
        }
    }

    m_devices_changed = true;
}

void Input::set_captured(bool captured) {
    // Raw motion starts with the capture.
    if (captured && !m_km.captured) {
        raw_mouse::start();
        pull_raw_mouse();  // what moved before the capture is not the player's turn
    }

    m_km.captured = captured;
}

void Input::pull_raw_mouse() {
    float dx = 0.0f;
    float dy = 0.0f;

    raw_mouse::take(dx, dy);

    // The raw motion counts only while the mouse is captured and a raw reader runs.
    if (m_km.captured && raw_mouse::active()) {
        m_dx += dx;
        m_dy += dy;

        // A motion that moved goes into the rate too.
        if (dx != 0.0f || dy != 0.0f) {
            m_rate.add(SDL_GetTicksNS(), dx, dy);
        }
    }
}

void Input::mouse_rate(float& vx, float& vy) const {
    m_rate.rate(SDL_GetTicksNS(), vx, vy);
}

void Input::update() {
    pull_raw_mouse();
    const bool keyboard_ours = m_scripted || keyboard_is_ours();
    const std::array<bool, kKeyCount> keys = keys_held_now();

    // The keyboard and mouse for the mods: what is held now, and what went down since the last
    // frame.
    ++m_km.tick;
    m_km.focused = keyboard_ours;

    // Each key: held now, and whether it went down since the last frame. A key held back
    // (hold_back_held) reads as let go until it is let go indeed.
    for (std::size_t k = 0; k < kKeyCount; ++k) {
        const bool down = keys[k];

        m_mod_key_latch[k] = m_mod_key_latch[k] && down;
        const bool held = down && !m_mod_key_latch[k];
        const bool went_down = keyboard_ours && m_went_down[k] != 0 && !m_mod_key_latch[k];

        m_km.keys[k] = static_cast<std::uint8_t>((held ? 1 : 0) | (went_down ? 2 : 0));
    }

    m_went_down.fill(0);
    float mx = 0.0f;
    float my = 0.0f;
    const SDL_MouseButtonFlags buttons = SDL_GetMouseState(&mx, &my);
    const bool mouse_ours = SDL_GetMouseFocus() != nullptr || m_km.captured;

    m_mouse_latch &= static_cast<std::uint32_t>(buttons);  // let go: free again
    m_km.mouse_held = keyboard_ours && mouse_ours
                          ? static_cast<std::uint32_t>(buttons) & 0x1Fu & ~m_mouse_latch
                          : 0u;
    m_km.mouse_pressed = keyboard_ours ? m_mouse_went_down & 0x1Fu & ~m_mouse_latch : 0u;
    m_km.mouse_dx = keyboard_ours ? m_dx : 0.0f;
    m_km.mouse_dy = keyboard_ours ? m_dy : 0.0f;
    m_km.wheel_x = keyboard_ours ? m_wheel_x : 0.0f;
    m_km.wheel_y = keyboard_ours ? m_wheel_y : 0.0f;
    m_mouse_went_down = 0;
    m_dx = m_dy = m_wheel_x = m_wheel_y = 0.0f;

    // The gyro: player 1's gamepad may have changed (another controller picked up).
    if (m_gyro.options().enabled && gamepad(0) != m_gyro_for) {
        choose_gyro();
    }

    // The tick reads it only with the window focused (the built-in keyboard and mouse checks).
    m_gyro.take(m_gyro_yaw, m_gyro_pitch);

    refresh_pads();
    play_rumble();
}

void Input::set_motors(int port, const MotorCommand& command) {
    // A port the game does not have is ignored.
    if (port < 0 || port >= kPadPorts) {
        return;
    }

    m_motors[static_cast<std::size_t>(port)] = {command, SDL_GetTicksNS()};
}

void Input::set_extra_motors(const void* owner, int port, const MotorCommand& command) {
    // No owner to tell the source apart, or a port the game does not have: ignored.
    if (owner == nullptr || port < 0 || port >= kPadPorts) {
        return;
    }

    const Motors motors{command, SDL_GetTicksNS()};

    // An owner's command for a port it has sent before replaces the old one.
    for (ExtraMotors& e : m_extra_motors) {
        // This owner's entry for this port.
        if (e.owner == owner && e.port == port) {
            e.motors = motors;
            return;
        }
    }

    m_extra_motors.push_back({owner, port, motors});
}

void Input::drop_extra_motors(const void* owner) {
    std::erase_if(m_extra_motors, [&](const ExtraMotors& e) {
        return owner == nullptr || e.owner == owner;
    });
}

MotorCommand Input::motors_now(int port) const {
    // A port the game does not have plays nothing.
    if (port < 0 || port >= kPadPorts) {
        return {};
    }

    return motors_at(port, SDL_GetTicksNS());
}

MotorCommand Input::motors_at(int port, std::uint64_t now) const {
    const auto held = [&](const Motors& m) {
        return m.ns != 0 && now - m.ns < kMotorHoldNs ? m.command : MotorCommand{};
    };
    MotorCommand command = held(m_motors[static_cast<std::size_t>(port)]);

    // Every other source's command for this port is mixed in, each motor the stronger.
    for (const ExtraMotors& e : m_extra_motors) {
        // A command for this port.
        if (e.port == port) {
            command = stronger(command, held(e.motors));
        }
    }

    return command;
}

SDL_Haptic* Input::device_vibrator() {
    // The device is opened once; after that the answer is kept.
    if (m_vibrator_tried) {
        return m_vibrator;
    }

    m_vibrator_tried = true;

    // No haptic subsystem: the device has no vibrator to play.
    if (!SDL_InitSubSystem(SDL_INIT_HAPTIC)) {
        log::info("rumble: no haptic devices ({})", SDL_GetError());
        return nullptr;
    }

    // The first haptic device that is not a controller's: a phone's or a tablet's own vibrator.
    int count = 0;
    SDL_HapticID* ids = SDL_GetHaptics(&count);

    // Open each haptic device in turn until one takes rumble.
    for (int i = 0; ids != nullptr && i < count && m_vibrator == nullptr; ++i) {
        SDL_Haptic* h = SDL_OpenHaptic(ids[i]);

        // A device SDL cannot open is skipped.
        if (h == nullptr) {
            continue;
        }

        const char* name = SDL_GetHapticName(h);

        // A device that takes rumble is kept; any other is closed again.
        if (SDL_InitHapticRumble(h)) {
            log::info("rumble: the device's vibrator ({})", name != nullptr ? name : "unnamed");
            m_vibrator = h;
        } else {
            SDL_CloseHaptic(h);
        }
    }

    SDL_free(ids);

    return m_vibrator;
}

void Input::retarget_rumble(
    const std::array<SDL_Gamepad*, kPadPorts>& now_on,
    const std::array<bool, kPadPorts>& vibrator_on
) {
    // Port by port, in order.
    for (std::size_t p = 0; p < m_rumble.size(); ++p) {
        Rumble& r = m_rumble[p];

        // The same device as before: nothing to change.
        if (r.gamepad == now_on[p] && r.vibrator == vibrator_on[p]) {
            continue;
        }

        const bool kept = std::find(now_on.begin(), now_on.end(), r.gamepad) != now_on.end();

        // Stop the old pad, unless another port plays on it now.
        if (r.gamepad != nullptr && !kept) {
            SDL_RumbleGamepad(r.gamepad, 0, 0, 0);
            SDL_RumbleGamepadTriggers(r.gamepad, 0, 0, 0);
        }

        // Stop the phone's vibrator if this port played on it.
        if (r.vibrator && m_vibrator != nullptr) {
            SDL_StopHapticRumble(m_vibrator);
        }

        r = Rumble{};
        r.gamepad = now_on[p];
        r.vibrator = vibrator_on[p];
    }
}

void Input::rumble_gamepad(
    SDL_Gamepad* g, const RumbleOutput& out, const RumbleOutput& sent, bool triggers
) {
    SDL_RumbleGamepad(g, rumble_word(out.low), rumble_word(out.high), kRumbleMs);
    // Only pads with motors in their triggers take it; the others answer false.
    const bool triggers_were = sent.left_trigger > 0.0f || sent.right_trigger > 0.0f;

    // Send to the triggers while asked, or once more to stop them.
    if (triggers || triggers_were) {
        SDL_RumbleGamepadTriggers(
            g, rumble_word(out.left_trigger), rumble_word(out.right_trigger), kRumbleMs
        );
    }
}

bool Input::vibrate(Rumble& r, const RumbleOutput& out, bool renew) {
    // One motor. Sent in steps of 1/8, since each command restarts a phone's vibrator.
    const float strength = std::ceil(std::max(out.low, out.high * 0.8f) * 8.0f) / 8.0f;

    // The same step as last sent, and no renewal due: nothing to send.
    if (strength == r.vibrator_sent && !renew) {
        return false;
    }

    // The phone's vibrator, when it opened.
    if (SDL_Haptic* h = device_vibrator(); h != nullptr) {
        // A strength of 0 stops it; any other plays it.
        if (strength <= 0.0f) {
            SDL_StopHapticRumble(h);
        } else {
            SDL_PlayHapticRumble(h, strength, kRumbleMs);
        }
    }

    r.vibrator_sent = strength;

    return true;
}

void Input::play_rumble() {
    const std::uint64_t now = SDL_GetTicksNS();

    const float seconds =
        m_rumble_ns != 0 ? static_cast<float>(now - m_rumble_ns) / 1'000'000'000.0f : 0.0f;
    m_rumble_ns = now;

    // Where each port plays: its gamepad, or for player 1 on touch controls, the phone. When a
    // port's device changes, it starts from rest and the old pad stops, unless another port
    // uses it now.
    std::array<SDL_Gamepad*, kPadPorts> now_on{};
    std::array<bool, kPadPorts> vibrator_on{};

    // Find where each port plays now.
    for (int port = 0; port < kPadPorts; ++port) {
        const auto p = static_cast<std::size_t>(port);
        const RumbleTuning& tuning = m_bindings[p].tuning.rumble;

        now_on[p] = gamepad(port);
        vibrator_on[p] = now_on[p] == nullptr && port == 0 && tuning.phone && m_touch.visible()
                         && tuning.strength > 0;
    }

    // A port whose device changed stops the old one and starts from rest.
    retarget_rumble(now_on, vibrator_on);

    // Shape each port's command and send what changed.
    for (int port = 0; port < kPadPorts; ++port) {
        const auto p = static_cast<std::size_t>(port);
        const RumbleTuning& tuning = m_bindings[p].tuning.rumble;
        const MotorCommand command = motors_at(port, now);
        Rumble& r = m_rumble[p];
        SDL_Gamepad* g = r.gamepad;
        const bool vibrator = r.vibrator;
        const RumbleOutput out = r.shaper.step(command, seconds, tuning);
        const bool renew = !out.silent() && now - r.sent_ns >= kRumbleRenewNs;

        // Nothing changed enough, and no renewal is due: nothing to send.
        if (!rumble_changed(out, r.sent) && !renew) {
            continue;
        }

        // A gamepad plays both motors, and its triggers when asked or when they were playing.
        if (g != nullptr) {
            rumble_gamepad(g, out, r.sent, tuning.triggers);
        } else if (vibrator && !vibrate(r, out, renew)) {
            // The same step as last sent, and no renewal due: noted, nothing sent.
            r.sent = out;
            continue;
        }

        r.sent = out;
        r.sent_ns = now;
    }
}

void Input::stop_rumble() {
    // Stop every port's motors.
    for (Rumble& r : m_rumble) {
        // Stop the gamepad it played on.
        if (r.gamepad != nullptr) {
            SDL_RumbleGamepad(r.gamepad, 0, 0, 0);
            SDL_RumbleGamepadTriggers(r.gamepad, 0, 0, 0);
        }

        r = Rumble{};
    }

    // And the phone's vibrator.
    if (m_vibrator != nullptr) {
        SDL_StopHapticRumble(m_vibrator);
    }

    m_motors = {};
    m_extra_motors.clear();
}

std::array<bool, kKeyCount> Input::read_keyboard() {
    // The keys as the pad reads them: those held back since the bindings changed read as let go.
    std::array<bool, kKeyCount> held_keys = keys_held_now();

    m_last_keys = held_keys;
    hold_back_keys(held_keys, m_key_latch);

    return held_keys;
}

void Input::show_taps(SDL_Gamepad* g, PadInputs& inputs) {
    // Its taps, if the port opened it.
    if (const auto it = std::find_if(
            m_gamepads.begin(), m_gamepads.end(), [g](const Connected& c) { return c.gamepad == g; }
        );
        it != m_gamepads.end()) {
        // Each button that was tapped is shown held, one read less each time.
        for (std::size_t b = 0; b < it->tapped.size(); ++b) {
            // This button still has reads left.
            if (it->tapped[b] != 0) {
                inputs.buttons[b] = true;
                --it->tapped[b];
            }
        }
    }
}

void Input::take_port(int port, SDL_Gamepad* g) {
    const auto p = static_cast<std::size_t>(port);

    // The gamepad the port has read all along.
    if (m_gates_of[p] == g) {
        return;
    }

    m_gates_of[p] = g;
    m_gates[p] = {};
    m_latch[p] = {};
}

void Input::follow_touch() {
    // One player plays, or player 2 has a keyboard to play on.
    if (m_local_players < 2 || (m_assignment.keyboard == 1 && keyboard_there())) {
        return;
    }

    Pad fingers;

    m_touch.apply(fingers, m_dead_zone);

    // Only a finger that plays counts, not one on the options button.
    if (fingers == Pad{}) {
        return;
    }

    const auto was = port_gamepads();

    // Player 1 plays on the screen and player 2 had nothing: the controller is player 2's.
    if (m_seats.play_on_screen(m_players, m_assignment)) {
        assign_players();
        hold_back_moved(was);
    }
}

void Input::read_port_gamepad(int port, SDL_Gamepad* g, Pad& pad) {
    PadInputs inputs = read_gamepad(g);

    // A press already let go, which the game has not read yet, reads as held.
    show_taps(g, inputs);

    // A pad labelled Nintendo's way (A east), read by its labels: A is PadSouth.
    if (m_bindings[static_cast<std::size_t>(port)].tuning.face_labels
        && SDL_GetGamepadButtonLabel(g, SDL_GAMEPAD_BUTTON_SOUTH) == SDL_GAMEPAD_BUTTON_LABEL_B) {
        swap_face_labels(inputs);
    }

    // A stick's gate is what its own gamepad has shown: another one on the port starts
    // afresh, with nothing held back.
    auto& gates = m_gates[static_cast<std::size_t>(port)];

    take_port(port, g);
    m_last[static_cast<std::size_t>(port)] = inputs;
    hold_back(
        inputs,
        m_bindings[static_cast<std::size_t>(port)].tuning.trigger_threshold,
        m_latch[static_cast<std::size_t>(port)]
    );
    apply_pad(m_bindings[static_cast<std::size_t>(port)], inputs, gates, pad, m_dead_zone);
}

void Input::refresh_pads() {
    // SDL brings the gamepads' state up to date as it reads the events; the events themselves
    // stay queued for the next read of the window's events.
    SDL_UpdateGamepads();
    const std::array<bool, kKeyCount> held_keys = read_keyboard();
    const std::span<const bool> keys(held_keys);

    // A capture in progress reads the gamepads for its press.
    if (m_capturing) {
        capture_step();
    }

    m_touch.idle(SDL_GetTicks());
    follow_touch();

    // Build each port's pad for this frame.
    for (int port = 0; port < kPadPorts; ++port) {
        Pad& pad = m_pads[static_cast<std::size_t>(port)];

        // Fresh state each frame.
        pad = Pad{};

        SDL_Gamepad* g = gamepad(port);
        const bool keyboard_here = m_assignment.keyboard == port;

        pad.connected = port == 0 || g != nullptr || keyboard_here;
        // The controllers stand still while another window has the keyboard, if the player asked.
        // While the controls window captures a press, every pad reads as nothing held.
        const bool read = g != nullptr && !m_capturing
                          && (m_bindings[static_cast<std::size_t>(port)].tuning.background
                              || SDL_GetKeyboardFocus() != nullptr);

        // Read the gamepad, and apply its bindings.
        if (read) {
            read_port_gamepad(port, g, pad);
        } else {
            // Gone, or not read: nothing of it is held, so nothing is held back either.
            m_last[static_cast<std::size_t>(port)] = {};
            m_latch[static_cast<std::size_t>(port)] = {};
        }

        // A mod that took the keyboard presses pad 0 only: as player 2 the keys keep the table.
        // While the game types (set_typing()) the keys type, and press no button.
        if (keyboard_here && (m_keyboard_table || port != 0) && !m_capturing && !m_typing) {
            apply_keys(m_bindings[static_cast<std::size_t>(port)], keys, pad);
        }

        // The on-screen pad plays as player 1.
        if (port == 0) {
            m_touch.apply(pad, m_dead_zone);
        }

        // Start and Select pressed together go to the menu, not to the game.
        if (m_menu_chord_on) {
            pad.buttons =
                m_menu_chord[static_cast<std::size_t>(port)].filter(pad.buttons, SDL_GetTicksNS());
        }
    }
}

}  // namespace openrac::platform
