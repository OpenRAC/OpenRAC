// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Two players sharing the screen (platform/input.h's set_local_players): each keeps their
// controller while they stand still, while the other's comes and goes and when their own is back;
// one controller plays beside the keyboard or the touch screen; rumble, taps, the menu's chord and
// what is held stay each player's own. The expected ports follow from docs/port/CONTROLS.md,
// section 5, and the order the test plugs in and presses its virtual gamepads.

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

#include <SDL3/SDL.h>

#include "platform/input.h"
#include "tests/check.h"

namespace {

using openrac::platform::ActiveDevice;
using openrac::platform::Button;
using openrac::platform::Input;
using openrac::platform::PlayerInput;
using openrac::platform::TouchControl;

// The events' clock, in milliseconds, which the test moves itself.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): one clock for all tests.
std::uint64_t g_now_ms = 1000;

// What a virtual gamepad's motors were last told.
struct Felt {
    Uint16 low = 0;   // The low-frequency motor's strength.
    Uint16 high = 0;  // The high-frequency motor's strength.
};

// Plugs in a virtual gamepad called `name`, whose motors write into `felt` when it is given (it
// outlives the gamepad), and returns its id.
SDL_JoystickID attach(const char* name, Felt* felt = nullptr) {
    SDL_VirtualJoystickDesc desc;

    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = name;
    desc.userdata = felt;

    // SDL calls it on the test's thread when the input sets the motors.
    if (felt != nullptr) {
        desc.Rumble = [](void* userdata, Uint16 low, Uint16 high) {
            *static_cast<Felt*>(userdata) = {low, high};
            return true;
        };
    }

    return SDL_AttachVirtualJoystick(&desc);
}

// An event of the type given at the test's time, the rest zero.
SDL_Event event_of(Uint32 type) {
    SDL_Event event{};

    event.type = type;
    event.common.timestamp = g_now_ms * 1'000'000;
    return event;
}

// The events SDL has, handed to the input as the window's loop does, at the test's time.
void pump(Input& input) {
    SDL_UpdateJoysticks();
    SDL_Event event;

    // Every queued event is handed over; the loop ends when SDL has none left.
    while (SDL_PollEvent(&event)) {
        event.common.timestamp = g_now_ms * 1'000'000;
        input.handle_event(event);
    }
}

// Presses (`down`) or lets go of `button` on gamepad `id` and hands over the events.
void hold(Input& input, SDL_JoystickID id, SDL_GamepadButton button, bool down) {
    SDL_SetJoystickVirtualButton(SDL_GetJoystickFromID(id), button, down);
    pump(input);
}

// A press of `button`, let go at once, which the game reads.
void tap(Input& input, SDL_JoystickID id, SDL_GamepadButton button = SDL_GAMEPAD_BUTTON_SOUTH) {
    hold(input, id, button, true);
    hold(input, id, button, false);
    input.update();
    input.taps_read(0);
    input.taps_read(1);
    input.update();
}

// Unplugs gamepad `id`.
void unplug(Input& input, SDL_JoystickID id) {
    SDL_DetachVirtualJoystick(id);
    pump(input);
    input.update();
}

// Which port gamepad `id` plays on: its Up held, as the game reads the ports; -1 for none.
int port_of(Input& input, SDL_JoystickID id) {
    SDL_Joystick* joystick = SDL_GetJoystickFromID(id);
    int found = -1;

    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, true);
    SDL_UpdateJoysticks();
    input.refresh_pads();

    // The port that reads this gamepad shows its Up.
    for (int port = 0; port < openrac::platform::kPadPorts; ++port) {
        // Up is held there.
        if (input.pad(port).held(Button::Up)) {
            found = port;
        }
    }

    SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_UP, false);
    SDL_UpdateJoysticks();
    input.refresh_pads();
    // Only the state was looked at: the presses are not the player's.
    SDL_FlushEvents(SDL_EVENT_GAMEPAD_BUTTON_DOWN, SDL_EVENT_GAMEPAD_BUTTON_UP);
    SDL_FlushEvents(SDL_EVENT_JOYSTICK_BUTTON_DOWN, SDL_EVENT_JOYSTICK_BUTTON_UP);

    return found;
}

// Presses (`down`) or lets go of key `code`, as SDL holds it and as its event says.
void hold_key(Input& input, SDL_Scancode code, bool down) {
    // SDL gives out its own array of keys, which is not const; a test has no other way to press.
    const_cast<bool*>(SDL_GetKeyboardState(nullptr))[code] = down;
    SDL_Event event = event_of(down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP);

    event.key.scancode = code;
    input.handle_event(event);
    input.update();
}

// A click of the mouse's left button.
void click(Input& input) {
    SDL_Event event = event_of(SDL_EVENT_MOUSE_BUTTON_DOWN);

    event.button.button = SDL_BUTTON_LEFT;
    input.handle_event(event);
    input.update();
}

// A finger going down on (`down`) or lifting from the on-screen pad's Cross.
void touch_cross(Input& input, bool down) {
    SDL_Event event = event_of(down ? SDL_EVENT_FINGER_DOWN : SDL_EVENT_FINGER_UP);

    event.tfinger.touchID = 1;
    event.tfinger.fingerID = 1;

    // Find where Cross is drawn.
    for (const TouchControl& c : input.touch_pad().controls()) {
        // Cross is a button of the pad.
        if (c.kind == TouchControl::Kind::Button && c.button == Button::Cross) {
            event.tfinger.x = c.x;
            event.tfinger.y = c.y;
        }
    }

    input.handle_event(event);
    input.update();
}

// Two controllers pressed in turn, then the second player joined: `a` plays first, `b` second.
void join_two(Input& input, SDL_JoystickID a, SDL_JoystickID b) {
    pump(input);
    tap(input, a);
    tap(input, b);
    input.set_local_players(2);
    CHECK(port_of(input, a) == 0 && port_of(input, b) == 1);
}

// Player 1 stands still for a minute while player 2 plays: nobody's controller changes ports. Once
// player 2 has left, a controller picked up takes port 0 again.
void test_standing_still_keeps_the_port() {
    Input input;
    const SDL_JoystickID a = attach("a");
    const SDL_JoystickID b = attach("b");

    join_two(input, a, b);
    g_now_ms += 60'000;
    tap(input, b);
    CHECK(port_of(input, a) == 0 && port_of(input, b) == 1);
    CHECK(input.devices()[0].name == "a");  // nor does the menu's list of controllers move
    // A third one, pressed with both players' in place, plays for nobody.
    const SDL_JoystickID c = attach("c");

    pump(input);
    tap(input, c);
    CHECK(port_of(input, c) == -1);
    CHECK(port_of(input, a) == 0 && port_of(input, b) == 1);

    input.set_local_players(1);
    g_now_ms += 60'000;
    tap(input, b);
    CHECK(port_of(input, b) == 0);
    unplug(input, a);
    unplug(input, b);
    unplug(input, c);
}

// Player 1's controller leaves with Cross held: player 2 keeps theirs, nothing stays pressed, and
// the controller is player 1's again when it is back, before it is pressed.
void test_a_controller_comes_back_to_its_player() {
    Input input;
    SDL_JoystickID a = attach("a");
    SDL_JoystickID b = attach("b");

    join_two(input, a, b);
    hold(input, a, SDL_GAMEPAD_BUTTON_SOUTH, true);
    unplug(input, a);
    CHECK(!input.pad(0).held(Button::Cross) && !input.pad(1).held(Button::Cross));
    tap(input, b);
    CHECK(port_of(input, b) == 1);
    a = attach("a");
    pump(input);
    CHECK(port_of(input, a) == 0 && port_of(input, b) == 1);
    // Both leave and come back the other way round.
    unplug(input, a);
    unplug(input, b);
    b = attach("b");
    pump(input);
    tap(input, b);
    CHECK(port_of(input, b) == 1);
    a = attach("a");
    pump(input);
    CHECK(port_of(input, a) == 0);
    unplug(input, a);
    unplug(input, b);
}

// Two of one model with no serial number: either one that leaves comes back to its own player.
void test_two_of_one_model_come_back() {
    Input input;
    SDL_JoystickID a = attach("Pad");
    SDL_JoystickID b = attach("Pad");

    join_two(input, a, b);
    CHECK(input.devices()[0].id + "#2" == input.devices()[1].id);
    unplug(input, a);
    CHECK(port_of(input, b) == 1);
    a = attach("Pad");
    pump(input);
    CHECK(port_of(input, a) == 0 && port_of(input, b) == 1);
    unplug(input, b);
    CHECK(port_of(input, a) == 0);
    b = attach("Pad");
    pump(input);
    CHECK(port_of(input, a) == 0 && port_of(input, b) == 1);
    unplug(input, a);
    unplug(input, b);
}

// A device never pressed (a dock's) holds player 2's port only until a controller is pressed.
void test_a_dock_gives_its_port_away() {
    Input input;
    const SDL_JoystickID a = attach("a");
    const SDL_JoystickID dock = attach("dock");

    pump(input);
    tap(input, a);
    input.set_local_players(2);
    CHECK(port_of(input, dock) == 1);
    const SDL_JoystickID b = attach("b");

    pump(input);
    CHECK(port_of(input, b) == -1);
    tap(input, b);
    CHECK(port_of(input, b) == 1 && port_of(input, dock) == -1);
    CHECK(port_of(input, a) == 0);
    unplug(input, a);
    unplug(input, dock);
    unplug(input, b);
}

// Player 2 leaves the game: player 1 goes on with their own controller, though it was plugged in
// again after player 2's.
void test_one_player_goes_on_with_their_own() {
    Input input;
    SDL_JoystickID a = attach("a");
    const SDL_JoystickID b = attach("b");

    join_two(input, a, b);
    unplug(input, a);
    a = attach("a");
    pump(input);
    input.set_local_players(1);
    CHECK(port_of(input, a) == 0 && port_of(input, b) == 1);
    unplug(input, a);
    unplug(input, b);
}

// Player 1's controller is gone as the two-player game ends: player 2's drives the menus, but what
// is held on it then is not pressed there until it is let go.
void test_a_moved_controller_presses_nothing_held() {
    Input input;
    const SDL_JoystickID a = attach("a");
    const SDL_JoystickID b = attach("b");

    join_two(input, a, b);
    unplug(input, a);
    hold(input, b, SDL_GAMEPAD_BUTTON_SOUTH, true);
    input.update();
    CHECK(input.pad(1).held(Button::Cross));
    input.set_local_players(1);
    input.update();
    CHECK(!input.pad(0).held(Button::Cross));
    hold(input, b, SDL_GAMEPAD_BUTTON_SOUTH, false);
    input.update();
    hold(input, b, SDL_GAMEPAD_BUTTON_SOUTH, true);
    input.update();
    CHECK(input.pad(0).held(Button::Cross));
    hold(input, b, SDL_GAMEPAD_BUTTON_SOUTH, false);
    unplug(input, b);
}

// One controller and the keyboard: the keyboard plays on port 1 and only there, stays there while
// player 1's controller is gone, and gives way to a second controller once that is pressed.
void test_the_keyboard_is_player_two() {
    Input input;
    SDL_JoystickID a = attach("a");

    pump(input);
    tap(input, a);
    CHECK(input.keyboard_player() == -1);
    input.set_local_players(2);
    CHECK(input.keyboard_player() == 1);
    hold_key(input, SDL_SCANCODE_SPACE, true);
    CHECK(input.pad(1).held(Button::Cross) && !input.pad(0).held(Button::Cross));
    CHECK(port_of(input, a) == 0);
    unplug(input, a);
    CHECK(input.pad(1).held(Button::Cross) && !input.pad(0).held(Button::Cross));
    a = attach("a");
    pump(input);
    CHECK(port_of(input, a) == 0);
    CHECK(input.keyboard_player() == 1);

    const SDL_JoystickID b = attach("b");

    pump(input);
    input.update();
    CHECK(port_of(input, b) == 1);
    CHECK(input.pad(1).held(Button::Cross));
    tap(input, b);
    CHECK(input.keyboard_player() == -1);
    CHECK(!input.pad(1).held(Button::Cross) && !input.pad(0).held(Button::Cross));
    // The mods' keyboard plays as player 1: the key player 2 still holds is not held there.
    CHECK(input.keyboard_mouse().keys[SDL_SCANCODE_SPACE] == 0);
    hold_key(input, SDL_SCANCODE_SPACE, false);
    hold_key(input, SDL_SCANCODE_SPACE, true);
    CHECK(input.keyboard_mouse().keys[SDL_SCANCODE_SPACE] == 3);  // held, and went down
    hold_key(input, SDL_SCANCODE_SPACE, false);
    unplug(input, a);
    unplug(input, b);
}

// A second player joins while a key is held: it is not pressed on their pad until pressed again. A
// mod (the built-in keyboard and mouse) having taken player 1's keyboard changes nothing for them.
void test_a_key_held_as_player_two_joins() {
    Input input;
    const SDL_JoystickID a = attach("a");

    input.set_keyboard_table(false);
    pump(input);
    hold_key(input, SDL_SCANCODE_SPACE, true);
    // The controller is what player 1 used last, so the keyboard is player 2's.
    tap(input, a);
    input.set_local_players(2);
    input.update();
    CHECK(!input.pad(1).held(Button::Cross));
    hold_key(input, SDL_SCANCODE_SPACE, false);
    hold_key(input, SDL_SCANCODE_SPACE, true);
    CHECK(input.pad(1).held(Button::Cross));
    // Player 2 leaves with it held: it is not player 1's, on the pad or for the mods.
    input.set_local_players(1);
    input.update();
    CHECK(!input.pad(0).held(Button::Cross) && !input.pad(1).held(Button::Cross));
    CHECK(input.keyboard_mouse().keys[SDL_SCANCODE_SPACE] == 0);
    hold_key(input, SDL_SCANCODE_SPACE, false);
    unplug(input, a);
}

// Which device is in use is player 1's alone: player 2's controller and keys do not change it, nor
// put the on-screen pad away under player 1's thumbs.
void test_player_two_does_not_switch_the_device() {
    Input input;
    const SDL_JoystickID a = attach("a");
    const SDL_JoystickID b = attach("b");

    join_two(input, a, b);
    hold_key(input, SDL_SCANCODE_W, true);  // the built-in keyboard and mouse, player 1's
    hold_key(input, SDL_SCANCODE_W, false);
    CHECK(input.active_device() == ActiveDevice::KeyboardMouse);
    tap(input, b);
    CHECK(input.active_device() == ActiveDevice::KeyboardMouse);
    tap(input, a);
    CHECK(input.active_device() == ActiveDevice::Gamepad);
    touch_cross(input, true);
    touch_cross(input, false);
    tap(input, b);
    CHECK(input.touch_pad().visible());
    tap(input, a);
    CHECK(!input.touch_pad().visible());
    // Player 2 on the keyboard.
    unplug(input, b);
    CHECK(input.keyboard_player() == 1);
    touch_cross(input, true);
    touch_cross(input, false);
    hold_key(input, SDL_SCANCODE_W, true);
    hold_key(input, SDL_SCANCODE_W, false);
    CHECK(input.active_device() == ActiveDevice::Gamepad);
    CHECK(input.touch_pad().visible());
    // Nor does the mouse, which is nobody's then.
    click(input);
    CHECK(input.active_device() == ActiveDevice::Gamepad);
    unplug(input, a);
}

// Player 1 was on the keyboard and mouse, a controller connected, as the second player joins and
// has the keyboard: player 1 is on the controller at once.
void test_player_one_leaves_the_keyboard_to_player_two() {
    Input input;
    const SDL_JoystickID a = attach("a");

    pump(input);
    tap(input, a);
    click(input);
    CHECK(input.active_device() == ActiveDevice::KeyboardMouse);
    input.set_local_players(2);
    CHECK(input.keyboard_player() == 1);
    CHECK(input.active_device() == ActiveDevice::Gamepad);
    input.set_local_players(1);
    click(input);
    CHECK(input.active_device() == ActiveDevice::KeyboardMouse);
    unplug(input, a);
}

// A touch screen and one controller, no keyboard: the finger that plays is player 1's and the
// controller player 2's, what was held on it not pressed there; the next controller is player 1's.
void test_the_screen_beside_one_controller() {
    Input input;
    SDL_JoystickID a = attach("a");

    pump(input);
    tap(input, a);
    input.set_local_players(2);
    CHECK(port_of(input, a) == 0);
    CHECK(input.player_input(0) == PlayerInput::Controller);
    CHECK(input.player_input(1) == PlayerInput::None);
    hold(input, a, SDL_GAMEPAD_BUTTON_EAST, true);
    touch_cross(input, true);
    CHECK(input.pad(0).held(Button::Cross) && !input.pad(0).held(Button::Circle));
    CHECK(!input.pad(1).held(Button::Cross) && !input.pad(1).held(Button::Circle));
    hold(input, a, SDL_GAMEPAD_BUTTON_EAST, false);
    CHECK(port_of(input, a) == 1);
    CHECK(input.player_input(0) == PlayerInput::Touch);
    CHECK(input.player_input(1) == PlayerInput::Controller);
    // Both at once, and the controller back after it was gone.
    hold(input, a, SDL_GAMEPAD_BUTTON_WEST, true);
    input.update();
    CHECK(input.pad(0).held(Button::Cross) && !input.pad(0).held(Button::Square));
    CHECK(input.pad(1).held(Button::Square) && !input.pad(1).held(Button::Cross));
    unplug(input, a);
    a = attach("a");
    pump(input);
    CHECK(port_of(input, a) == 1);
    touch_cross(input, false);
    const SDL_JoystickID b = attach("b");

    pump(input);
    CHECK(port_of(input, a) == 1 && port_of(input, b) == 0);
    unplug(input, a);
    unplug(input, b);
}

// Player 1 was on the touch screen as the second player joins: the one controller is player 2's
// before anybody touches or presses again.
void test_player_two_joins_a_player_on_the_screen() {
    Input input;
    const SDL_JoystickID a = attach("a");

    pump(input);
    tap(input, a);
    touch_cross(input, true);
    touch_cross(input, false);
    CHECK(port_of(input, a) == 0);
    input.set_local_players(2);
    CHECK(port_of(input, a) == 1);
    unplug(input, a);
}

// Each player's motors play on their own controller, and player 1's leaving stops nothing of
// player 2's.
void test_rumble_stays_with_its_player() {
    Input input;
    Felt first;
    Felt second;
    Felt again;
    const SDL_JoystickID a = attach("a", &first);
    const SDL_JoystickID b = attach("b", &second);

    join_two(input, a, b);
    input.set_motors(1, {false, 200});
    input.update();
    SDL_Delay(16);
    input.set_motors(1, {false, 200});
    input.update();
    CHECK(second.low > 0 && first.low == 0);
    unplug(input, a);
    input.set_motors(0, {false, 200});
    input.set_motors(1, {false, 200});
    input.update();
    CHECK(second.low > 0);
    // Back, player 1's is told again.
    const SDL_JoystickID back = attach("a", &again);

    pump(input);
    input.update();
    SDL_Delay(16);
    input.set_motors(0, {false, 200});
    input.set_motors(1, {});
    input.update();
    CHECK(again.low > 0);
    input.stop_rumble();
    CHECK(again.low == 0 && second.low == 0);
    unplug(input, back);
    unplug(input, b);
}

// A quick tap reaches the player who made it, however often the other's port is read; Start on one
// controller and Select on the other are no chord, both on player 2's are.
void test_taps_and_the_chord_are_each_players_own() {
    Input input;
    const SDL_JoystickID a = attach("a");
    const SDL_JoystickID b = attach("b");

    join_two(input, a, b);
    hold(input, b, SDL_GAMEPAD_BUTTON_SOUTH, true);
    hold(input, b, SDL_GAMEPAD_BUTTON_SOUTH, false);
    input.update();
    CHECK(!input.pad(0).held(Button::Cross) && input.pad(1).held(Button::Cross));
    input.taps_read(0);
    input.update();
    CHECK(input.pad(1).held(Button::Cross));
    input.taps_read(1);
    input.update();
    CHECK(!input.pad(1).held(Button::Cross));

    input.set_menu_chord(true);
    hold(input, a, SDL_GAMEPAD_BUTTON_START, true);
    hold(input, b, SDL_GAMEPAD_BUTTON_BACK, true);
    input.update();
    CHECK(!input.take_menu_chord());
    hold(input, a, SDL_GAMEPAD_BUTTON_START, false);
    hold(input, b, SDL_GAMEPAD_BUTTON_BACK, false);
    input.update();
    hold(input, b, SDL_GAMEPAD_BUTTON_START, true);
    hold(input, b, SDL_GAMEPAD_BUTTON_BACK, true);
    input.update();
    CHECK(input.take_menu_chord());
    hold(input, b, SDL_GAMEPAD_BUTTON_START, false);
    hold(input, b, SDL_GAMEPAD_BUTTON_BACK, false);
    unplug(input, a);
    unplug(input, b);
}

// The controllers change hands in the menu while two play: the button that chose the new one is not
// pressed in the game, and each keeps what the settings gave them when those go back.
void test_the_settings_swap_two_players() {
    Input input;
    const SDL_JoystickID a = attach("a");
    const SDL_JoystickID b = attach("b");

    join_two(input, a, b);
    openrac::platform::Players players = openrac::platform::default_players();

    players.wants[0] = {input.devices()[1].id};
    hold(input, b, SDL_GAMEPAD_BUTTON_EAST, true);
    input.set_players(players);
    input.hold_back_held();  // the menu closes
    input.update();
    CHECK(!input.pad(0).held(Button::Circle) && !input.pad(1).held(Button::Circle));
    hold(input, b, SDL_GAMEPAD_BUTTON_EAST, false);
    CHECK(port_of(input, a) == 1 && port_of(input, b) == 0);
    input.set_players(openrac::platform::default_players());
    CHECK(port_of(input, a) == 1 && port_of(input, b) == 0);
    unplug(input, a);
    unplug(input, b);
}

// What each player plays with, as a game's menus ask: a controller by its name, the keyboard, the
// touch screen, or nothing.
void test_what_each_player_plays_with() {
    Input input;

    CHECK(input.player_input(0) == PlayerInput::None && input.controller(0) == nullptr);
    CHECK(input.player_input(-1) == PlayerInput::None && input.controller(-1) == nullptr);
    CHECK(input.player_input(2) == PlayerInput::None && input.controller(2) == nullptr);
    // A keyboard is there once a key is pressed, where the system lists none.
    hold_key(input, SDL_SCANCODE_W, true);
    hold_key(input, SDL_SCANCODE_W, false);
    CHECK(input.player_input(0) == PlayerInput::Keyboard);
    CHECK(input.player_input(1) == PlayerInput::None);

    const SDL_JoystickID a = attach("First pad");

    pump(input);
    tap(input, a);
    CHECK(input.player_input(0) == PlayerInput::Controller);
    CHECK(input.controller(0) != nullptr && input.controller(0)->name == "First pad");
    CHECK(input.player_input(1) == PlayerInput::None);
    input.set_local_players(2);
    CHECK(input.player_input(1) == PlayerInput::Keyboard);

    const SDL_JoystickID b = attach("Second pad");

    pump(input);
    CHECK(input.player_input(1) == PlayerInput::Controller);
    CHECK(input.controller(1) != nullptr && input.controller(1)->name == "Second pad");
    touch_cross(input, true);
    touch_cross(input, false);
    CHECK(input.player_input(0) == PlayerInput::Touch);
    unplug(input, a);
    unplug(input, b);
}

// The number of players is held to the game's ports, and the same number again changes nothing.
void test_the_same_count_does_nothing() {
    Input input;

    CHECK(input.local_players() == 1);
    input.set_local_players(0);
    CHECK(input.local_players() == 1);
    input.set_local_players(4);
    CHECK(input.local_players() == 2);
    CHECK(input.take_devices_changed());
    input.set_local_players(2);
    CHECK(!input.take_devices_changed());
}

// A game drawn while everything is unplugged and plugged in at random keeps its ports apart: no
// controller plays on both, and each player's own is on their port whenever it is connected.
void test_controllers_coming_and_going_at_random() {
    Input input;

    const char* const names[] = {"a", "b"};
    SDL_JoystickID ids[] = {attach("a"), attach("b")};
    std::uint32_t random = 1;

    join_two(input, ids[0], ids[1]);

    // Three hundred steps, each one controller unplugged, plugged in, or pressed.
    for (int step = 0; step < 300; ++step) {
        random = random * 1'103'515'245u + 12'345u;  // the C standard's example generator
        const std::size_t n = (random >> 16) & 1u;
        const bool press = ((random >> 17) & 1u) != 0;

        g_now_ms += 700;

        // Gone: back. There: pressed or unplugged.
        if (ids[n] == 0) {
            ids[n] = attach(names[n]);
            pump(input);
        } else if (press) {
            tap(input, ids[n]);
        } else {
            unplug(input, ids[n]);
            ids[n] = 0;
        }

        // Each one connected is on its own player's port.
        for (std::size_t p = 0; p < 2; ++p) {
            CHECK(ids[p] == 0 || port_of(input, ids[p]) == static_cast<int>(p));
        }
    }

    // The test's gamepads do not outlive it.
    for (const SDL_JoystickID id : ids) {
        // Still plugged in.
        if (id != 0) {
            unplug(input, id);
        }
    }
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
    // SDL's dummy driver shows nothing, lists no keyboard and gives its window the focus. It
    // wins over SDL_VIDEO_DRIVER, which CI sets to a real one.
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE);

    // Without SDL's gamepads and a window to have the keyboard, no check can run.
    if (!SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window* const window = SDL_CreateWindow("two players", 64, 64, 0);

    CHECK(window != nullptr && SDL_GetKeyboardFocus() == window);
    test_standing_still_keeps_the_port();
    test_a_controller_comes_back_to_its_player();
    test_two_of_one_model_come_back();
    test_a_dock_gives_its_port_away();
    test_one_player_goes_on_with_their_own();
    test_a_moved_controller_presses_nothing_held();
    test_the_keyboard_is_player_two();
    test_a_key_held_as_player_two_joins();
    test_player_two_does_not_switch_the_device();
    test_player_one_leaves_the_keyboard_to_player_two();
    test_the_screen_beside_one_controller();
    test_player_two_joins_a_player_on_the_screen();
    test_rumble_stays_with_its_player();
    test_taps_and_the_chord_are_each_players_own();
    test_the_settings_swap_two_players();
    test_what_each_player_plays_with();
    test_the_same_count_does_nothing();
    test_controllers_coming_and_going_at_random();
    SDL_DestroyWindow(window);
    SDL_Quit();

    return openrac::test::result();
}
