// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Which gamepad plays on which port (platform/input.h): a gamepad that is never pressed, found
// before the controller (a USB-C dock's, a hub's), does not keep the controller off port 0; a
// controller picked up while port 0's is left alone takes port 0; gamepads coming and going. The
// expected ports follow from the order the test plugs in and presses its virtual gamepads.
#include <array>
#include <cstdint>
#include <cstdio>

#include <SDL3/SDL.h>

#include "platform/input.h"
#include "tests/check.h"

namespace {

using openrac::platform::Bindings;
using openrac::platform::Button;
using openrac::platform::Input;
using openrac::platform::kPadPorts;

// Returns the events' clock, in milliseconds, which the test moves itself.
std::uint64_t& now_ms() {
    static std::uint64_t ms = 1000;

    return ms;
}

// Plugs in a virtual gamepad called `name` and returns its id.
SDL_JoystickID attach(const char* name) {
    SDL_VirtualJoystickDesc desc;

    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = name;

    return SDL_AttachVirtualJoystick(&desc);
}

// The events SDL has for the gamepads, handed to the input as the window's loop does, at the
// test's time.
void pump(Input& input) {
    SDL_UpdateJoysticks();
    SDL_Event event;

    // Every queued event is handed over; the loop ends when SDL has none left.
    while (SDL_PollEvent(&event)) {
        event.common.timestamp = now_ms() * 1'000'000;
        input.handle_event(event);
    }
}

// Moves the test's clock on by `ms` and hands over the events.
void later(Input& input, std::uint64_t ms) {
    now_ms() += ms;
    pump(input);
}

// Presses (`down`) or lets go of `button` on gamepad `id` and hands over the events.
void hold(Input& input, SDL_JoystickID id, SDL_GamepadButton button, bool down) {
    SDL_SetJoystickVirtualButton(SDL_GetJoystickFromID(id), button, down);
    pump(input);
}

// A press of Cross, let go at once.
void tap(Input& input, SDL_JoystickID id, SDL_GamepadButton button = SDL_GAMEPAD_BUTTON_SOUTH) {
    hold(input, id, button, true);
    hold(input, id, button, false);
}

// Moves gamepad `id`'s left stick to `x` across and hands over the events.
void stick(Input& input, SDL_JoystickID id, std::int16_t x) {
    SDL_SetJoystickVirtualAxis(SDL_GetJoystickFromID(id), SDL_GAMEPAD_AXIS_LEFTX, x);
    pump(input);
}

// Which of `a` and `b` plays on `port`: its Cross held, read as the game reads the ports. 'a',
// 'b' or '-' (neither).
char on_port(Input& input, int port, SDL_JoystickID a, SDL_JoystickID b) {
    char found = '-';

    // Each gamepad holds Up in turn, so the port shows which one it reads.
    for (const SDL_JoystickID id : {a, b}) {
        SDL_Joystick* joystick = SDL_GetJoystickFromID(id);

        // A gamepad the test has unplugged has nothing to press.
        if (joystick == nullptr) {
            continue;
        }

        SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, true);
        SDL_UpdateJoysticks();
        input.refresh_pads();

        // The port reads this gamepad when its Up shows there.
        if (input.pad(port).held(Button::Up)) {
            found = id == a ? 'a' : 'b';
        }

        SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, false);
        SDL_UpdateJoysticks();
    }

    // Only the state was looked at: the presses are not the player's.
    SDL_FlushEvents(SDL_EVENT_GAMEPAD_BUTTON_DOWN, SDL_EVENT_GAMEPAD_BUTTON_UP);
    SDL_FlushEvents(SDL_EVENT_JOYSTICK_BUTTON_DOWN, SDL_EVENT_JOYSTICK_BUTTON_UP);

    return found;
}

// There is no window here, so nothing has the focus: the pads are read as in the background.
void play_in_background(Input& input) {
    std::array<Bindings, kPadPorts> bindings{input.bindings(0), input.bindings(1)};

    // Both ports' pads play in the background.
    for (Bindings& b : bindings) {
        b.tuning.background = true;
    }

    input.set_bindings(bindings);
}

// By default a pad does not play while another window has the focus (pad_background = 0).
void test_unfocused() {
    Input input;
    const SDL_JoystickID a = attach("Pad");

    pump(input);
    SDL_Joystick* joystick = SDL_GetJoystickFromID(a);

    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, true);
    SDL_UpdateJoysticks();
    input.refresh_pads();
    CHECK(!input.pad(0).held(Button::Up));
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, false);
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

// A dock's device found first and never pressed: the controller pressed plays on port 0, and the
// dock's device gets port 1 only once it is pressed.
void test_dock_first() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID dock = attach("dock");
    const SDL_JoystickID pad = attach("controller");

    pump(input);
    CHECK(on_port(input, 0, pad, dock) == 'b');  // before any press, the order they came in
    tap(input, pad);
    CHECK(on_port(input, 0, pad, dock) == 'a');
    CHECK(on_port(input, 1, pad, dock) == 'b');
    // The dock's device unplugged: port 0 keeps the controller, port 1 is empty.
    SDL_DetachVirtualJoystick(dock);
    pump(input);
    CHECK(on_port(input, 0, pad, dock) == 'a');
    input.refresh_pads();
    CHECK(!input.pad(1).connected);
    SDL_DetachVirtualJoystick(pad);
    pump(input);
}

// Two players playing at once keep their ports, whoever presses when.
void test_two_players() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach("a");
    const SDL_JoystickID b = attach("b");

    pump(input);
    tap(input, b);  // the second one found pressed first: player 1
    later(input, 300);
    tap(input, a);
    CHECK(on_port(input, 0, a, b) == 'b');
    CHECK(on_port(input, 1, a, b) == 'a');

    // Ten taps, taking turns and far apart, move neither player.
    for (int i = 0; i < 10; ++i) {
        later(input, 1500);
        tap(input, i % 2 == 0 ? a : b);
    }

    CHECK(on_port(input, 0, a, b) == 'b');
    CHECK(on_port(input, 1, a, b) == 'a');
    SDL_DetachVirtualJoystick(a);
    SDL_DetachVirtualJoystick(b);
    pump(input);
}

// One player putting a controller down and picking up another: the other takes port 0 once the
// first has been left alone two seconds, not while it is held.
void test_hand_over() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach("a");
    const SDL_JoystickID b = attach("b");

    pump(input);
    tap(input, a);
    later(input, 1900);
    tap(input, b);
    CHECK(on_port(input, 0, a, b) == 'a');
    later(input, 2100);
    tap(input, b);
    CHECK(on_port(input, 0, a, b) == 'b');
    CHECK(on_port(input, 1, a, b) == 'a');

    // b's button held down (no more events) keeps the port.
    hold(input, b, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true);
    later(input, 5000);
    tap(input, a);
    CHECK(on_port(input, 0, a, b) == 'b');
    hold(input, b, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false);

    // So does its stick pushed all the way and held.
    later(input, 5000);
    stick(input, b, 32767);
    later(input, 5000);
    tap(input, a);
    CHECK(on_port(input, 0, a, b) == 'b');
    stick(input, b, 0);

    // A stick moved counts as playing too.
    later(input, 1500);
    stick(input, b, -32768);
    stick(input, b, 0);
    later(input, 1500);
    tap(input, a);
    CHECK(on_port(input, 0, a, b) == 'b');
    later(input, 2100);
    tap(input, a);
    CHECK(on_port(input, 0, a, b) == 'a');
    SDL_DetachVirtualJoystick(a);
    SDL_DetachVirtualJoystick(b);
    pump(input);
}

// Unplugged and plugged in again, mid-game.
void test_unplug() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach("a");
    SDL_JoystickID b = attach("b");

    pump(input);
    tap(input, a);
    tap(input, b);
    input.refresh_pads();  // the game reads the two taps
    input.taps_read(0);
    input.taps_read(1);
    // Port 0's unplugged with Cross held: port 0 is b's at once, and nothing stays pressed.
    hold(input, a, SDL_GAMEPAD_BUTTON_SOUTH, true);
    SDL_DetachVirtualJoystick(a);
    pump(input);
    input.refresh_pads();
    CHECK(!input.pad(0).held(Button::Cross));
    CHECK(on_port(input, 0, a, b) == 'b');
    CHECK(!input.pad(1).connected);
    // Plugged in again and pressed while b plays: player 2.
    const SDL_JoystickID again = attach("a");

    pump(input);
    tap(input, b);
    later(input, 500);
    tap(input, again);
    CHECK(on_port(input, 0, again, b) == 'b');
    CHECK(on_port(input, 1, again, b) == 'a');
    // Pressed once b has been left alone: player 1.
    later(input, 2500);
    tap(input, again);
    CHECK(on_port(input, 0, again, b) == 'a');
    // b unplugged and plugged in again, not pressed yet: a keeps port 0, the new one gets port 1.
    SDL_DetachVirtualJoystick(b);
    pump(input);
    b = attach("b");
    pump(input);
    CHECK(on_port(input, 0, again, b) == 'a');
    CHECK(on_port(input, 1, again, b) == 'b');
    SDL_DetachVirtualJoystick(again);
    SDL_DetachVirtualJoystick(b);
    pump(input);
}

// Three: the third one pressed, while the two players play, has no port; a dock's device never
// pressed takes none from a used one.
void test_three() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID dock = attach("dock");
    const SDL_JoystickID a = attach("a");
    const SDL_JoystickID b = attach("b");

    pump(input);
    tap(input, b);
    tap(input, a);
    CHECK(on_port(input, 0, a, b) == 'b');
    CHECK(on_port(input, 1, a, b) == 'a');
    CHECK(on_port(input, 0, dock, dock) == '-');
    CHECK(on_port(input, 1, dock, dock) == '-');
    // Port 0's unplugged: a moves up and the dock's device, never pressed, takes port 1.
    SDL_DetachVirtualJoystick(b);
    pump(input);
    CHECK(on_port(input, 0, a, dock) == 'a');
    CHECK(on_port(input, 1, a, dock) == 'b');
    // Another plugged in and pressed while a plays: port 1 is its, not the dock's device's.
    const SDL_JoystickID c = attach("c");

    pump(input);
    tap(input, a);
    tap(input, c);
    CHECK(on_port(input, 0, a, c) == 'a');
    CHECK(on_port(input, 1, a, c) == 'b');
    SDL_DetachVirtualJoystick(c);
    SDL_DetachVirtualJoystick(dock);
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

// The menu waits for a press with the game paused: update() is not called, and poll_capture()
// alone must see the press. A button held as the capture began does not count.
void test_capture_while_paused() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach("Pad");

    pump(input);
    SDL_Joystick* joystick = SDL_GetJoystickFromID(a);

    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, true);
    SDL_UpdateJoysticks();
    input.begin_capture();
    input.poll_capture();
    CHECK(!input.take_captured().has_value());
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_EAST, true);
    input.poll_capture();
    const auto got = input.take_captured();

    CHECK(got.has_value());
    input.end_capture();
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, false);
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_EAST, false);
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

// A menu closed with a button: what is held then does not press in the game until let go.
void test_hold_back_held() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach("Pad");

    pump(input);
    tap(input, a);         // port 0 takes it
    input.refresh_pads();  // read once, as every frame of the game does
    SDL_Joystick* joystick = SDL_GetJoystickFromID(a);

    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, true);
    SDL_UpdateJoysticks();
    input.hold_back_held();
    input.refresh_pads();
    CHECK(!input.pad(0).held(Button::Up));
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, false);
    SDL_UpdateJoysticks();
    input.refresh_pads();
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, true);
    SDL_UpdateJoysticks();
    input.refresh_pads();
    CHECK(input.pad(0).held(Button::Up));
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, false);
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

// A press let go before the game reads the pad (a quick tap while the frames are slow) still
// reaches the game, once: read, it is over; not read, it is over a few reads later.
void test_quick_tap() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach("Pad");

    pump(input);
    tap(input, a, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    input.refresh_pads();
    input.refresh_pads();  // read again just before the tick (responsive controls)
    CHECK(input.pad(0).held(Button::Down));
    input.taps_read(0);
    input.refresh_pads();
    CHECK(!input.pad(0).held(Button::Down));

    tap(input, a, SDL_GAMEPAD_BUTTON_DPAD_DOWN);

    // Reads with no tick in between: the unread tap ends after a few of them.
    for (int i = 0; i < 6; ++i) {
        input.refresh_pads();
    }

    input.refresh_pads();
    CHECK(!input.pad(0).held(Button::Down));

    // A menu closed with a tap: not the game's.
    tap(input, a, SDL_GAMEPAD_BUTTON_EAST);
    input.hold_back_held();
    input.refresh_pads();
    CHECK(!input.pad(0).held(Button::Circle));
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

// What a virtual gamepad's motors were last told.
struct Felt {
    Uint16 low = 0;   // The low-frequency (or left trigger) motor's strength.
    Uint16 high = 0;  // The high-frequency (or right trigger) motor's strength.
    int calls = 0;    // How many times the motors were told.
};

// Returns what the virtual gamepads' main motors were last told; written by their rumble callback.
Felt& felt() {
    static Felt motors;

    return motors;
}

// Plugs in a virtual gamepad called `name` whose motors write into `felt()`, and returns its id.
SDL_JoystickID attach_rumble(const char* name) {
    SDL_VirtualJoystickDesc desc;

    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = name;
    // SDL calls it on the test's thread when the input sets the motors.
    desc.Rumble = [](void*, Uint16 low, Uint16 high) {
        felt().low = low;
        felt().high = high;
        ++felt().calls;
        return true;
    };

    return SDL_AttachVirtualJoystick(&desc);
}

// The game's motor commands reach the player's gamepad, stop when the game stops renewing them,
// follow the player's strength, and a pad unplugged while it shakes is let go.
void test_rumble() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach_rumble("Rumble pad");

    pump(input);
    felt() = {};
    input.set_motors(0, {true, 255});
    input.update();
    CHECK(felt().calls >= 1);
    CHECK(felt().low > 0xC000);
    CHECK(felt().high > 0x8000);
    CHECK(input.motors(0) == (openrac::platform::MotorCommand{true, 255}));
    // Held: the pad is not told again every frame, only when it changes or to renew it.
    input.set_motors(0, {true, 255});
    input.update();
    input.set_motors(0, {true, 255});
    input.update();
    const int steady = felt().calls;

    input.set_motors(0, {true, 255});
    input.update();
    CHECK(felt().calls <= steady + 1);
    // The game stops asking: within a few frames past the hold, the motors are at rest.
    SDL_Delay(250);

    // About 40 frames at 60 a second give the motors time to come to rest.
    for (int i = 0; i < 40; ++i) {
        input.update();
        SDL_Delay(16);
    }

    CHECK(felt().low == 0 && felt().high == 0);
    CHECK(input.rumble_output(0).silent());
    // Off: nothing reaches the pad.
    Bindings bindings = input.bindings(0);

    bindings.tuning.rumble.strength = 0;
    input.set_bindings({bindings, input.bindings(1)});
    input.set_motors(0, {true, 255});
    input.update();
    CHECK(felt().low == 0 && felt().high == 0);
    bindings.tuning.rumble.strength = 100;
    input.set_bindings({bindings, input.bindings(1)});
    // Unplugged while it shakes: nothing is sent to it, and the port starts afresh.
    input.set_motors(0, {false, 200});
    input.update();
    CHECK(felt().low > 0);
    SDL_DetachVirtualJoystick(a);
    pump(input);
    input.set_motors(0, {false, 200});
    input.update();
    input.stop_rumble();
    CHECK(input.rumble_output(0).silent());
}

// Another source's motors (a mod's, openrac_api.set_motors) play with the game's, each motor the
// stronger of them, held as long as the game's; an owner dropped stops its own only.
void test_extra_rumble() {
    using openrac::platform::MotorCommand;
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach_rumble("Rumble pad");

    pump(input);
    int mod = 0;
    int other = 0;

    // A mod's alone reaches the pad.
    felt() = {};
    input.set_extra_motors(&mod, 0, {false, 200});
    CHECK(input.motors_now(0) == (MotorCommand{false, 200}));
    input.update();
    CHECK(felt().calls >= 1 && felt().low > 0);
    // With the game's: each motor the stronger, per port; the game's own values are kept as given.
    input.set_motors(0, {true, 100});
    CHECK(input.motors_now(0) == (MotorCommand{true, 200}));
    CHECK(input.motors(0) == (MotorCommand{true, 100}));
    input.set_extra_motors(&other, 0, {false, 250});
    input.set_extra_motors(&other, 1, {true, 30});
    CHECK(input.motors_now(0) == (MotorCommand{true, 250}));
    CHECK(input.motors_now(1) == (MotorCommand{true, 30}));
    // An owner sends again: its value is replaced, not added.
    input.set_extra_motors(&other, 0, {false, 10});
    CHECK(input.motors_now(0) == (MotorCommand{true, 200}));
    // Dropped (its unload): its motors stop, the others' and the game's play on.
    input.drop_extra_motors(&mod);
    CHECK(input.motors_now(0) == (MotorCommand{true, 100}));
    CHECK(input.motors_now(1) == (MotorCommand{true, 30}));
    input.drop_extra_motors(nullptr);
    CHECK(input.motors_now(1) == MotorCommand{});
    // Not sent again: past the hold, a mod's stop as the game's do, and the pad comes to rest.
    input.set_extra_motors(&mod, 0, {true, 255});
    CHECK(input.motors_now(0) == (MotorCommand{true, 255}));
    SDL_Delay(250);
    CHECK(input.motors_now(0) == MotorCommand{});

    // About 40 frames at 60 a second give the motors time to come to rest.
    for (int i = 0; i < 40; ++i) {
        input.update();
        SDL_Delay(16);
    }

    CHECK(felt().low == 0 && felt().high == 0);
    // The player's rumble off: a mod's reach the pad no more than the game's.
    Bindings bindings = input.bindings(0);

    bindings.tuning.rumble.strength = 0;
    input.set_bindings({bindings, input.bindings(1)});
    input.set_extra_motors(&mod, 0, {true, 255});
    input.update();
    CHECK(felt().low == 0 && felt().high == 0);
    input.stop_rumble();
    CHECK(input.motors_now(0) == MotorCommand{});
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

// The tests below pin today's behaviour of Input's handle_event, play_rumble and refresh_pads
// before a refactor splits them; their expected values come from a run of today's code.

// An event of the type and timestamp given, the rest zero.
SDL_Event event_of(Uint32 type) {
    SDL_Event event{};

    event.type = type;
    event.common.timestamp = now_ms() * 1'000'000;
    return event;
}

// A finger event of the type given, at `x`, `y`, from a touch screen or (`mouse`) the mouse.
SDL_Event finger(Uint32 type, float x, float y, bool mouse = false) {
    SDL_Event event = event_of(type);

    event.tfinger.touchID = mouse ? SDL_MOUSE_TOUCHID : 1;
    event.tfinger.fingerID = 1;
    event.tfinger.x = x;
    event.tfinger.y = y;

    return event;
}

// Events for a gamepad the port never opened (SDL cannot open it, or it never came) change
// nothing.
void test_events_for_an_unknown_gamepad_change_nothing() {
    Input input;
    constexpr SDL_JoystickID kNone = 0x7FFFFFF0;
    SDL_Event added = event_of(SDL_EVENT_GAMEPAD_ADDED);

    added.gdevice.which = kNone;
    input.handle_event(added);
    CHECK(input.devices().empty());
    SDL_Event removed = event_of(SDL_EVENT_GAMEPAD_REMOVED);

    removed.gdevice.which = kNone;
    input.handle_event(removed);
    CHECK(input.devices().empty());
    SDL_Event button = event_of(SDL_EVENT_GAMEPAD_BUTTON_DOWN);

    button.gbutton.which = kNone;
    button.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
    input.handle_event(button);
    SDL_Event axis = event_of(SDL_EVENT_GAMEPAD_AXIS_MOTION);

    axis.gaxis.which = kNone;
    axis.gaxis.value = 20000;
    input.handle_event(axis);
    input.update();
    CHECK(input.pad(0).buttons == openrac::platform::Pad{}.buttons);
    CHECK(input.active_device() == openrac::platform::ActiveDevice::Gamepad);
}

// A button event past the gamepad's buttons is not kept as a tap.
void test_a_button_past_the_last_is_not_a_tap() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach("Pad");

    pump(input);
    tap(input, a);

    // The tap's reads (six, Input::kTapReads) run out first.
    for (int i = 0; i < 8; ++i) {
        input.update();
    }

    SDL_Event button = event_of(SDL_EVENT_GAMEPAD_BUTTON_DOWN);

    button.gbutton.which = a;
    button.gbutton.button = SDL_GAMEPAD_BUTTON_COUNT;
    input.handle_event(button);
    input.update();
    CHECK(input.pad(0).buttons == openrac::platform::Pad{}.buttons);
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

// A real finger shows the on-screen pad and presses what it lands on, moves and lifts; the mouse
// reported as a finger does nothing; a key or the window losing the focus puts the pad away or
// lets its fingers go.
void test_fingers_and_keys_reach_the_touch_pad() {
    Input input;
    const auto& cross = input.touch_pad().controls();
    float x = 0.0f;
    float y = 0.0f;

    // Find where Cross is on the on-screen pad.
    for (const auto& c : cross) {
        // Cross is a button of the pad.
        if (c.kind == openrac::platform::TouchControl::Kind::Button && c.button == Button::Cross) {
            x = c.x;
            y = c.y;
        }
    }

    input.handle_event(finger(SDL_EVENT_FINGER_DOWN, x, y, true));
    CHECK(!input.touch_pad().visible());
    input.handle_event(finger(SDL_EVENT_FINGER_MOTION, x, y, true));
    input.handle_event(finger(SDL_EVENT_FINGER_DOWN, x, y));
    CHECK(input.touch_pad().visible());
    input.update();
    CHECK(input.pad(0).held(Button::Cross));
    input.handle_event(finger(SDL_EVENT_FINGER_MOTION, 0.0f, 0.0f));
    input.update();
    CHECK(!input.pad(0).held(Button::Cross));
    input.handle_event(finger(SDL_EVENT_FINGER_CANCELED, 0.0f, 0.0f));
    input.handle_event(finger(SDL_EVENT_FINGER_DOWN, x, y));
    input.handle_event(event_of(SDL_EVENT_WINDOW_FOCUS_LOST));
    input.update();
    CHECK(!input.pad(0).held(Button::Cross));
    SDL_Event key = event_of(SDL_EVENT_KEY_DOWN);

    key.key.scancode = SDL_SCANCODE_A;
    key.key.repeat = true;
    input.handle_event(key);
    CHECK(!input.touch_pad().visible());
    CHECK(input.active_device() == openrac::platform::ActiveDevice::Gamepad);  // a repeat
    key.key.repeat = false;
    input.handle_event(key);
    CHECK(input.active_device() == openrac::platform::ActiveDevice::KeyboardMouse);
    input.handle_event(event_of(SDL_EVENT_KEYMAP_CHANGED));
    input.handle_event(event_of(SDL_EVENT_DID_ENTER_BACKGROUND));
    input.handle_event(event_of(SDL_EVENT_WINDOW_FOCUS_GAINED));
}

// In a text entry a held Backspace keeps deleting, but a held Return or Escape ends it only once: the
// Return that opened it, held a little long, does not close it again.
void test_held_keys_while_typing() {
    Input input;
    SDL_Event key = event_of(SDL_EVENT_KEY_DOWN);
    std::array<std::uint32_t, 8> codes{};

    const auto press = [&](SDL_Keycode code, bool repeat) {
        key.key.key = code;
        key.key.repeat = repeat;
        input.handle_event(key);
        return input.take_typed(codes.data(), static_cast<int>(codes.size()));
    };

    input.set_typing(true);
    CHECK(press(SDLK_BACKSPACE, false) == 1 && codes[0] == 8);
    CHECK(press(SDLK_BACKSPACE, true) == 1 && codes[0] == 8);

    // The keys that end the typing.
    for (const SDL_Keycode code : {SDLK_RETURN, SDLK_KP_ENTER, SDLK_ESCAPE}) {
        CHECK(press(code, true) == 0);
        CHECK(press(code, false) == 1 && codes[0] == (code == SDLK_ESCAPE ? 27u : 10u));
    }

    input.set_typing(false);
}

// The mouse switches to the keyboard and mouse: its buttons one to five and its wheel, not a
// finger's or a pen's reports as the mouse.
void test_the_mouse_switches_the_device() {
    using openrac::platform::ActiveDevice;
    Input input;

    const auto touch = [&input] {
        input.handle_event(finger(SDL_EVENT_FINGER_DOWN, 0.9f, 0.1f));
        input.handle_event(finger(SDL_EVENT_FINGER_UP, 0.9f, 0.1f));
    };
    touch();
    SDL_Event button = event_of(SDL_EVENT_MOUSE_BUTTON_DOWN);

    button.button.which = SDL_TOUCH_MOUSEID;
    button.button.button = 1;
    input.handle_event(button);
    button.button.which = 1;
    button.button.button = 6;
    input.handle_event(button);
    button.button.button = 0;
    input.handle_event(button);
    CHECK(input.active_device() == ActiveDevice::Gamepad);
    button.button.button = 5;
    input.handle_event(button);
    CHECK(input.active_device() == ActiveDevice::KeyboardMouse);
    touch();
    SDL_Event wheel = event_of(SDL_EVENT_MOUSE_WHEEL);

    wheel.wheel.which = SDL_TOUCH_MOUSEID;
    wheel.wheel.y = 1.0f;
    wheel.wheel.direction = SDL_MOUSEWHEEL_FLIPPED;
    input.handle_event(wheel);
    CHECK(input.active_device() == ActiveDevice::Gamepad);
    wheel.wheel.which = 1;
    wheel.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
    input.handle_event(wheel);
    CHECK(input.active_device() == ActiveDevice::KeyboardMouse);
    touch();
    SDL_Event motion = event_of(SDL_EVENT_MOUSE_MOTION);

    motion.motion.xrel = 400.0f;
    motion.motion.which = SDL_TOUCH_MOUSEID;
    input.handle_event(motion);
    motion.motion.which = SDL_PEN_MOUSEID;
    input.handle_event(motion);
    CHECK(input.active_device() == ActiveDevice::Gamepad);
    motion.motion.which = 1;
    input.handle_event(motion);
    CHECK(input.active_device() == ActiveDevice::KeyboardMouse);
}

// Sensor samples while no gyro is read are dropped.
void test_sensor_samples_without_a_gyro_are_dropped() {
    Input input;
    SDL_Event pad = event_of(SDL_EVENT_GAMEPAD_SENSOR_UPDATE);

    pad.gsensor.sensor = SDL_SENSOR_GYRO;
    pad.gsensor.data[1] = 1.0f;
    input.handle_event(pad);
    SDL_Event device = event_of(SDL_EVENT_SENSOR_UPDATE);

    device.sensor.data[1] = 1.0f;
    input.handle_event(device);
    input.update();
    CHECK(input.gyro_yaw() == 0.0f && input.gyro_pitch() == 0.0f);
}

// Returns what a virtual gamepad's trigger motors were last told.
Felt& felt_triggers() {
    static Felt motors;

    return motors;
}

// Plugs in a virtual gamepad with trigger motors as well, which write into `felt_triggers()`.
SDL_JoystickID attach_trigger_rumble(const char* name) {
    SDL_VirtualJoystickDesc desc;

    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = name;
    // SDL calls it on the test's thread when the input sets the motors.
    desc.Rumble = [](void*, Uint16 low, Uint16 high) {
        felt().low = low;
        felt().high = high;
        ++felt().calls;
        return true;
    };
    // SDL calls it on the test's thread when the input sets the trigger motors.
    desc.RumbleTriggers = [](void*, Uint16 left, Uint16 right) {
        felt_triggers().low = left;
        felt_triggers().high = right;
        ++felt_triggers().calls;
        return true;
    };

    return SDL_AttachVirtualJoystick(&desc);
}

// With the triggers asked for, the small motor buzzes them; asked no more while they buzz, they are
// told once more, to stop.
void test_trigger_rumble_plays_and_stops() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach_trigger_rumble("Trigger pad");

    pump(input);
    tap(input, a);
    Bindings bindings = input.bindings(0);

    bindings.tuning.rumble.triggers = true;
    input.set_bindings({bindings, input.bindings(1)});
    felt_triggers() = {};

    // A few frames, as the first only starts the envelopes' clock.
    for (int i = 0; i < 4; ++i) {
        input.set_motors(0, {true, 0});
        input.update();
        SDL_Delay(16);
    }

    CHECK(input.rumble_output(0).left_trigger > 0.0f);
    CHECK(felt_triggers().calls >= 1 && felt_triggers().low > 0 && felt_triggers().high > 0);
    bindings.tuning.rumble.triggers = false;
    input.set_bindings({bindings, input.bindings(1)});
    input.set_motors(0, {true, 0});
    input.update();
    CHECK(input.rumble_output(0).left_trigger == 0.0f);
    CHECK(felt_triggers().low == 0 && felt_triggers().high == 0);
    input.stop_rumble();
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

// A pad that shakes and is no longer any port's is stopped.
void test_a_pad_no_port_plays_on_is_stopped() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach_rumble("Rumble pad");

    pump(input);
    tap(input, a);
    input.set_motors(0, {true, 255});
    input.update();
    CHECK(felt().low > 0);
    openrac::platform::Players nobody;

    nobody.wants[0] = openrac::platform::read_player("none");
    nobody.wants[1] = openrac::platform::read_player("none");
    input.set_players(nobody);
    input.set_motors(0, {true, 255});
    input.update();
    CHECK(felt().low == 0 && felt().high == 0);
    input.stop_rumble();
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

// Player 1 with no gamepad on the shown touch pad: the commands are shaped for the device's own
// vibrator, and the output kept, whether the device has one or not.
void test_touch_play_shapes_for_the_device() {
    Input input;

    input.handle_event(finger(SDL_EVENT_FINGER_DOWN, 0.9f, 0.1f));
    input.handle_event(finger(SDL_EVENT_FINGER_UP, 0.9f, 0.1f));
    input.set_motors(0, {false, 200});
    input.update();
    CHECK(input.rumble_output(0).low > 0.0f);
    input.set_motors(0, {false, 200});
    input.update();
    CHECK(input.rumble_output(0).low > 0.0f);
    input.stop_rumble();
    CHECK(input.rumble_output(0).silent());
}

// Start and Select held together with the chord on: the game sees neither, and the menu is asked
// for once.
void test_the_menu_chord_takes_start_and_select() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach("Pad");

    pump(input);
    tap(input, a);
    input.update();
    input.update();
    input.set_menu_chord(true);
    SDL_Joystick* joystick = SDL_GetJoystickFromID(a);

    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_START, true);
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_BACK, true);
    pump(input);
    input.update();
    input.update();
    CHECK(!input.pad(0).held(Button::Start) && !input.pad(0).held(Button::Select));
    CHECK(input.take_menu_chord());
    CHECK(!input.take_menu_chord());
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_START, false);
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_BACK, false);
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

// While a press is captured every pad reads as nothing held, and update() takes the press; the
// keyboard of player 2 keeps port 2 connected.
void test_a_capture_during_update_reads_no_pad() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach("Pad");

    pump(input);
    tap(input, a);
    openrac::platform::Players players;

    players.wants[0] = openrac::platform::read_player("auto");
    players.wants[1] = openrac::platform::read_player("keyboard");
    input.set_players(players);
    input.update();
    CHECK(input.keyboard_player() == 1);
    CHECK(input.pad(1).connected);
    input.begin_capture();
    SDL_Joystick* joystick = SDL_GetJoystickFromID(a);

    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_EAST, true);
    pump(input);
    input.update();
    CHECK(!input.pad(0).held(Button::Circle));
    CHECK(input.take_captured().has_value());
    input.end_capture();
    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_EAST, false);
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

// Face buttons read by their labels: a pad labelled the usual way (A south) reads as it is.
void test_face_labels_leave_a_usual_pad_alone() {
    Input input;

    play_in_background(input);
    const SDL_JoystickID a = attach("Pad");

    pump(input);
    tap(input, a);
    Bindings bindings = input.bindings(0);

    bindings.tuning.face_labels = true;
    input.set_bindings({bindings, input.bindings(1)});
    input.update();
    input.update();
    hold(input, a, SDL_GAMEPAD_BUTTON_SOUTH, true);
    input.update();
    CHECK(input.pad(0).held(Button::Cross) && !input.pad(0).held(Button::Circle));
    hold(input, a, SDL_GAMEPAD_BUTTON_SOUTH, false);
    SDL_DetachVirtualJoystick(a);
    pump(input);
}

}  // namespace

int main() {
    // Real pads on the machine stay out: on Windows they come through these backends too, not
    // only HIDAPI.
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
    SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT, "0");

    // Without SDL's gamepads no check can run, so the test fails at once.
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    test_dock_first();
    test_two_players();
    test_hand_over();
    test_unplug();
    test_three();
    test_capture_while_paused();
    test_hold_back_held();
    test_unfocused();
    test_quick_tap();
    test_rumble();
    test_extra_rumble();
    test_events_for_an_unknown_gamepad_change_nothing();
    test_a_button_past_the_last_is_not_a_tap();
    test_fingers_and_keys_reach_the_touch_pad();
    test_held_keys_while_typing();
    test_the_mouse_switches_the_device();
    test_sensor_samples_without_a_gyro_are_dropped();
    test_trigger_rumble_plays_and_stops();
    test_a_pad_no_port_plays_on_is_stopped();
    test_touch_play_shapes_for_the_device();
    test_the_menu_chord_takes_start_and_select();
    test_a_capture_during_update_reads_no_pad();
    test_face_labels_leave_a_usual_pad_alone();
    SDL_Quit();

    return openrac::test::result();
}
