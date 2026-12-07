// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "platform/bindings.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <utility>

#include "common/log.h"
#include "openrac/keys.h"

namespace openrac::platform {
namespace {

// The pad's own names, the port's: the SDK's table (keys.h) names keys and the mouse only, and a
// mod reading a keybind setting cannot use a pad input, so these are not added to it.
struct PadName {
    const char* name;
    SDL_GamepadButton button;  // INVALID for an axis
    SDL_GamepadAxis axis;      // INVALID for a button
    int sign;                  // a stick's direction: -1 left or up, +1 right or down; 0 a trigger
};

constexpr SDL_GamepadButton kNoButton = SDL_GAMEPAD_BUTTON_INVALID;
constexpr SDL_GamepadAxis kNoAxis = SDL_GAMEPAD_AXIS_INVALID;

// By position, as the port's own table is: PadSouth is Cross on a DualShock and A on an Xbox pad.
constexpr PadName kPadNames[] = {
    {"PadSouth", SDL_GAMEPAD_BUTTON_SOUTH, kNoAxis, 0},
    {"PadEast", SDL_GAMEPAD_BUTTON_EAST, kNoAxis, 0},
    {"PadWest", SDL_GAMEPAD_BUTTON_WEST, kNoAxis, 0},
    {"PadNorth", SDL_GAMEPAD_BUTTON_NORTH, kNoAxis, 0},
    {"PadBack", SDL_GAMEPAD_BUTTON_BACK, kNoAxis, 0},
    {"PadGuide", SDL_GAMEPAD_BUTTON_GUIDE, kNoAxis, 0},
    {"PadStart", SDL_GAMEPAD_BUTTON_START, kNoAxis, 0},
    {"PadLeftStick", SDL_GAMEPAD_BUTTON_LEFT_STICK, kNoAxis, 0},
    {"PadRightStick", SDL_GAMEPAD_BUTTON_RIGHT_STICK, kNoAxis, 0},
    {"PadLeftShoulder", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kNoAxis, 0},
    {"PadRightShoulder", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kNoAxis, 0},
    {"PadDpadUp", SDL_GAMEPAD_BUTTON_DPAD_UP, kNoAxis, 0},
    {"PadDpadDown", SDL_GAMEPAD_BUTTON_DPAD_DOWN, kNoAxis, 0},
    {"PadDpadLeft", SDL_GAMEPAD_BUTTON_DPAD_LEFT, kNoAxis, 0},
    {"PadDpadRight", SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kNoAxis, 0},
    {"PadMisc1", SDL_GAMEPAD_BUTTON_MISC1, kNoAxis, 0},
    {"PadRightPaddle1", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, kNoAxis, 0},
    {"PadLeftPaddle1", SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, kNoAxis, 0},
    {"PadRightPaddle2", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, kNoAxis, 0},
    {"PadLeftPaddle2", SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, kNoAxis, 0},
    {"PadTouchpad", SDL_GAMEPAD_BUTTON_TOUCHPAD, kNoAxis, 0},
    {"PadMisc2", SDL_GAMEPAD_BUTTON_MISC2, kNoAxis, 0},
    {"PadMisc3", SDL_GAMEPAD_BUTTON_MISC3, kNoAxis, 0},
    {"PadMisc4", SDL_GAMEPAD_BUTTON_MISC4, kNoAxis, 0},
    {"PadMisc5", SDL_GAMEPAD_BUTTON_MISC5, kNoAxis, 0},
    {"PadMisc6", SDL_GAMEPAD_BUTTON_MISC6, kNoAxis, 0},
    {"PadLeftTrigger", kNoButton, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0},
    {"PadRightTrigger", kNoButton, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0},
    {"PadLeftStickUp", kNoButton, SDL_GAMEPAD_AXIS_LEFTY, -1},
    {"PadLeftStickDown", kNoButton, SDL_GAMEPAD_AXIS_LEFTY, 1},
    {"PadLeftStickLeft", kNoButton, SDL_GAMEPAD_AXIS_LEFTX, -1},
    {"PadLeftStickRight", kNoButton, SDL_GAMEPAD_AXIS_LEFTX, 1},
    {"PadRightStickUp", kNoButton, SDL_GAMEPAD_AXIS_RIGHTY, -1},
    {"PadRightStickDown", kNoButton, SDL_GAMEPAD_AXIS_RIGHTY, 1},
    {"PadRightStickLeft", kNoButton, SDL_GAMEPAD_AXIS_RIGHTX, -1},
    {"PadRightStickRight", kNoButton, SDL_GAMEPAD_AXIS_RIGHTX, 1},
};

// The binding a row of kPadNames names.
Binding binding_of(const PadName& pad) {
    // A row with a button is a button; the rest are axes.
    if (pad.button != kNoButton) {
        return {Binding::Kind::PadButton, static_cast<int>(pad.button), 0};
    }

    // An axis with no direction is a trigger, which only goes one way.
    if (pad.sign == 0) {
        return {Binding::Kind::PadTrigger, static_cast<int>(pad.axis), 0};
    }

    return {Binding::Kind::PadAxis, static_cast<int>(pad.axis), pad.sign};
}

// ---- The port's defaults ----------------------------------------------------------------------
//
// The tables the port has always had, which a target with no binding of that kind keeps. Keys are
// by position, whatever the layout; pad buttons by position too, so the bottom face button is
// Cross on any controller. Each stick's direction is the gamepad's own stick's.

struct DefaultKey {
    SDL_Scancode key;
    Button button;
};

constexpr DefaultKey kDefaultKeys[] = {
    {SDL_SCANCODE_UP, Button::Up},
    {SDL_SCANCODE_DOWN, Button::Down},
    {SDL_SCANCODE_LEFT, Button::Left},
    {SDL_SCANCODE_RIGHT, Button::Right},
    {SDL_SCANCODE_SPACE, Button::Cross},
    {SDL_SCANCODE_F, Button::Square},
    {SDL_SCANCODE_E, Button::Circle},
    {SDL_SCANCODE_R, Button::Triangle},
    {SDL_SCANCODE_LSHIFT, Button::L1},
    {SDL_SCANCODE_Q, Button::R1},
    {SDL_SCANCODE_1, Button::L2},
    {SDL_SCANCODE_3, Button::R2},
    {SDL_SCANCODE_C, Button::L3},
    {SDL_SCANCODE_V, Button::R3},
    {SDL_SCANCODE_RETURN, Button::Start},
    {SDL_SCANCODE_BACKSPACE, Button::Select},
};

constexpr int button_target(Button button) {
    return std::countr_zero(static_cast<unsigned>(button));
}

constexpr int stick_target(Target target) {
    return static_cast<int>(target);
}

struct DefaultPad {
    const char* name;  // in kPadNames
    int target;
};

constexpr DefaultPad kDefaultPads[] = {
    {"PadSouth", button_target(Button::Cross)},
    {"PadEast", button_target(Button::Circle)},
    {"PadWest", button_target(Button::Square)},
    {"PadNorth", button_target(Button::Triangle)},
    {"PadBack", button_target(Button::Select)},
    {"PadStart", button_target(Button::Start)},
    {"PadLeftStick", button_target(Button::L3)},
    {"PadRightStick", button_target(Button::R3)},
    {"PadLeftShoulder", button_target(Button::L1)},
    {"PadRightShoulder", button_target(Button::R1)},
    {"PadDpadUp", button_target(Button::Up)},
    {"PadDpadDown", button_target(Button::Down)},
    {"PadDpadLeft", button_target(Button::Left)},
    {"PadDpadRight", button_target(Button::Right)},
    {"PadLeftTrigger", button_target(Button::L2)},
    {"PadRightTrigger", button_target(Button::R2)},
    {"PadLeftStickUp", stick_target(Target::LeftStickUp)},
    {"PadLeftStickDown", stick_target(Target::LeftStickDown)},
    {"PadLeftStickLeft", stick_target(Target::LeftStickLeft)},
    {"PadLeftStickRight", stick_target(Target::LeftStickRight)},
    {"PadRightStickUp", stick_target(Target::RightStickUp)},
    {"PadRightStickDown", stick_target(Target::RightStickDown)},
    {"PadRightStickLeft", stick_target(Target::RightStickLeft)},
    {"PadRightStickRight", stick_target(Target::RightStickRight)},
};

// A settings key per target, in the order the launcher shows them.
struct TargetKey {
    const char* key;
    int target;
};

constexpr TargetKey kTargetKeys[] = {
    {"bind_cross", button_target(Button::Cross)},
    {"bind_circle", button_target(Button::Circle)},
    {"bind_square", button_target(Button::Square)},
    {"bind_triangle", button_target(Button::Triangle)},
    {"bind_l1", button_target(Button::L1)},
    {"bind_r1", button_target(Button::R1)},
    {"bind_l2", button_target(Button::L2)},
    {"bind_r2", button_target(Button::R2)},
    {"bind_l3", button_target(Button::L3)},
    {"bind_r3", button_target(Button::R3)},
    {"bind_start", button_target(Button::Start)},
    {"bind_select", button_target(Button::Select)},
    {"bind_up", button_target(Button::Up)},
    {"bind_down", button_target(Button::Down)},
    {"bind_left", button_target(Button::Left)},
    {"bind_right", button_target(Button::Right)},
    {"bind_lstick_up", stick_target(Target::LeftStickUp)},
    {"bind_lstick_down", stick_target(Target::LeftStickDown)},
    {"bind_lstick_left", stick_target(Target::LeftStickLeft)},
    {"bind_lstick_right", stick_target(Target::LeftStickRight)},
    {"bind_rstick_up", stick_target(Target::RightStickUp)},
    {"bind_rstick_down", stick_target(Target::RightStickDown)},
    {"bind_rstick_left", stick_target(Target::RightStickLeft)},
    {"bind_rstick_right", stick_target(Target::RightStickRight)},
};

static_assert(std::size(kTargetKeys) == kTargetCount);

std::string_view trimmed(std::string_view s) {
    // Settings values may carry spaces around them; drop those at the front.
    while (!s.empty() && s.front() == ' ') {
        s.remove_prefix(1);
    }

    // And those at the back.
    while (!s.empty() && s.back() == ' ') {
        s.remove_suffix(1);
    }

    return s;
}

bool is_pad(const Binding& b) {
    return b.kind == Binding::Kind::PadButton || b.kind == Binding::Kind::PadTrigger
           || b.kind == Binding::Kind::PadAxis;
}

// One name of a value read, a pad chord ("A+B") or a single name: Kind::None, reported, for one
// that is not a key or pad input the port knows, or a chord that is not of two pad inputs.
PadChord read_name(std::string_view key, std::string_view value, std::string_view name) {
    const std::size_t plus = name.find('+');

    // No plus: a single key or pad input.
    if (plus == std::string_view::npos) {
        PadChord one{parse_binding(name), {}};

        // An unknown name leaves this name out, so the target keeps its default.
        if (one.input.kind == Binding::Kind::None) {
            log::warn(
                "{} = {}: {} is not a key or pad input the port knows; the default is used",
                key,
                value,
                std::string(name)
            );
        }

        return one;
    }

    const Binding with = parse_binding(trimmed(name.substr(0, plus)));
    const Binding input = parse_binding(trimmed(name.substr(plus + 1)));

    // A chord is two different pad inputs; a key cannot be part of one.
    if (!is_pad(with) || !is_pad(input) || with == input) {
        log::warn(
            "{} = {}: {} is not a chord of two pad inputs; it is left out",
            key,
            value,
            std::string(name)
        );
        return {};
    }

    return {input, with};
}

bool key(std::span<const bool> keys, SDL_Scancode code) {
    const auto index = static_cast<std::size_t>(code);

    return index < keys.size() && keys[index];
}

// -1, 0 or +1 from two opposite keys.
int key_axis(std::span<const bool> keys, SDL_Scancode negative, SDL_Scancode positive) {
    return (key(keys, positive) ? 1 : 0) - (key(keys, negative) ? 1 : 0);
}

// One gamepad as apply_pad reads it: its sticks, tuned and shaped (left x, left y, right x, right
// y, -1..1, which is SDL's order of the axes, so a stick's direction finds its axis by its number),
// and how far a trigger goes before it holds a button.
struct Reading {
    std::array<float, 4> sticks{};
    std::uint8_t threshold = 0x20;
};

static_assert(SDL_GAMEPAD_AXIS_LEFTX == 0 && SDL_GAMEPAD_AXIS_LEFTY == 1);
static_assert(SDL_GAMEPAD_AXIS_RIGHTX == 2 && SDL_GAMEPAD_AXIS_RIGHTY == 3);

// What one gamepad gives for a pad input, 0 to 1: a button 0 or 1, a trigger its travel, a stick's
// direction how far the stick is pushed that way.
float amount(const Binding& b, const PadInputs& inputs, const Reading& reading) {
    // Each kind of pad input moves its own way.
    switch (b.kind) {
        case Binding::Kind::PadButton:
            return inputs.buttons[static_cast<std::size_t>(b.value)] ? 1.0f : 0.0f;
        case Binding::Kind::PadTrigger:
            return std::clamp(
                static_cast<float>(inputs.axes[static_cast<std::size_t>(b.value)]) / 32767.0f,
                0.0f,
                1.0f
            );
        case Binding::Kind::PadAxis:
            return std::max(
                0.0f, static_cast<float>(b.sign) * reading.sticks[static_cast<std::size_t>(b.value)]
            );
        case Binding::Kind::Key:
        case Binding::Kind::None:
            break;
    }

    return 0.0f;
}

// Says whether a pad input counts as held: a button pressed, a trigger past an eighth of its
// travel, a stick past half way.
bool held(const Binding& b, const PadInputs& inputs, const Reading& reading) {
    // Each kind has its own point at which it counts as pressed.
    switch (b.kind) {
        case Binding::Kind::PadButton:
            return inputs.buttons[static_cast<std::size_t>(b.value)];
        case Binding::Kind::PadTrigger:
            return trigger_byte(inputs.axes[static_cast<std::size_t>(b.value)])
                   >= reading.threshold;
        case Binding::Kind::PadAxis:
            return amount(b, inputs, reading) >= kStickPress;
        case Binding::Kind::Key:
        case Binding::Kind::None:
            break;
    }

    return false;
}

// The pressure a held pad input gives a button: a button's is full, a trigger's or a stick's
// follows how far it is pushed.
int pressure_of(const Binding& b, const PadInputs& inputs, const Reading& reading) {
    // A digital button has no travel, so it always gives full pressure.
    if (b.kind == Binding::Kind::PadButton) {
        return 0xFF;
    }

    return trigger_byte(
        static_cast<std::int16_t>(std::lround(amount(b, inputs, reading) * 32767.0f))
    );
}

// One pad_* key's place in PadTuning: an int in a range, or a switch.
struct TuningKey {
    const char* key;
    int low;
    int high;
    int StickTuning::* stick_int;  // with `stick`, one of a stick's numbers
    bool StickTuning::* stick_bool;
    int stick;  // 0 left, 1 right, -1 not a stick's
};

constexpr TuningKey kStickKeys[] = {
    {"pad_left_deadzone", 0, 50, &StickTuning::deadzone, nullptr, 0},
    {"pad_left_outer", 50, 100, &StickTuning::outer, nullptr, 0},
    {"pad_left_sensitivity", 25, 300, &StickTuning::sensitivity, nullptr, 0},
    {"pad_left_invert_x", 0, 1, nullptr, &StickTuning::invert_x, 0},
    {"pad_left_invert_y", 0, 1, nullptr, &StickTuning::invert_y, 0},
    {"pad_right_deadzone", 0, 50, &StickTuning::deadzone, nullptr, 1},
    {"pad_right_outer", 50, 100, &StickTuning::outer, nullptr, 1},
    {"pad_right_sensitivity", 25, 300, &StickTuning::sensitivity, nullptr, 1},
    {"pad_right_invert_x", 0, 1, nullptr, &StickTuning::invert_x, 1},
    {"pad_right_invert_y", 0, 1, nullptr, &StickTuning::invert_y, 1},
};

// A whole number from `low` to `high`, or nothing.
bool read_int(std::string_view value, int low, int high, int& out) {
    value = trimmed(value);
    int number = 0;

    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);

    // Anything left after the number, or a number out of range, is not a value of this key.
    if (error != std::errc{} || end != value.data() + value.size() || number < low
        || number > high) {
        return false;
    }

    out = number;

    return true;
}

// A switch: 1, 0, on, off, true, false, yes, no (as the settings file reads them).
bool read_switch(std::string_view value, bool& out) {
    value = trimmed(value);

    // The words that turn a switch on.
    if (value == "1" || value == "on" || value == "true" || value == "yes") {
        out = true;
        return true;
    }

    // The words that turn it off.
    if (value == "0" || value == "off" || value == "false" || value == "no") {
        out = false;
        return true;
    }

    return false;
}

// The trigger threshold in the file: a percentage of the travel.
int threshold_percent(std::uint8_t threshold) {
    return (static_cast<int>(threshold) * 100 + 127) / 255;
}

// Reads the trigger threshold, a percentage in the file, into `tuning`. False, the setting kept,
// for a value it does not take.
bool read_trigger_threshold(std::string_view value, PadTuning& tuning) {
    int percent = 0;
    const bool good = read_int(value, 1, 100, percent);

    // The file holds a percentage; the pad holds a byte of the trigger's travel, rounded.
    if (good) {
        tuning.trigger_threshold = static_cast<std::uint8_t>((percent * 255 + 50) / 100);
    }

    return good;
}

// Reads one of the controllers' own keys, the stick keys left out. None when `key` is not one;
// else whether `value` was taken (a value it does not take leaves the setting as it was).
std::optional<bool> read_pad_key(std::string_view key, std::string_view value, PadTuning& tuning) {
    // One key per branch.
    if (key == "pad_trigger_threshold") {
        return read_trigger_threshold(value, tuning);
    }

    // Only the two words mean anything; any other value leaves the setting as it was.
    if (key == "pad_face_buttons") {
        const std::string_view v = trimmed(value);
        const bool good = v == "position" || v == "labels";

        // One of the two: taken.
        if (good) {
            tuning.face_labels = v == "labels";
        }

        return good;
    }

    // Only the two styles exist; any other value leaves the setting as it was.
    if (key == "pad_rumble_style") {
        const std::string_view v = trimmed(value);
        const bool good = v == "enhanced" || v == "classic";

        // One of the two: taken.
        if (good) {
            tuning.rumble.style = v == "classic" ? RumbleStyle::Classic : RumbleStyle::Enhanced;
        }

        return good;
    }

    // The pads read while another window has the keyboard.
    if (key == "pad_background") {
        return read_switch(value, tuning.background);
    }

    // The rumble's strength, in percent.
    if (key == "pad_rumble") {
        return read_int(value, 0, 200, tuning.rumble.strength);
    }

    // The triggers' motors.
    if (key == "pad_rumble_triggers") {
        return read_switch(value, tuning.rumble.triggers);
    }

    // The phone's vibrator.
    if (key == "pad_rumble_phone") {
        return read_switch(value, tuning.rumble.phone);
    }

    return std::nullopt;
}

// Reads one of the stick keys (kStickKeys). None when `key` is not one; else whether `value`
// was taken.
std::optional<bool> read_stick_key(
    std::string_view key, std::string_view value, PadTuning& tuning
) {
    std::optional<bool> good;

    // The stick keys are in a table, as each stick has the same five.
    for (const TuningKey& t : kStickKeys) {
        // Not this row's key.
        if (key != t.key) {
            continue;
        }

        StickTuning& stick = tuning.sticks[static_cast<std::size_t>(t.stick)];

        good = t.stick_int != nullptr ? read_int(value, t.low, t.high, stick.*t.stick_int)
                                      : read_switch(value, stick.*t.stick_bool);
    }

    return good;
}

}  // namespace

bool read_tuning(std::string_view key, std::string_view value, PadTuning& tuning) {
    std::optional<bool> read = read_pad_key(key, value, tuning);

    // Not one of the controllers' own keys: maybe a stick key.
    if (!read) {
        read = read_stick_key(key, value, tuning);
    }

    const bool known = read.has_value();
    const bool good = read.value_or(false);

    // One warning per value read: an unknown key, or a value the key does not take.
    if (!known) {
        log::warn("{} = {}: not a setting of the controllers'; it is left out", key, value);
    } else if (!good) {
        log::warn("{} = {}: not a value it takes; the one it had is kept", key, value);
    }

    return known && good;
}

std::map<std::string, std::string, std::less<>> tuning_values(const PadTuning& tuning) {
    std::map<std::string, std::string, std::less<>> out;

    // Each stick key, written as the file reads it back.
    for (const TuningKey& t : kStickKeys) {
        const StickTuning& stick = tuning.sticks[static_cast<std::size_t>(t.stick)];

        // A number, or a switch written as 1 or 0.
        if (t.stick_int != nullptr) {
            out[t.key] = std::to_string(stick.*t.stick_int);
        } else {
            out[t.key] = stick.*t.stick_bool ? "1" : "0";
        }
    }

    out["pad_trigger_threshold"] = std::to_string(threshold_percent(tuning.trigger_threshold));
    out["pad_face_buttons"] = tuning.face_labels ? "labels" : "position";
    out["pad_background"] = tuning.background ? "1" : "0";
    out["pad_rumble"] = std::to_string(tuning.rumble.strength);
    out["pad_rumble_style"] = tuning.rumble.style == RumbleStyle::Classic ? "classic" : "enhanced";
    out["pad_rumble_triggers"] = tuning.rumble.triggers ? "1" : "0";
    out["pad_rumble_phone"] = tuning.rumble.phone ? "1" : "0";

    return out;
}

float tune_stick(float& x, float& y, const StickTuning& tuning) {
    // Inversion comes first, so the dead zone and sensitivity see the stick as the player wants it.
    if (tuning.invert_x) {
        x = -x;
    }

    // The same for the vertical axis.
    if (tuning.invert_y) {
        y = -y;
    }

    // The defaults (no dead zone, full outer edge) leave the stick as it is.
    if (tuning.deadzone != 0 || tuning.outer != 100) {
        // Radial: the stick's direction stays, its length is measured from the dead zone's edge
        // to the outer one.
        const float length = std::sqrt(x * x + y * y);
        const float inner = static_cast<float>(tuning.deadzone) / 100.0f;
        const float outer = std::max(static_cast<float>(tuning.outer) / 100.0f, inner + 0.01f);
        const float scale = length <= inner ? 0.0f : (length - inner) / (outer - inner) / length;

        x = std::clamp(x * scale, -1.0f, 1.0f);
        y = std::clamp(y * scale, -1.0f, 1.0f);
    }

    float past_full = 1.0f;

    // At 100% the stick is not scaled.
    if (tuning.sensitivity != 100) {
        const float scale = static_cast<float>(tuning.sensitivity) / 100.0f;

        past_full = std::max(1.0f, std::fabs(x * scale));
        x = std::clamp(x * scale, -1.0f, 1.0f);
        y = std::clamp(y * scale, -1.0f, 1.0f);
    }

    return past_full;
}

void swap_face_labels(PadInputs& inputs) {
    std::swap(inputs.buttons[SDL_GAMEPAD_BUTTON_SOUTH], inputs.buttons[SDL_GAMEPAD_BUTTON_EAST]);
    std::swap(inputs.buttons[SDL_GAMEPAD_BUTTON_WEST], inputs.buttons[SDL_GAMEPAD_BUTTON_NORTH]);
}

void latch_held(const PadInputs& inputs, std::uint8_t threshold, Latch& latch) {
    // A button held now stays latched until it is let go.
    for (std::size_t b = 0; b < inputs.buttons.size(); ++b) {
        latch.buttons[b] = latch.buttons[b] || inputs.buttons[b];
    }

    // A trigger is latched while it is past the threshold.
    for (const auto axis : {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER}) {
        latch.triggers[axis] = latch.triggers[axis] || trigger_byte(inputs.axes[axis]) >= threshold;
    }
}

void hold_back(PadInputs& inputs, std::uint8_t threshold, Latch& latch) {
    // A latched button stays latched while held, and reads as not pressed until let go.
    for (std::size_t b = 0; b < inputs.buttons.size(); ++b) {
        latch.buttons[b] = latch.buttons[b] && inputs.buttons[b];
        inputs.buttons[b] = inputs.buttons[b] && !latch.buttons[b];
    }

    // A latched trigger stays latched while past the threshold.
    for (const auto axis : {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER}) {
        latch.triggers[axis] = latch.triggers[axis] && trigger_byte(inputs.axes[axis]) >= threshold;

        // A latched trigger reads as not pulled until it is let go.
        if (latch.triggers[axis]) {
            inputs.axes[axis] = 0;
        }
    }
}

void latch_held_keys(std::span<const bool> keys, std::span<bool> latch) {
    // A key held now stays latched until it is let go.
    for (std::size_t k = 0; k < latch.size(); ++k) {
        latch[k] = latch[k] || (k < keys.size() && keys[k]);
    }
}

void hold_back_keys(std::span<bool> keys, std::span<bool> latch) {
    // A latched key stays latched while held, and reads as not pressed until let go.
    for (std::size_t k = 0; k < latch.size(); ++k) {
        const bool held = k < keys.size() && keys[k];

        latch[k] = latch[k] && held;

        // Hide the key from the game while it stays latched.
        if (held && latch[k]) {
            keys[k] = false;
        }
    }
}

bool differ(const Bindings& a, const Bindings& b) {
    // Different tuning is a difference on its own.
    if (!(a.tuning == b.tuning)) {
        return true;
    }

    // Compare each target's bindings; only the used part of each array counts.
    for (std::size_t t = 0; t < a.slots.size(); ++t) {
        const Bindings::Slot& x = a.slots[t];
        const Bindings::Slot& y = b.slots[t];

        // A different count or a different entry in either list.
        if (x.key_count != y.key_count || x.pad_count != y.pad_count
            || !std::equal(x.keys.begin(), x.keys.begin() + x.key_count, y.keys.begin())
            || !std::equal(x.pad.begin(), x.pad.begin() + x.pad_count, y.pad.begin())) {
            return true;
        }
    }

    return false;
}

int target_of(Button button) {
    return button_target(button);
}

Binding parse_binding(std::string_view name) {
    // An empty name is no binding.
    if (name.empty()) {
        return {};
    }

    // The pad's own names come first: they are not in the SDK's table.
    for (const PadName& pad : kPadNames) {
        // The name matches this row.
        if (name == pad.name) {
            return binding_of(pad);
        }
    }

    // The SDK's table names every key, and a name's value there is its HID usage, which is what an
    // SDL scancode is (input.h).
    const int key = openrac_bind_from_name_n(name.data(), name.size());

    // Zero is the table's "no key", and a value past SDL's scancodes cannot be read from the
    // keyboard state.
    if (key > 0 && key < static_cast<int>(SDL_SCANCODE_COUNT)) {
        return {Binding::Kind::Key, key, 0};
    }

    return {};
}

const char* binding_name(const Binding& binding) {
    // A key's name comes from the SDK's table.
    if (binding.kind == Binding::Kind::Key) {
        const char* name = openrac_bind_to_name(binding.value);

        return name != nullptr ? name : "";
    }

    // A pad input's name is the row of kPadNames that makes the same binding.
    for (const PadName& pad : kPadNames) {
        // This row names the binding.
        if (binding_of(pad) == binding) {
            return pad.name;
        }
    }

    return "";
}

int target_of_key(std::string_view key) {
    // Look the settings key up in the targets' table.
    for (const TargetKey& t : kTargetKeys) {
        // This row's key.
        if (key == t.key) {
            return t.target;
        }
    }

    return -1;
}

bool button_of_key(std::string_view key, Button& button) {
    const int target = target_of_key(key);

    // Only the 16 buttons have a Button; a stick's direction has none.
    if (target < 0 || !is_button(target)) {
        return false;
    }

    button = static_cast<Button>(1u << target);

    return true;
}

const char* const* binding_keys() {
    static const auto keys = [] {
        std::array<const char*, kTargetCount + 1> all{};

        // The keys in the targets' order; the last entry stays null to end the list.
        for (int i = 0; i < kTargetCount; ++i) {
            all[static_cast<std::size_t>(i)] = kTargetKeys[i].key;
        }

        all[kTargetCount] = nullptr;
        return all;
    }();

    return keys.data();
}

const char* key_of_target(int target) {
    // Look the target up in the targets' table.
    for (const TargetKey& t : kTargetKeys) {
        // This row's target.
        if (t.target == target) {
            return t.key;
        }
    }

    return "";
}

Bindings default_bindings() {
    Bindings bindings;

    // Each default key goes into its button's slot.
    for (const DefaultKey& d : kDefaultKeys) {
        Bindings::Slot& slot = bindings.slots[static_cast<std::size_t>(button_target(d.button))];

        slot.keys[static_cast<std::size_t>(slot.key_count++)] = d.key;
    }

    // Each default pad input goes into its target's slot, as a single input with no chord.
    for (const DefaultPad& d : kDefaultPads) {
        Bindings::Slot& slot = bindings.slots[static_cast<std::size_t>(d.target)];

        slot.pad[static_cast<std::size_t>(slot.pad_count++)] = PadChord{parse_binding(d.name), {}};
    }

    return bindings;
}

namespace {

// What read_binding has read of a value so far, before it goes into the slot.
struct ReadSlot {
    std::array<SDL_Scancode, kMostOfAKind> keys{};  // the keys named, each once
    std::array<PadChord, kMostOfAKind> pad{};       // the pad inputs and chords named, each once
    int key_count = 0;                              // how many of `keys` are named
    int pad_count = 0;                              // how many of `pad` are named
    bool pad_named = false;  // "PadNone": the pad's kind named, with nothing in it
};

// Adds one `name` of the binding `key` = `value` for `target` to `read`: a key, a pad input or
// chord, or PadNone. A name named before, one past the most a slot holds, and a key for a
// stick's direction (warned) are left out.
void add_binding_name(
    std::string_view key, std::string_view value, std::string_view name, int target, ReadSlot& read
) {
    read.pad_named = read.pad_named || name == kPadNone;
    const PadChord input =
        name.empty() || name == kPadNone ? PadChord{} : read_name(key, value, name);

    // A stick's direction has an amount, which a key cannot give.
    if (input.input.kind == Binding::Kind::Key && !is_button(target)) {
        log::warn(
            "{} = {}: a stick's direction takes pad inputs only; {} is left out",
            key,
            value,
            std::string(name)
        );
    } else if (input.input.kind == Binding::Kind::Key) {
        const auto code = static_cast<SDL_Scancode>(input.input.value);
        const auto end_keys = read.keys.begin() + read.key_count;

        // A key named twice is kept once; past the most a slot holds, the rest are left out.
        if (std::find(read.keys.begin(), end_keys, code) == end_keys
            && read.key_count < kMostOfAKind) {
            read.keys[static_cast<std::size_t>(read.key_count++)] = code;
        }
    } else if (input.input.kind != Binding::Kind::None) {
        const auto end_pad = read.pad.begin() + read.pad_count;

        // A pad input or chord named twice is kept once; past the most a slot holds, the rest
        // are left out.
        if (std::find(read.pad.begin(), end_pad, input) == end_pad
            && read.pad_count < kMostOfAKind) {
            read.pad[static_cast<std::size_t>(read.pad_count++)] = input;
        }
    }
}

}  // namespace

void read_binding(std::string_view key, std::string_view value, int target, Bindings::Slot& slot) {
    // The "unbound" word clears both kinds, so the target has nothing.
    if (trimmed(value) == kUnbound) {
        slot = Bindings::Slot{};
        return;
    }

    ReadSlot read;

    // Read each comma-separated name; the loop ends after the last name, which has no comma.
    for (std::size_t at = 0; at <= value.size();) {
        const std::size_t comma = value.find(',', at);
        const std::size_t end = comma == std::string_view::npos ? value.size() : comma;

        add_binding_name(key, value, trimmed(value.substr(at, end - at)), target, read);

        // The last name read.
        if (comma == std::string_view::npos) {
            break;
        }

        at = comma + 1;
    }

    // Nothing of a kind: that kind keeps what it had, so a cleared binding can never leave a
    // player unable to pause.
    if (read.key_count > 0) {
        slot.keys = read.keys;
        slot.key_count = read.key_count;
    }

    // PadNone names the pad's kind with nothing in it, so it clears the pad inputs.
    if (read.pad_count > 0 || read.pad_named) {
        slot.pad = read.pad;
        slot.pad_count = read.pad_count;
    }
}

std::string binding_value(const Bindings::Slot& slot) {
    std::string out;

    const auto add = [&out](const std::string& name) {
        // Names after the first are separated by commas.
        if (!out.empty()) {
            out += ',';
        }

        out += name;
    };

    // The keys first, by name.
    for (int k = 0; k < slot.key_count; ++k) {
        const int code = static_cast<int>(slot.keys[static_cast<std::size_t>(k)]);

        add(binding_name({Binding::Kind::Key, code, 0}));
    }

    // Then the pad inputs; a chord is written as its two names joined by a plus.
    for (int p = 0; p < slot.pad_count; ++p) {
        const PadChord& chord = slot.pad[static_cast<std::size_t>(p)];
        std::string name = binding_name(chord.input);

        // A chord: the input held with it goes first.
        if (chord.with.kind != Binding::Kind::None) {
            name.insert(0, 1, '+');
            name.insert(0, binding_name(chord.with));
        }

        add(name);
    }

    // Keys with no pad input write PadNone, as keys alone would leave the pad's default in place
    // when read back.
    if (slot.pad_count == 0 && slot.key_count > 0) {
        add(std::string(kPadNone));  // the keys stay; no pad input does
    }

    return out.empty() ? std::string(kUnbound) : out;
}

std::string player_prefix(int player) {
    return "p" + std::to_string(player + 1) + ".";
}

namespace {

// Lays one key of a layer's file (`key` without the player's prefix) over `out`: a binding key
// replaces the kinds its value names, a tuning key sets that setting. What it set is noted in
// `found` as `layer`'s; a key that is neither, or a tuning value not taken, sets nothing.
void lay_key(
    std::string_view key, std::string_view value, Layer layer, Bindings& out, Origins& found
) {
    const int target = target_of_key(key);

    // A binding key replaces the kinds its value names; a tuning key sets that setting.
    if (target >= 0) {
        // Read into an empty slot whose counts say "not named": what the value names comes
        // back with a count, and replaces that kind.
        Bindings::Slot read;

        read.key_count = -1;
        read.pad_count = -1;
        read_binding(key, value, target, read);
        Bindings::Slot& slot = out.slots[static_cast<std::size_t>(target)];
        const auto t = static_cast<std::size_t>(target);

        // The value named keys, so they replace the slot's keys.
        if (read.key_count >= 0) {
            slot.keys = read.keys;
            slot.key_count = read.key_count;
            found.keys[t] = layer;
        }

        // The value named pad inputs, so they replace the slot's pad inputs.
        if (read.pad_count >= 0) {
            slot.pad = read.pad;
            slot.pad_count = read.pad_count;
            found.pad[t] = layer;
        }
    } else if (key.starts_with(kTuningPrefix) && read_tuning(key, value, out.tuning)) {
        found.tuning[std::string(key)] = layer;
    }
}

}  // namespace

Bindings compile_layers(
    const BindingValues* global, const BindingValues* game, Origins* origins, int player
) {
    Bindings out = default_bindings();
    Origins found;
    const std::string own = player >= 0 ? player_prefix(player) : std::string();

    struct Read {
        const BindingValues* values;
        Layer layer;
        bool players;  // the player's own keys (own...), else those for every player
    };

    const Read layers[] = {
        {global, Layer::Global, false},
        {global, Layer::GlobalPlayer, true},
        {game, Layer::Game, false},
        {game, Layer::GamePlayer, true},
    };

    // Each layer in order, so a later one replaces what an earlier one set.
    for (const auto& [values, layer, players] : layers) {
        // A layer with no file, or a player's layer when no player is asked for, has nothing to
        // add.
        if (values == nullptr || (players && own.empty())) {
            continue;
        }

        // Each key of the layer's file.
        for (const auto& [full_key, value] : *values) {
            // Another player's key, or (in the player's layer) a key for every player: not this
            // one.
            if (players != std::string_view(full_key).starts_with(own) && !own.empty()) {
                continue;
            }

            const std::string_view key = players ? std::string_view(full_key).substr(own.size())
                                                 : std::string_view(full_key);
            lay_key(key, value, layer, out, found);
        }
    }

    // The caller wants to know which layer set each binding.
    if (origins != nullptr) {
        *origins = std::move(found);
    }

    return out;
}

Bindings compile_bindings(const BindingValues& bindings) {
    return compile_layers(nullptr, &bindings);
}

void apply_keys(const Bindings& bindings, std::span<const bool> keys, Pad& pad) {
    // The first 16 targets are the buttons; a key cannot push a stick's direction.
    for (int target = 0; target < 16; ++target) {
        const Bindings::Slot& slot = bindings.slots[static_cast<std::size_t>(target)];

        // Any of the slot's keys held presses the button.
        for (int k = 0; k < slot.key_count; ++k) {
            // One key held is enough.
            if (key(keys, slot.keys[static_cast<std::size_t>(k)])) {
                pad.set(static_cast<Button>(1u << target), true);
                break;
            }
        }
    }

    // Escape pauses, as Start does, whatever Start is bound to: a player must always be able to
    // reach the menu, and never lose a level's progress to a key.
    if (key(keys, SDL_SCANCODE_ESCAPE)) {
        pad.set(Button::Start, true);
    }

    const int lx = key_axis(keys, SDL_SCANCODE_A, SDL_SCANCODE_D);
    const int ly = key_axis(keys, SDL_SCANCODE_W, SDL_SCANCODE_S);
    const int rx = key_axis(keys, SDL_SCANCODE_J, SDL_SCANCODE_L);
    const int ry = key_axis(keys, SDL_SCANCODE_I, SDL_SCANCODE_K);

    // A stick moves only while a key of its pair is held, so an idle pair leaves the stick as it
    // was.
    if (lx != 0) {
        pad.left_x = key_stick_byte(lx);
    }

    // The same for the left stick's vertical axis.
    if (ly != 0) {
        pad.left_y = key_stick_byte(ly);
    }

    // The same for the right stick, which also turns the camera.
    if (rx != 0) {
        pad.right_x = key_stick_byte(rx);
        pad.camera_speed = 1.0f;  // keys turn at normal speed
    }

    // The same for the right stick's vertical axis.
    if (ry != 0) {
        pad.right_y = key_stick_byte(ry);
    }
}

namespace {

// The pad inputs the chords held this frame take: as many as a slot holds, for every target.
using TakenInputs = std::array<Binding, static_cast<std::size_t>(kTargetCount* kMostOfAKind)>;

// Puts into `taken` the input of each chord of `bindings` whose two inputs are both held, as
// `inputs` and `reading` give them. Returns how many it put.
std::size_t held_chords(
    const Bindings& bindings, const PadInputs& inputs, const Reading& reading, TakenInputs& taken
) {
    std::size_t taken_count = 0;

    // Find each chord held this frame.
    for (const Bindings::Slot& slot : bindings.slots) {
        // Each pad input of the slot.
        for (int p = 0; p < slot.pad_count; ++p) {
            const PadChord& chord = slot.pad[static_cast<std::size_t>(p)];

            // A chord counts only when both its inputs are held.
            if (chord.with.kind != Binding::Kind::None && held(chord.with, inputs, reading)
                && held(chord.input, inputs, reading)) {
                taken[taken_count++] = chord.input;
            }
        }
    }

    return taken_count;
}

// How far one target's `slot` is pushed (0 to 1): the most any of its pad inputs gives, as
// `inputs` and `reading` give them. A chord whose other input is up gives nothing, nor does a
// lone input in `taken` (a held chord took it). `pressure` is raised to the most pressure of
// the inputs that count as held.
float target_push(
    const Bindings::Slot& slot,
    const PadInputs& inputs,
    const Reading& reading,
    std::span<const Binding> taken,
    int& pressure
) {
    float most = 0.0f;

    // Each pad input or chord bound to this target.
    for (int p = 0; p < slot.pad_count; ++p) {
        const PadChord& chord = slot.pad[static_cast<std::size_t>(p)];

        const bool chord_off =
            chord.with.kind != Binding::Kind::None && !held(chord.with, inputs, reading);
        const bool lone_taken =
            chord.with.kind == Binding::Kind::None
            && std::find(taken.begin(), taken.end(), chord.input) != taken.end();

        // A chord whose other input is up gives nothing, nor does a lone input a chord took.
        if (chord_off || lone_taken) {
            continue;
        }

        most = std::max(most, amount(chord.input, inputs, reading));

        // The pressure comes only from inputs that count as held.
        if (held(chord.input, inputs, reading)) {
            pressure = std::max(pressure, pressure_of(chord.input, inputs, reading));
        }
    }

    return most;
}

// Sets `reading`'s trigger threshold from `bindings` and reads the gamepad's own sticks from
// `inputs` into it: each tuned first (the player's
// dead zone, sensitivity and inversion, from `bindings`), then shaped through its gate in
// `gates`. Returns the right stick's speed past full travel (1 for none), which only the camera
// uses.
float read_sticks(
    const Bindings& bindings,
    const PadInputs& inputs,
    std::array<StickGate, 2>& gates,
    Reading& reading
) {
    reading.threshold = bindings.tuning.trigger_threshold;
    float right_past_full = 1.0f;

    // The left stick, then the right.
    for (std::size_t s = 0; s < 2; ++s) {
        float& x = reading.sticks[2 * s];
        float& y = reading.sticks[2 * s + 1];

        x = static_cast<float>(inputs.axes[2 * s]) / 32768.0f;
        y = static_cast<float>(inputs.axes[2 * s + 1]) / 32768.0f;
        const float past_full = tune_stick(x, y, bindings.tuning.sticks[s]);

        // Only the right stick turns the camera, so only its speed past full travel is kept.
        if (s == 1) {
            right_past_full = past_full;
        }

        shape_stick(x, y, gates[s]);
    }

    return right_past_full;
}

// Sets `pad`'s sticks from each target's `push` (0 to 1): each axis is how far it is pushed one
// way less how far the other, through `dead_zone`.
void sticks_from_push(
    const std::array<float, kTargetCount>& push, const StickDeadZone& dead_zone, Pad& pad
) {
    const auto axis = [&push](Target negative, Target positive) {
        return push[static_cast<std::size_t>(positive)] - push[static_cast<std::size_t>(negative)];
    };
    stick_pair_bytes(
        axis(Target::LeftStickLeft, Target::LeftStickRight),
        axis(Target::LeftStickUp, Target::LeftStickDown),
        dead_zone,
        pad.left_x,
        pad.left_y
    );
    stick_pair_bytes(
        axis(Target::RightStickLeft, Target::RightStickRight),
        axis(Target::RightStickUp, Target::RightStickDown),
        dead_zone,
        pad.right_x,
        pad.right_y
    );
}

// Turns the camera faster (`pad`'s camera_speed to `right_past_full`, the right stick's speed
// past full travel) when the right stick, at `x` on its x axis, is pushed to the edge, its own
// axis alone is bound to that direction, and nothing (`push`, each target's) pushes the other
// way.
void faster_camera(
    const Bindings& bindings,
    float x,
    const std::array<float, kTargetCount>& push,
    float right_past_full,
    Pad& pad
) {
    const int sign = x > 0.0f ? 1 : -1;
    const Target toward = sign > 0 ? Target::RightStickRight : Target::RightStickLeft;
    const Target away = sign > 0 ? Target::RightStickLeft : Target::RightStickRight;
    const Bindings::Slot& slot = bindings.slots[static_cast<std::size_t>(toward)];
    const Binding own{Binding::Kind::PadAxis, SDL_GAMEPAD_AXIS_RIGHTX, sign};
    bool bound = false;

    // Whether the right stick's own axis, alone, is bound to the direction it is pushed.
    for (int p = 0; p < slot.pad_count; ++p) {
        const PadChord& chord = slot.pad[static_cast<std::size_t>(p)];

        bound = bound || (chord.input == own && chord.with.kind == Binding::Kind::None);
    }

    // Pushed to the edge with nothing pushing the other way, the stick turns the camera faster.
    if (bound && std::fabs(x) >= 1.0f && push[static_cast<std::size_t>(away)] == 0.0f) {
        pad.camera_speed = right_past_full;
    }
}

}  // namespace

void apply_pad(
    const Bindings& bindings,
    const PadInputs& inputs,
    std::array<StickGate, 2>& gates,
    Pad& pad,
    const StickDeadZone& dead_zone
) {
    // The gamepad's own sticks, squared as the DualShock 2's (pad.h): a round stick pushed to a
    // diagonal runs. Everything below reads them from here.
    // Each is tuned first (the player's dead zone, sensitivity and inversion), then shaped.
    Reading reading;
    const float right_past_full = read_sticks(bindings, inputs, gates, reading);

    // A chord held takes its input away from that input's own bindings this frame: with L1+Cross
    // bound to Select, L1 and Cross pressed together are Select and L1, not Cross as well.
    TakenInputs taken{};
    const std::size_t taken_count = held_chords(bindings, inputs, reading, taken);
    // How far each target is pushed (0 to 1); a button held is pressed now.
    std::array<float, kTargetCount> push{};

    // Each target takes the most any of its pad inputs gives.
    for (int target = 0; target < kTargetCount; ++target) {
        const Bindings::Slot& slot = bindings.slots[static_cast<std::size_t>(target)];
        int pressure = -1;

        const float most =
            target_push(slot, inputs, reading, {taken.data(), taken_count}, pressure);

        push[static_cast<std::size_t>(target)] = most;

        // A stick's direction has no button; its push goes to the stick below.
        if (is_button(target) && pressure >= 0) {
            pad.set(static_cast<Button>(1u << target), true, static_cast<std::uint8_t>(pressure));
        }
    }

    // Each stick's axis: how far it is pushed one way less how far the other.
    sticks_from_push(push, dead_zone, pad);

    // Faster camera only for the right stick itself, pushed all the way, with default binding.
    if (right_past_full > 1.0f) {
        faster_camera(
            bindings, reading.sticks[SDL_GAMEPAD_AXIS_RIGHTX], push, right_past_full, pad
        );
    }
}

}  // namespace openrac::platform
