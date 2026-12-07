// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the player bound each of the pad's controls to: the names the settings file and the
// launcher use, and the table (Bindings) input.cpp presses the pad from.
//
// The controls are the sixteen buttons and the two sticks' four directions each ("targets"). A
// binding is one key or one pad input. Keys are named as the launcher, a mod's keybind setting
// and the SDK already name them (sdk/include/openrac/keys.h: "KeyW" is the key left of E on any
// layout, "Space", "ShiftLeft"), and a name's value there is its USB HID usage, which is what an
// SDL scancode is. Pad inputs are the port's own names ("PadSouth", "PadLeftTrigger",
// "PadLeftStickUp"): they are not in the SDK's table, since a mod reading a keybind setting cannot
// use one. Two pad inputs joined by "+" are a chord: the second presses only while the first is
// held ("PadLeftShoulder+PadSouth"). "none" binds nothing of either kind; "PadNone" no pad input,
// leaving the keys named beside it.
//
// Keys press buttons only: the sticks' keys are the port's own (input.h), until keyboard
// remapping comes. A target with no binding of a kind keeps the port's default for it (the
// tables in bindings.cpp), so an empty or misspelt value can never leave a player unable to pause,
// and Escape is Start whatever Start is bound to.
//
// The table is read once when the bindings change (compile_bindings) and kept by its user (Input):
// pressing the pad from it each frame (apply_keys, apply_pad) parses nothing and calls nothing of
// SDL's, so the tests drive it with made-up keys and gamepads.

#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>

#include <SDL3/SDL.h>

#include "platform/pad.h"
#include "platform/rumble.h"

namespace openrac::platform {

// One name read from the settings file.
struct Binding {
    // What the name is, which says how `value` and `sign` are read.
    enum class Kind {
        None,        // no name, or one the port does not know
        Key,         // a keyboard key
        PadButton,   // a gamepad button
        PadTrigger,  // a gamepad trigger
        PadAxis,     // one direction of a stick's axis
    };
    // What the name is.
    Kind kind = Kind::None;
    // Kind::Key: an SDL scancode. Kind::PadButton: an SDL_GamepadButton. Kind::PadTrigger and
    // Kind::PadAxis: an SDL_GamepadAxis (a trigger counts as held above
    // PadTuning::trigger_threshold).
    int value = 0;
    // Kind::PadAxis: the direction, -1 (left or up) or +1 (right or down).
    int sign = 0;

    // MSVC STL 14.51/14.52 tries to vectorize defaulted comparisons of these 12-byte objects
    // with Clang (microsoft/STL#6294). Explicit equality also keeps PadChord out of that path.
    constexpr bool operator==(const Binding& other) const noexcept {
        return kind == other.kind && value == other.value && sign == other.sign;
    }
};

// `name` as the settings file writes it ("KeyW", "PadSouth"); Kind::None for one no table has.
Binding parse_binding(std::string_view name);

// A binding's name ("KeyW", "PadSouth"), or "" for one the port has no name for.
const char* binding_name(const Binding& binding);

// The controls a binding presses: the sixteen buttons by their bit (Select is 0, Square 15, as
// pad.h's Button), then each stick's four directions.
enum class Target : std::uint8_t {
    LeftStickUp = 16,
    LeftStickDown,
    LeftStickLeft,
    LeftStickRight,
    RightStickUp,
    RightStickDown,
    RightStickLeft,
    RightStickRight,
};
// The number of targets: the sixteen buttons and the eight stick directions.
inline constexpr int kTargetCount = 24;

// The target of a button.
int target_of(Button button);

// Says whether target `target` is one of the sixteen buttons (else a stick's direction).
inline bool is_button(int target) {
    return target < 16;
}

// The target a settings key names ("bind_cross", "bind_lstick_up"), or -1 for a key that is not one
// of them. The prefix every binding key has is kBindPrefix.
inline constexpr std::string_view kBindPrefix = "bind_";
int target_of_key(std::string_view key);

// The button a settings key names ("bind_cross" -> Button::Cross), or false for a key that is not
// one of the sixteen buttons'.
bool button_of_key(std::string_view key, Button& button);

// Every target's settings key, in the order the launcher shows them, ended by nullptr.
const char* const* binding_keys();

// The settings key of target `target` ("bind_cross").
const char* key_of_target(int target);

// A pad input that presses, alone or as a chord: `input` presses while `with` is held too (`with`
// Kind::None when it is no chord).
struct PadChord {
    Binding input;  // The input that presses.
    Binding with;   // The input held with it, or Kind::None.

    // Two chords are the same when both their inputs are.
    bool operator==(const PadChord&) const = default;
};

// The most of a kind (keys, or pad inputs) one target holds.
inline constexpr int kMostOfAKind = 4;

// The value that binds nothing of either kind, and the name that binds no pad input while the
// keys named beside it stay ("Space,PadNone").
inline constexpr std::string_view kUnbound = "none";
inline constexpr std::string_view kPadNone = "PadNone";

// How a gamepad's stick is read before anything is pressed from it, in percent of its travel. The
// defaults change nothing: the game has its own dead zone, so the port adds none.
struct StickTuning {
    int deadzone = 0;       // a push shorter than this is none (0 to 50)
    int outer = 100;        // a push this long is a full one (50 to 100)
    int sensitivity = 100;  // a push is this much as long (25 to 300), held within the gate
    bool invert_x = false;  // left and right are swapped
    bool invert_y = false;  // up and down are swapped

    // Two tunings are the same when every number and switch is.
    bool operator==(const StickTuning&) const = default;
};

// How the controllers are read, beside what they are bound to (the controls files' pad_* keys;
// docs/port/CONTROLS.md).
struct PadTuning {
    std::array<StickTuning, 2> sticks{};  // left, right
    // How far a trigger (or a stick's direction bound to a button) goes before it holds one.
    std::uint8_t trigger_threshold = 0x20;
    // The face buttons by their labels, as an Xbox pad has them (A south), rather than by
    // position: on a pad labelled the other way about (Nintendo's), A is PadSouth.
    bool face_labels = false;
    // The controllers count while another window has the keyboard (the game alt-tabbed or
    // minimised). Off by default: a pad used elsewhere does not play the game behind it.
    bool background = false;
    // How the game's rumble is played on this player's controller (rumble.h).
    RumbleTuning rumble;

    // Two tunings are the same when every setting is.
    bool operator==(const PadTuning&) const = default;
};

// The keys that set PadTuning, with "pad_" in front.
inline constexpr std::string_view kTuningPrefix = "pad_";

// Reads one pad_* key into `tuning`. Returns false, reported in the log, for a key that is not one
// or a value out of its range, which leaves `tuning` as it was.
bool read_tuning(std::string_view key, std::string_view value, PadTuning& tuning);

// Every pad_* key and its value in `tuning`, in the order the controls window shows them.
std::map<std::string, std::string, std::less<>> tuning_values(const PadTuning& tuning);

// What the pad is pressed from: for each target, the keys and the pad inputs that press it, and how
// the controllers are read.
struct Bindings {
    // One target's bindings: the keys and the pad inputs that press it, each list used up to its
    // count.
    struct Slot {
        std::array<SDL_Scancode, kMostOfAKind> keys{};  // Any of these held presses the target.
        int key_count = 0;                              // How many of `keys` are used.
        std::array<PadChord, kMostOfAKind> pad{};       // Any of these held presses the target.
        int pad_count = 0;                              // How many of `pad` are used.
    };

    std::array<Slot, kTargetCount> slots{};  // One per target, by its number.
    PadTuning tuning;                        // How the controllers are read.

    // The slot of a button.
    [[nodiscard]] const Slot& of(Button button) const {
        return slots[static_cast<std::size_t>(target_of(button))];
    }
};

// The port's own tables: what every target is pressed from when the player bound nothing.
Bindings default_bindings();

// One target's value from the settings file, read into `slot`: a kind the value names replaces
// that kind, a kind it does not name is left as it was, and "none" empties both. A name no table
// has, a key on a stick's direction and a chord of anything but two pad inputs are reported in the
// log under `key` and left out.
void read_binding(std::string_view key, std::string_view value, int target, Bindings::Slot& slot);

// A target's slot as the settings file writes it: its keys, then its pad inputs, by name, comma
// separated; "none" for an empty slot.
std::string binding_value(const Bindings::Slot& slot);

// The keys and values of one file's bindings and pad_* settings.
using BindingValues = std::map<std::string, std::string, std::less<>>;

// Where a target's kind or a setting came from: the port's defaults, the player's global
// controls, or the game's own (docs/port/CONTROLS.md).
enum class Layer : std::uint8_t {
    Default,
    Global,
    GlobalPlayer,  // the global file's keys for one player (p1.bind_cross)
    Game,
    GamePlayer,  // the game's file's keys for one player
};

// The start of a key that is one player's only: "p1." for player 0, "p2." for player 1. A file's
// `p2.bind_cross` binds Cross for player 2 over its `bind_cross`, which every player reads.
std::string player_prefix(int player);

// For each target, where its keys and its pad inputs came from; for each pad_* key a layer set,
// which one.
struct Origins {
    std::array<Layer, kTargetCount> keys{};            // Per target, its keys' layer.
    std::array<Layer, kTargetCount> pad{};             // Per target, its pad inputs' layer.
    std::map<std::string, Layer, std::less<>> tuning;  // Per pad_* key set, the layer that set it.
};

// The layers' bindings, each read over the ones before it from the defaults on: the global file's
// keys for every player, then its keys for `player` (-1: none), then the game's for every player,
// then the game's for `player`. A kind of a target a layer names replaces that kind, and a pad_*
// key a layer sets replaces its value. Where each came from is written to `origins` if given.
Bindings compile_layers(
    const BindingValues* global,
    const BindingValues* game,
    Origins* origins = nullptr,
    int player = -1
);

// The player's bindings, as the settings file holds them (settings.h's Settings::bindings), read
// over the defaults with read_binding, and the pad_* keys with read_tuning: one layer.
Bindings compile_bindings(const BindingValues& bindings);

// One gamepad as SDL last reported it: every button, and every axis in SDL's range (sticks
// -32768..32767, triggers 0..32767), by SDL's numbers.
struct PadInputs {
    std::array<bool, SDL_GAMEPAD_BUTTON_COUNT> buttons{};     // Whether each button is down.
    std::array<std::int16_t, SDL_GAMEPAD_AXIS_COUNT> axes{};  // Where each axis is.
};

// A trigger counts as a button held above about an eighth of its travel (PadTuning's threshold);
// its pressure byte follows the trigger all the way. A stick's direction bound to a button presses
// it from half way.
inline constexpr float kStickPress = 0.5f;

// Applies a stick's tuning to one reading of it (-1..1 each way, as SDL's axes divided by 32768):
// turned over, then the dead zone and the outer edge, then the sensitivity. The defaults leave the
// reading exactly as it was. Returns how far past a full push the sensitivity took x (1 if not).
float tune_stick(float& x, float& y, const StickTuning& tuning);

// Swaps the face buttons of a pad labelled Nintendo's way (A east, B south), so that PadSouth is
// the button labelled A (PadTuning::face_labels).
void swap_face_labels(PadInputs& inputs);

// What was held when the bindings changed, and is not counted until it is let go: a button held
// as it is bound to something else does not press its new control until pressed again, so a
// capture's own press, or a remap made with a thumb on the button, never presses through. The
// sticks are not held back: they are moved, not pressed.
struct Latch {
    std::array<bool, SDL_GAMEPAD_BUTTON_COUNT> buttons{};  // Whether each button is held back.
    std::array<bool, SDL_GAMEPAD_AXIS_COUNT> triggers{};   // by axis; only the triggers' are used

    // Two latches are the same when they hold back the same inputs.
    bool operator==(const Latch&) const = default;
};

// Holds back in `latch` every button and trigger `inputs` hold now.
void latch_held(const PadInputs& inputs, std::uint8_t threshold, Latch& latch);

// Lets go of what `inputs` no longer hold, and reads what is still held back as released.
void hold_back(PadInputs& inputs, std::uint8_t threshold, Latch& latch);

// The keys' latch: the same for the keyboard, by SDL scancode.
void latch_held_keys(std::span<const bool> keys, std::span<bool> latch);
void hold_back_keys(std::span<bool> keys, std::span<bool> latch);

// Says whether `a` and `b` press anything differently (their slots or their tuning differ).
bool differ(const Bindings& a, const Bindings& b);

// Presses `pad`'s buttons from the keys held (`keys`, by SDL scancode, as SDL_GetKeyboardState
// gives them), and moves its sticks from the port's stick keys (input.h). Escape is Start, whatever
// Start is bound to.
void apply_keys(const Bindings& bindings, std::span<const bool> keys, Pad& pad);

// Presses `pad`'s buttons and sets its sticks from one gamepad. The gamepad's sticks are shaped as
// the DualShock 2's are (pad.h) before anything reads them: `gates` is what its left and right
// sticks have shown. A chord that presses takes its input from the bindings of that input alone, so
// one press does not do both. The sticks reach the console past the game's `dead_zone` (pad.h).
void apply_pad(
    const Bindings& bindings,
    const PadInputs& inputs,
    std::array<StickGate, 2>& gates,
    Pad& pad,
    const StickDeadZone& dead_zone = {}
);

}  // namespace openrac::platform
