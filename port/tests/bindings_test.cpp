// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the player bound each pad button to (platform/bindings.h): the names, what a button
// presses from once a settings file has been read, and the pad pressed from made-up keys and
// gamepads through that table.
#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "platform/bindings.h"
#include "tests/check.h"

namespace {

using openrac::platform::Binding;
using openrac::platform::Bindings;
using openrac::platform::Button;
using openrac::platform::Pad;
using openrac::platform::PadChord;
using openrac::platform::PadInputs;
using openrac::platform::StickGate;

// Returns the bindings the tests below read: what the last compile_bindings gave, the defaults
// before the first.
Bindings& current_bindings() {
    static Bindings bindings = openrac::platform::default_bindings();

    return bindings;
}

// Compiles `bindings`, a settings file's binding keys and values, into the bindings the tests read.
void set_bindings(const std::map<std::string, std::string, std::less<>>& bindings) {
    current_bindings() = openrac::platform::compile_bindings(bindings);
}

// Returns whether `key` presses `button` in the bindings the tests read.
bool has_key(Button button, SDL_Scancode key) {
    const Bindings::Slot& slot = current_bindings().of(button);

    // A button holds a few keys; any of them is a match.
    for (int i = 0; i < slot.key_count; ++i) {
        // This key is the one asked for.
        if (slot.keys[static_cast<std::size_t>(i)] == key) {
            return true;
        }
    }

    return false;
}

// Returns whether the pad input of `kind` and `value` presses `button` in the bindings the tests read.
bool has_pad_input(Button button, Binding::Kind kind, int value) {
    const Bindings::Slot& slot = current_bindings().of(button);

    // A button holds a few pad inputs; any of them is a match.
    for (int i = 0; i < slot.pad_count; ++i) {
        const Binding& b = slot.pad[static_cast<std::size_t>(i)].input;

        // Both the kind and the value have to agree: a button 4 is not an axis 4.
        if (b.kind == kind && b.value == value) {
            return true;
        }
    }

    return false;
}

// Returns whether the gamepad button `pad` presses `button`.
bool has_pad(Button button, SDL_GamepadButton pad) {
    return has_pad_input(button, Binding::Kind::PadButton, static_cast<int>(pad));
}

// Returns whether the trigger on `axis` presses `button`.
bool has_trigger(Button button, SDL_GamepadAxis axis) {
    return has_pad_input(button, Binding::Kind::PadTrigger, static_cast<int>(axis));
}

// The pad as one gamepad presses it through `bindings`, from nothing held.
Pad pad_from(const Bindings& bindings, const PadInputs& inputs) {
    Pad pad;

    pad.connected = true;
    std::array<StickGate, 2> gates{};

    openrac::platform::apply_pad(bindings, inputs, gates, pad);

    return pad;
}

// A key's name comes from the SDK's table, whose value is the HID usage an SDL scancode is; the
// pad's names are the port's own. Anything else is no binding.
void test_names() {
    const Binding w = openrac::platform::parse_binding("KeyW");

    CHECK(w.kind == Binding::Kind::Key);
    CHECK(static_cast<SDL_Scancode>(w.value) == SDL_SCANCODE_W);

    const Binding space = openrac::platform::parse_binding("Space");

    CHECK(space.kind == Binding::Kind::Key);
    CHECK(static_cast<SDL_Scancode>(space.value) == SDL_SCANCODE_SPACE);

    const Binding south = openrac::platform::parse_binding("PadSouth");

    CHECK(south.kind == Binding::Kind::PadButton);
    CHECK(static_cast<SDL_GamepadButton>(south.value) == SDL_GAMEPAD_BUTTON_SOUTH);

    const Binding trigger = openrac::platform::parse_binding("PadLeftTrigger");

    CHECK(trigger.kind == Binding::Kind::PadTrigger);
    CHECK(static_cast<SDL_GamepadAxis>(trigger.value) == SDL_GAMEPAD_AXIS_LEFT_TRIGGER);

    CHECK(openrac::platform::parse_binding("").kind == Binding::Kind::None);
    CHECK(openrac::platform::parse_binding("Key").kind == Binding::Kind::None);
    CHECK(openrac::platform::parse_binding("PadNowhere").kind == Binding::Kind::None);
    // MouseLeft is in the SDK's table, but a pad button is not pressed with the mouse.
    CHECK(openrac::platform::parse_binding("MouseLeft").kind == Binding::Kind::None);

    // Every name reads back as itself.
    CHECK(std::string(openrac::platform::binding_name(w)) == "KeyW");
    CHECK(std::string(openrac::platform::binding_name(south)) == "PadSouth");
    CHECK(std::string(openrac::platform::binding_name(trigger)) == "PadLeftTrigger");
}

// Each of the sixteen buttons' keys names its button, the sticks' eight name their directions,
// and nothing else names either.
void test_keys_name_their_buttons() {
    const char* const* keys = openrac::platform::binding_keys();
    int count = 0;
    int buttons = 0;

    // The list of keys ends with a null name.
    for (; keys[count] != nullptr; ++count) {
        Button button{};

        buttons += openrac::platform::button_of_key(keys[count], button) ? 1 : 0;
        const int target = openrac::platform::target_of_key(keys[count]);

        CHECK(target >= 0);
        CHECK(std::string(openrac::platform::key_of_target(target)) == keys[count]);
    }

    CHECK(count == openrac::platform::kTargetCount);
    CHECK(buttons == 16);
    CHECK(
        openrac::platform::target_of_key("bind_lstick_up")
        == static_cast<int>(openrac::platform::Target::LeftStickUp)
    );
    Button ignored{};

    CHECK(!openrac::platform::button_of_key("bind_nothing", ignored));
    CHECK(!openrac::platform::button_of_key("game_language", ignored));
}

// With no bindings at all, every button is the port's own default.
void test_defaults() {
    set_bindings({});
    CHECK(has_key(Button::Cross, SDL_SCANCODE_SPACE));
    CHECK(has_key(Button::Square, SDL_SCANCODE_F));
    CHECK(has_key(Button::Start, SDL_SCANCODE_RETURN));
    CHECK(has_pad(Button::Cross, SDL_GAMEPAD_BUTTON_SOUTH));
    CHECK(has_pad(Button::Square, SDL_GAMEPAD_BUTTON_WEST));
    CHECK(has_trigger(Button::L2, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
    CHECK(!has_trigger(Button::Cross, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
}

// A binding replaces the default of its own kind only, and an empty one keeps both: a cleared
// binding can never leave a player unable to pause.
void test_a_binding_replaces_its_own_kind() {
    set_bindings({
        {"bind_cross", "KeyJ"},            // the key only: the pad keeps PadSouth
        {"bind_square", "PadNorth"},       // the pad only: the key keeps F
        {"bind_circle", "KeyK, PadEast"},  // both, spaces around a name allowed
        {"bind_start", ""},                // nothing: both defaults stay
        {"bind_triangle", "KeyNowhere"},   // no name of either table: both defaults stay
    });

    CHECK(has_key(Button::Cross, SDL_SCANCODE_J));
    CHECK(!has_key(Button::Cross, SDL_SCANCODE_SPACE));
    CHECK(has_pad(Button::Cross, SDL_GAMEPAD_BUTTON_SOUTH));

    CHECK(has_pad(Button::Square, SDL_GAMEPAD_BUTTON_NORTH));
    CHECK(!has_pad(Button::Square, SDL_GAMEPAD_BUTTON_WEST));
    CHECK(has_key(Button::Square, SDL_SCANCODE_F));

    CHECK(has_key(Button::Circle, SDL_SCANCODE_K));
    CHECK(has_pad(Button::Circle, SDL_GAMEPAD_BUTTON_EAST));

    CHECK(has_key(Button::Start, SDL_SCANCODE_RETURN));
    CHECK(has_pad(Button::Start, SDL_GAMEPAD_BUTTON_START));

    CHECK(has_key(Button::Triangle, SDL_SCANCODE_R));
    CHECK(has_pad(Button::Triangle, SDL_GAMEPAD_BUTTON_NORTH));
}

// Two keys on one button, and a trigger bound to a button that had none.
void test_two_of_a_kind_and_a_trigger() {
    set_bindings({
        {"bind_r1", "KeyQ,KeyE"},
        {"bind_cross", "PadRightTrigger"},
    });
    CHECK(has_key(Button::R1, SDL_SCANCODE_Q));
    CHECK(has_key(Button::R1, SDL_SCANCODE_E));
    CHECK(has_trigger(Button::Cross, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
    // The next read starts from the defaults again, not from what was set before.
    set_bindings({});
    CHECK(!has_key(Button::R1, SDL_SCANCODE_E));
    CHECK(!has_trigger(Button::Cross, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
}

// The defaults are the tables the port had before any binding could be set: every key and pad
// button of them presses the button it always did, the triggers press L2 and R2 from an eighth of
// their travel with their pressure, and the sticks are the gamepad's, squared. This part: each
// default key presses its button alone.
void test_default_keys_press_as_before() {
    const Bindings defaults = openrac::platform::default_bindings();

    // A key and the button it presses by default.
    struct KeyCase {
        SDL_Scancode key;  // The keyboard key.
        Button button;     // The button it presses.
    };

    constexpr KeyCase kKeys[] = {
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
        {SDL_SCANCODE_ESCAPE, Button::Start},
        {SDL_SCANCODE_BACKSPACE, Button::Select},
    };

    // Each key is pressed alone, so only its own button is held.
    for (const KeyCase& c : kKeys) {
        auto keys = std::make_unique<bool[]>(SDL_SCANCODE_COUNT);

        keys[c.key] = true;
        Pad pad;

        openrac::platform::apply_keys(
            defaults, std::span<const bool>(keys.get(), SDL_SCANCODE_COUNT), pad
        );
        CHECK(pad.held(c.button));
        CHECK(pad.buttons == static_cast<std::uint16_t>(~static_cast<std::uint16_t>(c.button)));
    }
}

// Each default pad button presses its button alone, and the spare buttons press nothing.
void test_default_pad_buttons_press_as_before() {
    const Bindings defaults = openrac::platform::default_bindings();

    // A gamepad button and the button it presses by default.
    struct PadCase {
        SDL_GamepadButton pad;  // The gamepad button.
        Button button;          // The button it presses.
    };

    constexpr PadCase kPads[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, Button::Cross},
        {SDL_GAMEPAD_BUTTON_EAST, Button::Circle},
        {SDL_GAMEPAD_BUTTON_WEST, Button::Square},
        {SDL_GAMEPAD_BUTTON_NORTH, Button::Triangle},
        {SDL_GAMEPAD_BUTTON_BACK, Button::Select},
        {SDL_GAMEPAD_BUTTON_START, Button::Start},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, Button::L3},
        {SDL_GAMEPAD_BUTTON_RIGHT_STICK, Button::R3},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, Button::L1},
        {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, Button::R1},
        {SDL_GAMEPAD_BUTTON_DPAD_UP, Button::Up},
        {SDL_GAMEPAD_BUTTON_DPAD_DOWN, Button::Down},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, Button::Left},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, Button::Right},
    };

    // Each gamepad button is pressed alone, so only its own button is held.
    for (const PadCase& c : kPads) {
        PadInputs inputs;

        inputs.buttons[c.pad] = true;
        const Pad pad = pad_from(defaults, inputs);

        CHECK(pad.buttons == static_cast<std::uint16_t>(~static_cast<std::uint16_t>(c.button)));
    }

    // The buttons nothing presses by default press nothing.
    for (const SDL_GamepadButton spare :
         {SDL_GAMEPAD_BUTTON_GUIDE, SDL_GAMEPAD_BUTTON_MISC1, SDL_GAMEPAD_BUTTON_TOUCHPAD}) {
        PadInputs inputs;

        inputs.buttons[spare] = true;
        CHECK(pad_from(defaults, inputs).buttons == 0xFFFF);
    }
}

// The default triggers press L2 and R2 from an eighth of their travel, with their pressure.
void test_default_triggers_press_as_before() {
    const Bindings defaults = openrac::platform::default_bindings();
    PadInputs triggers;

    triggers.axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = 3000;  // below an eighth: not held
    triggers.axes[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] = 32767;
    Pad pad = pad_from(defaults, triggers);

    CHECK(!pad.held(Button::L2));
    CHECK(pad.held(Button::R2));
    CHECK(pad.pressure[static_cast<std::size_t>(openrac::platform::Pressure::R2)] == 0xFF);
    triggers.axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = 16384;
    pad = pad_from(defaults, triggers);
    CHECK(pad.held(Button::L2));
    CHECK(pad.pressure[static_cast<std::size_t>(openrac::platform::Pressure::L2)] == 0x80);
}

// The default sticks are the gamepad's, squared, and the game's dead zone reaches further out.
void test_default_sticks_as_before() {
    const Bindings defaults = openrac::platform::default_bindings();
    // The sticks as stick_bytes gives them: half way stays, a diagonal on the rim reaches out.
    PadInputs sticks;

    sticks.axes[SDL_GAMEPAD_AXIS_LEFTX] = 11585;
    sticks.axes[SDL_GAMEPAD_AXIS_LEFTY] = 11585;
    sticks.axes[SDL_GAMEPAD_AXIS_RIGHTX] = -32768;
    const Pad pad = pad_from(defaults, sticks);

    CHECK(pad.left_x == 0xAD && pad.left_y == 0xAD);
    CHECK(pad.right_x == 0x00 && pad.right_y == 0x80);
    CHECK(pad.buttons == 0xFFFF);

    // Past the game's dead zone: the same diagonal reaches further out, a straight push does not.
    std::array<StickGate, 2> gates{};
    Pad past;

    openrac::platform::apply_pad(defaults, sticks, gates, past, {0x30, 0x4C});
    CHECK(past.left_x > 0xAD && past.left_x == past.left_y);
    CHECK(past.right_x == 0x00 && past.right_y == 0x80);
}

// A rebound pad button presses its new button and no longer its old one.
void test_a_rebound_pad_button_presses() {
    set_bindings({{"bind_cross", "PadEast"}, {"bind_circle", "PadSouth"}});
    PadInputs inputs;

    inputs.buttons[SDL_GAMEPAD_BUTTON_SOUTH] = true;
    const Pad pad = pad_from(current_bindings(), inputs);

    CHECK(pad.held(Button::Circle));
    CHECK(!pad.held(Button::Cross));
}

using openrac::platform::Target;

// The sticks' directions and the extra pad buttons have names, which read back as themselves.
void test_stick_names() {
    const Binding up = openrac::platform::parse_binding("PadLeftStickUp");

    CHECK(up.kind == Binding::Kind::PadAxis);
    CHECK(up.value == SDL_GAMEPAD_AXIS_LEFTY && up.sign == -1);
    const Binding right = openrac::platform::parse_binding("PadRightStickRight");

    CHECK(right.kind == Binding::Kind::PadAxis);
    CHECK(right.value == SDL_GAMEPAD_AXIS_RIGHTX && right.sign == 1);
    CHECK(std::string(openrac::platform::binding_name(up)) == "PadLeftStickUp");
    const Binding misc = openrac::platform::parse_binding("PadMisc6");

    CHECK(misc.kind == Binding::Kind::PadButton && misc.value == SDL_GAMEPAD_BUTTON_MISC6);
    // The stick's click keeps its name, which is not one of the directions'.
    CHECK(openrac::platform::parse_binding("PadLeftStick").kind == Binding::Kind::PadButton);
}

// The sticks swapped, one axis turned over, and the d-pad as the left stick.
void test_sticks_rebound() {
    set_bindings({
        {"bind_lstick_up", "PadRightStickUp"},
        {"bind_lstick_down", "PadRightStickDown"},
        {"bind_lstick_left", "PadRightStickLeft"},
        {"bind_lstick_right", "PadRightStickRight"},
        {"bind_rstick_up", "PadLeftStickDown"},  // the right stick's vertical turned over
        {"bind_rstick_down", "PadLeftStickUp"},
        {"bind_rstick_left", "PadLeftStickLeft"},
        {"bind_rstick_right", "PadLeftStickRight"},
    });
    PadInputs inputs;

    inputs.axes[SDL_GAMEPAD_AXIS_RIGHTX] = 32767;  // right stick fully right
    inputs.axes[SDL_GAMEPAD_AXIS_LEFTY] = -32768;  // left stick fully up
    Pad pad = pad_from(current_bindings(), inputs);

    CHECK(pad.left_x == 0xFF && pad.left_y == 0x80);
    CHECK(pad.right_x == 0x80 && pad.right_y == 0xFF);  // turned over: down

    set_bindings({
        {"bind_lstick_up", "PadDpadUp,PadLeftStickUp"},
        {"bind_lstick_left", "PadDpadLeft,PadLeftStickLeft"},
    });
    PadInputs dpad;

    dpad.buttons[SDL_GAMEPAD_BUTTON_DPAD_UP] = true;
    dpad.buttons[SDL_GAMEPAD_BUTTON_DPAD_LEFT] = true;
    pad = pad_from(current_bindings(), dpad);
    CHECK(pad.left_x == 0x00 && pad.left_y == 0x00);        // a digital push is a full one
    CHECK(pad.held(Button::Up) && pad.held(Button::Left));  // the d-pad's own bindings stay
    // Both ways at once cancel, as two opposite keys do.
    set_bindings({{"bind_lstick_left", "PadWest"}, {"bind_lstick_right", "PadEast"}});
    PadInputs both;

    both.buttons[SDL_GAMEPAD_BUTTON_WEST] = true;
    both.buttons[SDL_GAMEPAD_BUTTON_EAST] = true;
    CHECK(pad_from(current_bindings(), both).left_x == 0x80);

    // A key on a stick's direction is left out: the pad's default stays.
    set_bindings({{"bind_lstick_up", "KeyW"}});
    CHECK(current_bindings().slots[static_cast<std::size_t>(Target::LeftStickUp)].key_count == 0);
    CHECK(current_bindings().slots[static_cast<std::size_t>(Target::LeftStickUp)].pad_count == 1);
}

// A stick's direction or a trigger presses a button from half way or an eighth, with its pressure.
void test_a_stick_presses_a_button() {
    set_bindings({{"bind_select", "PadRightStickDown"}, {"bind_cross", "PadLeftTrigger"}});
    PadInputs inputs;

    inputs.axes[SDL_GAMEPAD_AXIS_RIGHTY] = 8000;  // a quarter: not yet
    Pad pad = pad_from(current_bindings(), inputs);

    CHECK(!pad.held(Button::Select));
    inputs.axes[SDL_GAMEPAD_AXIS_RIGHTY] = 32767;
    inputs.axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = 16384;
    pad = pad_from(current_bindings(), inputs);
    CHECK(pad.held(Button::Select));
    CHECK(pad.held(Button::Cross));
    CHECK(pad.pressure[static_cast<std::size_t>(openrac::platform::Pressure::Cross)] == 0x80);
    // The right stick still moves as well: a direction may press a button and its stick.
    CHECK(pad.right_y == 0xFF);
}

// A chord presses only with its first input held, and takes its second from that input's own
// binding while it does.
void test_chords() {
    set_bindings({{"bind_select", "PadLeftShoulder+PadSouth"}});
    PadInputs inputs;

    inputs.buttons[SDL_GAMEPAD_BUTTON_SOUTH] = true;
    Pad pad = pad_from(current_bindings(), inputs);

    CHECK(pad.held(Button::Cross));  // alone, South is Cross
    CHECK(!pad.held(Button::Select));
    inputs.buttons[SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = true;
    pad = pad_from(current_bindings(), inputs);
    CHECK(pad.held(Button::Select));
    CHECK(pad.held(Button::L1));      // the first input keeps its own binding
    CHECK(!pad.held(Button::Cross));  // the second does not press twice
    // A chord of a key, or of one input with itself, is no chord.
    set_bindings({{"bind_select", "KeyA+PadSouth,PadSouth+PadSouth"}});
    CHECK(current_bindings().of(Button::Select).pad_count == 1);  // the default stays
    CHECK(current_bindings().of(Button::Select).pad[0].input.value == SDL_GAMEPAD_BUTTON_BACK);
}

// "none" binds nothing, of either kind; a slot reads back as the file would write it.
void test_none_and_values() {
    set_bindings({{"bind_l3", "none"}, {"bind_r3", "KeyV,PadMisc1,PadLeftShoulder+PadNorth"}});
    CHECK(current_bindings().of(Button::L3).key_count == 0);
    CHECK(current_bindings().of(Button::L3).pad_count == 0);
    PadInputs inputs;

    inputs.buttons[SDL_GAMEPAD_BUTTON_LEFT_STICK] = true;
    CHECK(!pad_from(current_bindings(), inputs).held(Button::L3));
    CHECK(openrac::platform::binding_value(current_bindings().of(Button::L3)) == "none");
    CHECK(
        openrac::platform::binding_value(current_bindings().of(Button::R3))
        == "KeyV,PadMisc1,PadLeftShoulder+PadNorth"
    );
    // PadNone: the keys stay, no pad input presses.
    set_bindings({{"bind_cross", "Space,PadNone"}});
    CHECK(current_bindings().of(Button::Cross).key_count == 1);
    CHECK(current_bindings().of(Button::Cross).pad_count == 0);
    CHECK(
        openrac::platform::binding_value(current_bindings().of(Button::Cross)) == "Space,PadNone"
    );
    // PadNone alone names the pad's kind only: the default keys stay.
    set_bindings({{"bind_cross", "PadNone"}});
    CHECK(has_key(Button::Cross, SDL_SCANCODE_SPACE));
    CHECK(current_bindings().of(Button::Cross).pad_count == 0);
    // Four of a kind at most, and a name twice is once.
    set_bindings({{"bind_cross", "PadSouth,PadSouth,PadEast,PadWest,PadNorth,PadBack"}});
    CHECK(current_bindings().of(Button::Cross).pad_count == 4);
    CHECK(
        openrac::platform::binding_value(current_bindings().of(Button::Cross))
        == "Space,PadSouth,PadEast,PadWest,PadNorth"
    );
}

using openrac::platform::PadTuning;
using openrac::platform::StickTuning;

// The pad_* keys read within their ranges, keep what they had otherwise, and write back as read.
void test_tuning_reads() {
    PadTuning tuning;

    CHECK(openrac::platform::read_tuning("pad_left_deadzone", "15", tuning));
    CHECK(tuning.sticks[0].deadzone == 15);
    CHECK(!openrac::platform::read_tuning("pad_left_deadzone", "80", tuning));  // over 50
    CHECK(!openrac::platform::read_tuning("pad_left_deadzone", "ten", tuning));
    CHECK(tuning.sticks[0].deadzone == 15);
    CHECK(openrac::platform::read_tuning("pad_right_invert_y", "on", tuning));
    CHECK(tuning.sticks[1].invert_y);
    CHECK(openrac::platform::read_tuning("pad_face_buttons", "labels", tuning));
    CHECK(tuning.face_labels);
    CHECK(!openrac::platform::read_tuning("pad_face_buttons", "sideways", tuning));
    CHECK(openrac::platform::read_tuning("pad_trigger_threshold", "50", tuning));
    CHECK(tuning.trigger_threshold == 128);
    CHECK(!openrac::platform::read_tuning("pad_nothing", "1", tuning));

    // Written and read again, every value is the same.
    PadTuning again;

    // Each written value has to read back.
    for (const auto& [key, value] : openrac::platform::tuning_values(tuning)) {
        CHECK(openrac::platform::read_tuning(key, value, again));
    }

    CHECK(again == tuning);
    // The defaults write the threshold the port always had, and read it back exactly.
    const PadTuning defaults;
    PadTuning back;

    back.trigger_threshold = 0;

    // Every written value is read into `back`, which starts with no threshold.
    for (const auto& [key, value] : openrac::platform::tuning_values(defaults)) {
        openrac::platform::read_tuning(key, value, back);
    }

    CHECK(back.trigger_threshold == 0x20 || back.trigger_threshold == 0x21);
}

// The dead zone, the outer edge, the sensitivity and the inversion, and the defaults leaving a
// stick exactly as it was.
void test_tuned_sticks() {
    float x = 0.3f;
    float y = -0.4f;

    openrac::platform::tune_stick(x, y, StickTuning{});
    CHECK(x == 0.3f && y == -0.4f);

    StickTuning dead;

    dead.deadzone = 20;
    x = 0.1f;
    y = 0.1f;  // about 0.14 long: inside
    openrac::platform::tune_stick(x, y, dead);
    CHECK(x == 0.0f && y == 0.0f);
    x = 0.6f;
    y = 0.0f;  // half way from the dead zone's edge to the rim
    openrac::platform::tune_stick(x, y, dead);
    CHECK(x > 0.49f && x < 0.51f && y == 0.0f);

    StickTuning outer;

    outer.outer = 80;
    x = 0.8f;
    y = 0.0f;
    openrac::platform::tune_stick(x, y, outer);
    CHECK(x > 0.99f);

    StickTuning slow;

    slow.sensitivity = 50;
    slow.invert_x = true;
    x = 1.0f;
    y = 0.5f;
    openrac::platform::tune_stick(x, y, slow);
    CHECK(x == -0.5f && y == 0.25f);
}

// The same tuning read from the bindings: an inverted stick, and a sensitivity above 100% that turns
// the camera faster when the right stick's x is its own and pushed fully.
void test_tuned_sticks_through_the_bindings() {
    // Through the bindings: the right stick turned over vertically.
    set_bindings({{"pad_right_invert_y", "1"}});
    PadInputs inputs;

    inputs.axes[SDL_GAMEPAD_AXIS_RIGHTY] = -32768;
    const Pad pad = pad_from(current_bindings(), inputs);

    CHECK(pad.right_y == 0xFF);
    CHECK(pad.left_y == 0x80);
    CHECK(pad.camera_speed == 1.0f);

    // Sensitivity above 100%: the byte stops at a full push, the rest turns the camera faster.
    StickTuning fast;

    fast.sensitivity = 300;
    float x = 0.2f;
    float y = 0.0f;

    CHECK(openrac::platform::tune_stick(x, y, fast) == 1.0f);
    CHECK(x > 0.59f && x < 0.61f);
    x = -1.0f;
    CHECK(openrac::platform::tune_stick(x, y, fast) == 3.0f);
    CHECK(x == -1.0f);
    set_bindings({{"pad_right_sensitivity", "200"}});
    inputs = {};
    inputs.axes[SDL_GAMEPAD_AXIS_RIGHTX] = 32767;
    const Pad turned = pad_from(current_bindings(), inputs);

    CHECK(turned.right_x == 0xFF);
    CHECK(turned.camera_speed > 1.99f && turned.camera_speed <= 2.0f);
    // Not when something else is bound to the right stick's x.
    set_bindings({{"pad_right_sensitivity", "200"}, {"bind_rstick_right", "PadLeftStickRight"}});
    CHECK(pad_from(current_bindings(), inputs).camera_speed == 1.0f);
    // Not at 100%, nor below a full push.
    set_bindings({});
    CHECK(pad_from(current_bindings(), inputs).camera_speed == 1.0f);
    set_bindings({{"pad_right_sensitivity", "200"}});
    inputs.axes[SDL_GAMEPAD_AXIS_RIGHTX] = 8192;
    CHECK(pad_from(current_bindings(), inputs).camera_speed == 1.0f);
    inputs.axes[SDL_GAMEPAD_AXIS_RIGHTX] = -32768;
    CHECK(pad_from(current_bindings(), inputs).camera_speed > 1.99f);
    set_bindings({{"pad_left_sensitivity", "200"}});
    inputs.axes[SDL_GAMEPAD_AXIS_LEFTX] = 32767;
    inputs.axes[SDL_GAMEPAD_AXIS_RIGHTX] = 0;
    CHECK(pad_from(current_bindings(), inputs).camera_speed == 1.0f);
}

// The trigger threshold moves where L2 holds; labels swap a Nintendo pad's face buttons.
void test_trigger_threshold_and_labels() {
    set_bindings({{"pad_trigger_threshold", "50"}});
    PadInputs inputs;

    inputs.axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = 12000;  // past an eighth, short of half
    CHECK(!pad_from(current_bindings(), inputs).held(Button::L2));
    inputs.axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = 20000;
    CHECK(pad_from(current_bindings(), inputs).held(Button::L2));

    PadInputs nintendo;

    nintendo.buttons[SDL_GAMEPAD_BUTTON_EAST] = true;  // the button labelled A
    openrac::platform::swap_face_labels(nintendo);
    CHECK(nintendo.buttons[SDL_GAMEPAD_BUTTON_SOUTH]);
    CHECK(!nintendo.buttons[SDL_GAMEPAD_BUTTON_EAST]);
    CHECK(pad_from(openrac::platform::default_bindings(), nintendo).held(Button::Cross));
}

// A button held as the bindings change does not press its new control until let go and pressed
// again; one pressed afterwards presses at once, and the triggers are held back the same way.
void test_held_back_until_let_go() {
    PadInputs held;

    held.buttons[SDL_GAMEPAD_BUTTON_SOUTH] = true;
    held.axes[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] = 32767;
    openrac::platform::Latch latch;

    openrac::platform::latch_held(held, 0x20, latch);

    // Rebound to Start, South held all along: no Start yet.
    set_bindings({{"bind_start", "PadSouth"}, {"bind_cross", "PadNorth"}});
    PadInputs now = held;

    now.buttons[SDL_GAMEPAD_BUTTON_WEST] = true;  // pressed after the change: it counts
    openrac::platform::hold_back(now, 0x20, latch);
    Pad pad = pad_from(current_bindings(), now);

    CHECK(!pad.held(Button::Start));
    CHECK(!pad.held(Button::R2));
    CHECK(pad.held(Button::Square));

    // Let go, then pressed again: Start.
    PadInputs released;

    openrac::platform::hold_back(released, 0x20, latch);
    CHECK(latch == openrac::platform::Latch{});
    now = held;
    openrac::platform::hold_back(now, 0x20, latch);
    pad = pad_from(current_bindings(), now);
    CHECK(pad.held(Button::Start));
    CHECK(pad.held(Button::R2));

    // The keys the same way.
    std::array<bool, 8> keys{};
    std::array<bool, 8> key_latch{};

    keys[3] = true;
    openrac::platform::latch_held_keys(keys, key_latch);
    std::array<bool, 8> read = keys;

    read[5] = true;
    openrac::platform::hold_back_keys(read, key_latch);
    CHECK(!read[3] && read[5]);
    std::array<bool, 8> none{};

    openrac::platform::hold_back_keys(none, key_latch);
    read = keys;
    openrac::platform::hold_back_keys(read, key_latch);
    CHECK(read[3]);
}

// Exercises both contiguous-search types, which MSVC STL 14.51/14.52 with Clang rejects.
void test_binding_searches() {
    constexpr Binding kLeft{Binding::Kind::PadAxis, SDL_GAMEPAD_AXIS_LEFTX, -1};
    constexpr Binding kRight{Binding::Kind::PadAxis, SDL_GAMEPAD_AXIS_LEFTX, 1};

    static_assert(kLeft == kLeft && kLeft != kRight && noexcept(kLeft == kRight));
    const Binding up{Binding::Kind::PadAxis, SDL_GAMEPAD_AXIS_LEFTY, -1};
    const Binding button{Binding::Kind::PadButton, SDL_GAMEPAD_AXIS_LEFTX, -1};
    const std::vector<Binding> inputs{kLeft, kRight, up, button};

    CHECK(std::find(inputs.begin(), inputs.end(), kLeft) == inputs.begin());
    CHECK(std::find(inputs.begin(), inputs.end(), kRight) == inputs.begin() + 1);
    CHECK(std::find(inputs.begin(), inputs.end(), up) == inputs.begin() + 2);
    CHECK(std::find(inputs.begin(), inputs.end(), button) == inputs.begin() + 3);
    CHECK(std::find(inputs.begin(), inputs.end(), Binding{}) == inputs.end());

    std::array<PadChord, 3> chords{{{kLeft, {}}, {kLeft, button}, {kRight, button}}};

    CHECK(std::find(chords.begin(), chords.end(), PadChord{kLeft, {}}) == chords.begin());
    CHECK(std::find(chords.begin(), chords.end(), PadChord{kLeft, button}) == chords.begin() + 1);
    CHECK(std::find(chords.begin(), chords.end(), PadChord{kRight, button}) == chords.begin() + 2);
    CHECK(std::find(chords.begin(), chords.end(), PadChord{kLeft, kRight}) == chords.end());
}

// Bindings that press alike are the same; a slot or a setting apart is a change.
void test_differ() {
    const Bindings a = openrac::platform::default_bindings();
    Bindings b = openrac::platform::compile_bindings({{"bind_cross", "PadSouth"}});

    CHECK(!openrac::platform::differ(a, b));  // the default, said again
    b = openrac::platform::compile_bindings({{"bind_cross", "PadEast"}});
    CHECK(openrac::platform::differ(a, b));
    b = openrac::platform::compile_bindings({{"pad_left_deadzone", "10"}});
    CHECK(openrac::platform::differ(a, b));
}

// The tests below pin today's behaviour of read_tuning, read_binding, compile_layers and apply_pad
// before a refactor splits them; their expected values come from a run of today's code.

// A trigger threshold outside 1 to 100 is refused, and the one there was is kept.
void test_a_threshold_out_of_range_keeps_the_old_one() {
    PadTuning tuning;

    tuning.trigger_threshold = 77;
    CHECK(!openrac::platform::read_tuning("pad_trigger_threshold", "0", tuning));
    CHECK(!openrac::platform::read_tuning("pad_trigger_threshold", "101", tuning));
    CHECK(tuning.trigger_threshold == 77);
}

// A key named twice is kept once, and past four keys the rest are left out.
void test_a_key_named_twice_is_kept_once_and_four_at_most() {
    set_bindings({{"bind_cross", "KeyA,KeyA"}});
    CHECK(current_bindings().of(Button::Cross).key_count == 1);
    CHECK(has_key(Button::Cross, SDL_SCANCODE_A));
    set_bindings({{"bind_cross", "KeyA,KeyB,KeyC,KeyD,KeyE"}});
    CHECK(current_bindings().of(Button::Cross).key_count == 4);
    CHECK(!has_key(Button::Cross, SDL_SCANCODE_E));
    CHECK(has_pad(Button::Cross, SDL_GAMEPAD_BUTTON_SOUTH));  // no pad input named: the default
}

// PadNone among pad inputs, before or after them, leaves the named inputs in place.
void test_pad_none_beside_a_pad_input_keeps_the_input() {
    set_bindings({{"bind_cross", "PadNone,PadEast"}});
    CHECK(current_bindings().of(Button::Cross).pad_count == 1);
    CHECK(has_pad(Button::Cross, SDL_GAMEPAD_BUTTON_EAST));
    set_bindings({{"bind_cross", "PadEast,PadNone"}});
    CHECK(current_bindings().of(Button::Cross).pad_count == 1);
    CHECK(has_pad(Button::Cross, SDL_GAMEPAD_BUTTON_EAST));
}

// A tuning value a layer gives that is not taken keeps the default, and no layer is its origin.
void test_a_bad_tuning_value_in_a_layer_has_no_origin() {
    using openrac::platform::Layer;
    const openrac::platform::BindingValues global{{"pad_rumble", "300"}, {"pad_background", "1"}};
    openrac::platform::Origins origins;
    const Bindings bindings = openrac::platform::compile_layers(&global, nullptr, &origins);

    CHECK(bindings.tuning.rumble.strength == PadTuning{}.rumble.strength);
    CHECK(!origins.tuning.contains("pad_rumble"));
    CHECK(bindings.tuning.background);
    CHECK(origins.tuning.contains("pad_background"));
    CHECK(origins.tuning.at("pad_background") == Layer::Global);
}

// A chord's first input held without its second presses neither the chord nor the second, and the
// first keeps its own binding.
void test_half_a_chord_presses_only_its_own_button() {
    set_bindings({{"bind_select", "PadLeftShoulder+PadSouth"}});
    PadInputs inputs;

    inputs.buttons[SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = true;
    const Pad pad = pad_from(current_bindings(), inputs);

    CHECK(pad.held(Button::L1));
    CHECK(!pad.held(Button::Select));
    CHECK(!pad.held(Button::Cross));
}

// The faster camera needs the right stick's own axis bound alone, the stick at the edge, and nothing
// pushing the other way; another input bound beside the axis keeps it.
void test_the_faster_camera_needs_the_stick_alone() {
    PadInputs inputs;

    inputs.axes[SDL_GAMEPAD_AXIS_RIGHTX] = 32767;
    // The own axis and a button beside it: still faster.
    set_bindings(
        {{"pad_right_sensitivity", "200"}, {"bind_rstick_right", "PadRightStickRight,PadEast"}}
    );
    CHECK(pad_from(current_bindings(), inputs).camera_speed > 1.99f);
    // The own axis only as a chord's second input: not bound alone, so not faster.
    set_bindings(
        {{"pad_right_sensitivity", "200"}, {"bind_rstick_right", "PadSouth+PadRightStickRight"}}
    );
    CHECK(pad_from(current_bindings(), inputs).camera_speed == 1.0f);
    // A button held that pushes the other way: not faster, and the two pushes cancel.
    set_bindings({{"pad_right_sensitivity", "200"}, {"bind_rstick_left", "PadSouth"}});
    inputs.buttons[SDL_GAMEPAD_BUTTON_SOUTH] = true;
    const Pad cancelled = pad_from(current_bindings(), inputs);

    CHECK(cancelled.camera_speed == 1.0f);
    CHECK(cancelled.right_x == 0x80);
    // Pushed past full travel along a diagonal, short of the edge across.
    set_bindings({{"pad_right_sensitivity", "200"}});
    inputs = {};
    inputs.axes[SDL_GAMEPAD_AXIS_RIGHTX] = 16384;
    inputs.axes[SDL_GAMEPAD_AXIS_RIGHTY] = 32767;
    CHECK(pad_from(current_bindings(), inputs).camera_speed == 1.0f);
}

}  // namespace

int main() {
    test_names();
    test_keys_name_their_buttons();
    test_defaults();
    test_a_binding_replaces_its_own_kind();
    test_two_of_a_kind_and_a_trigger();
    test_default_keys_press_as_before();
    test_default_pad_buttons_press_as_before();
    test_default_triggers_press_as_before();
    test_default_sticks_as_before();
    test_a_rebound_pad_button_presses();
    test_stick_names();
    test_sticks_rebound();
    test_a_stick_presses_a_button();
    test_chords();
    test_none_and_values();
    test_tuning_reads();
    test_tuned_sticks();
    test_tuned_sticks_through_the_bindings();
    test_trigger_threshold_and_labels();
    test_held_back_until_let_go();
    test_binding_searches();
    test_differ();
    test_a_threshold_out_of_range_keeps_the_old_one();
    test_a_key_named_twice_is_kept_once_and_four_at_most();
    test_pad_none_beside_a_pad_input_keeps_the_input();
    test_a_bad_tuning_value_in_a_layer_has_no_origin();
    test_half_a_chord_presses_only_its_own_button();
    test_the_faster_camera_needs_the_stick_alone();

    return openrac::test::result();
}
