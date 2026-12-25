// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The keyboard and SDL's gamepads, turned into the two DualShock 2 ports the
// game reads (pad.h). By default port 0 is the first gamepad, or the keyboard
// while there is none, and port 1 the second gamepad; the players' controllers
// and the keyboard can be chosen (players.h). A gamepad counts from its first
// press, ahead of those not pressed yet (a dock's or a keyboard's device that SDL
// also lists as one), and one pressed while port 0's has been left alone for two
// seconds takes port 0 (the player picked up another controller). While two
// players share the screen (set_local_players()) no port changes hands that way:
// each keeps what they play with. Gamepad buttons are read by position, so the
// bottom face button is Cross on any controller unless the player binds it
// otherwise.
//
// Default keyboard (by key position, whatever the layout):
//
//   left stick  W A S D        right stick  I J K L
//   d-pad       arrow keys     Cross Space, Square F, Circle E, Triangle R
//   L1 Left Shift, R1 Q, L2 1, R2 3, L3 C, R3 V, Start Return, Select Backspace
//
// What presses each control is the player's controls (bindings.h, docs/port/CONTROLS.md), the
// defaults above included. A touch screen gets an on-screen pad (touch_pad.h), always on port 0.
// A mod may take the keyboard (mod interface 1.2, openrac_api.take_input): the table then stops,
// and the mod presses pad 0's buttons itself from the keyboard and mouse state below
// (KeyboardMouse), which is read for it every frame.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "platform/active_device.h"
#include "platform/bindings.h"
#include "platform/gyro.h"
#include "platform/menu_chord.h"
#include "platform/mouse_rate.h"
#include "platform/pad.h"
#include "platform/players.h"
#include "platform/rumble.h"
#include "platform/touch_pad.h"

union SDL_Event;
struct SDL_Gamepad;
struct SDL_Sensor;

namespace openrac::platform {

// The game's pad ports.
inline constexpr int kPadPorts = 2;
inline constexpr std::size_t kKeyCount = 512;  // SDL scancodes, which are USB HID usages

// The keyboard and mouse for the tick about to run, as a mod reads them (openrac_mod.h's
// openrac_input has the same meaning, field by field).
struct KeyboardMouse {
    std::uint32_t tick = 0;                      // counts the reads, one a tick
    std::array<std::uint8_t, kKeyCount> keys{};  // bit 0 held, bit 1 went down since the last tick
    std::uint32_t mouse_held = 0;     // SDL_BUTTON_*MASK: left 1, middle 2, right 4, x1 8, x2 16
    std::uint32_t mouse_pressed = 0;  // the buttons that went down since the last tick
    float mouse_dx = 0.0f, mouse_dy = 0.0f;  // the motion since the last tick, in pixels
    float wheel_x = 0.0f, wheel_y = 0.0f;    // notches; y > 0 away from the player
    bool focused = false;   // the window has the keyboard; with it false, nothing is held
    bool captured = false;  // the cursor is captured (relative mouse mode)
};

// A controller connected now, as the controls window and the launcher name it.
struct Device {
    std::string id;    // stable from one run to the next (players.h)
    std::string name;  // SDL's name for it ("DualSense Wireless Controller")
    int player = -1;   // the player it is, 0 or 1; -1 none
};

// What a player plays with now, as a game's menus show it (Input::player_input()); numbered as
// openrac_game_player_input() answers (openrac/game_host.h).
enum class PlayerInput : std::uint8_t {
    None,        // nothing: a controller has to be connected
    Controller,  // the player's controller (Input::controller())
    Keyboard,    // the keyboard, with the mouse for player 1
    Touch        // the touch screen
};

// Apply the port's default keyboard table to a pad: `keys` is indexed by SDL scancode, as
// SDL_GetKeyboardState returns it. A stick key overrides the stick's axis.
void apply_keyboard(Pad& pad, std::span<const bool> keys);

static_assert(kPlayers == kPadPorts);

// All of the player's input: the gamepads, the keyboard and mouse, the on-screen pad and the gyro,
// read into the game's pads; and the game's rumble, played back on them.
class Input {
public:
    // No gamepad yet: they arrive as SDL's events.
    Input() = default;
    // Stops the rumble and closes every gamepad and sensor it opened.
    ~Input();
    // One Input owns the SDL devices; it is not copied.
    Input(const Input&) = delete;
    // Not assigned, for the same reason.
    Input& operator=(const Input&) = delete;

    // Every SDL event goes through here (gamepads arriving and leaving).
    void handle_event(const SDL_Event& event);

    // Read the keyboard and gamepads into the pads; once per game frame,
    // after the events.
    void update();

    // Read the pads again from what SDL holds now, right before the game's tick reads them: the
    // gamepads' state brought up to date, the keyboard's and the on-screen pad's as the last
    // events left them. The mods' keyboard and mouse and the motors stay update()'s.
    void refresh_pads();

    // The pad the game reads on `port`, as the last read left it.
    [[nodiscard]] const Pad& pad(int port) const { return m_pads[static_cast<std::size_t>(port)]; }

    // The game has read the port's pad: the buttons tapped since (taps) count no more.
    void taps_read(int port);

    // The game's motor values for a port (sent each time it reads the pad). update() plays them
    // on the player's gamepad, or the phone. Not renewed for kMotorHoldNs: both motors off.
    void set_motors(int port, const MotorCommand& command);

    // Motor values of another source than the game (a mod's, openrac_api.set_motors), `owner`
    // telling the sources apart: held as the game's are (kMotorHoldNs) and played with them, each
    // motor the stronger of the game's and every source's (stronger()).
    void set_extra_motors(const void* owner, int port, const MotorCommand& command);

    // Forgets an owner's motor values (a mod unloaded): its motors stop. Null forgets every
    // owner's.
    void drop_extra_motors(const void* owner);

    // The last motor values, and what was sent to the pad (for tests and tools).
    [[nodiscard]] const MotorCommand& motors(int port) const {
        return m_motors[static_cast<std::size_t>(port)].command;
    }

    // What a port's motors play now: the game's values and every other source's still held,
    // combined.
    [[nodiscard]] MotorCommand motors_now(int port) const;

    // What was last sent to a port's motors.
    [[nodiscard]] const RumbleOutput& rumble_output(int port) const {
        return m_rumble[static_cast<std::size_t>(port)].sent;
    }

    // Stops all rumble now.
    void stop_rumble();

    // The keyboard and mouse as update() last read them, for the mods.
    [[nodiscard]] const KeyboardMouse& keyboard_mouse() const { return m_km; }

    // The mouse's motion since update() last read it: what the next tick will turn the camera by
    // (frontend/mouse_turn.h).
    void pending_mouse(float& dx, float& dy) {
        pull_raw_mouse();
        dx = m_dx;
        dy = m_dy;
    }

    // How fast the mouse moves now, in its units a second (mouse_rate.h).
    void mouse_rate(float& vx, float& vy) const;

    // Gyro aiming (gyro.h): the options, from the keyboard and mouse's settings. The gyro read is
    // player 1's gamepad's, or on a phone or handheld without one the device's own.
    void set_gyro_options(const GyroOptions& options);

    // The gyro's turn as update() last read it (yaw > 0 left, pitch > 0 up, radians), and whether a
    // gyro is read at all.
    [[nodiscard]] float gyro_yaw() const { return m_gyro_yaw; }

    // The turn up, as gyro_yaw() gives the turn left.
    [[nodiscard]] float gyro_pitch() const { return m_gyro_pitch; }

    // Whether a gyro is read at all.
    [[nodiscard]] bool gyro_available() const {
        return m_gyro_pad != nullptr || m_device_gyro != nullptr;
    }

    // The gyro's turn since update() last read it: what the next tick will turn the camera by.
    void pending_gyro(float& yaw, float& pitch) const { m_gyro.peek(yaw, pitch); }

    // Which device the player uses now, the gamepad or the keyboard and mouse (active_device.h).
    [[nodiscard]] ActiveDevice active_device() const { return m_switch.active(); }

    // The device switch itself, for the frontend to tell it about the cursor (settle()).
    DeviceSwitch& device_switch() { return m_switch; }

    // What each player's keys and gamepad press from now on (bindings.h), by player: the next read
    // uses them. What is held on a player's controller as theirs change, and the keys held as the
    // keyboard's player's change, are held back until let go (bindings.h's Latch).
    void set_bindings(const std::array<Bindings, kPadPorts>& bindings);

    // What each player's controller and the keyboard hold now reads as let go until it is let go
    // indeed: a menu closed with its button, B or Esc does not also press them in the game.
    void hold_back_held();

    // Typing into the game (a game's on-screen keyboard is up): while on, the keyboard's table
    // presses no button (the gamepads still do), SDL's text input is on in the window that has
    // the keyboard, and what is typed is queued for take_typed(). Off drops what was not taken
    // and holds back the keys still held (hold_back_held()), so the Return that ended the typing
    // is not also Start.
    void set_typing(bool on);

    // Whether typing is on.
    [[nodiscard]] bool typing() const { return m_typing; }

    // Takes up to `max` of the codes typed, oldest first: a character's Unicode code point, or
    // 8 Backspace, 9 Tab, 10 Return and 27 Escape (repeats included). Returns how many.
    int take_typed(std::uint32_t* out, int max);

    // Start+Select opens the port's menu (menu_chord.h): while on, every port's pair is taken from
    // the game. take_menu_chord() says whether a pair was pressed since it was last asked.
    void set_menu_chord(bool on);
    // Whether a pair was pressed on any port since the last call.
    bool take_menu_chord();

    // What presses each control on `port` now.
    [[nodiscard]] const Bindings& bindings(int port) const {
        return m_bindings[static_cast<std::size_t>(port)];
    }

    // Which controller each player reads (players.h): applied at once, and again whenever a
    // controller connects or leaves.
    void set_players(const Players& players);

    // The players' choice of controllers, as set_players() last gave it.
    [[nodiscard]] const Players& players() const { return m_players; }

    // How many players share the screen now, held to 1..kPadPorts; one at first. With two, each
    // keeps what they play with (players.h's Seats): no controller changes ports, one that leaves
    // comes back to its player, player 2 has the keyboard while they have no controller, and what
    // player 2 presses does not change which device player 1 uses. The same count again does
    // nothing, so a game may say it every frame.
    void set_local_players(int count);

    // The players sharing the screen, as set_local_players() last gave them.
    [[nodiscard]] int local_players() const { return m_local_players; }

    // What `port`'s player plays with now; None for a port the game does not have.
    [[nodiscard]] PlayerInput player_input(int port) const;

    // The controller `port` reads, null for none or for a port the game does not have. It is good
    // until the next event.
    [[nodiscard]] const Device* controller(int port) const;

    // The controllers connected, in the order they were, with the player each is.
    [[nodiscard]] const std::vector<Device>& devices() const { return m_devices; }

    // Says whether a controller connected or left, or the players changed, since the last call.
    bool take_devices_changed();

    // What controller `index` of devices() holds now, read from SDL (the controls window's live
    // view); nothing held for one that is gone.
    [[nodiscard]] PadInputs read_device(std::size_t index) const;

    // The controls window's "press a button": from begin_capture() every player's pad reads as
    // nothing held, and the first pad input pressed on any controller (a button, a trigger past
    // its threshold, a stick past most of the way) that was not already held is kept for
    // take_captured(). end_capture() lets the pads go again.
    void begin_capture();
    // Ends the capture; the pads read again.
    void end_capture();
    // Reads the controllers for the capture now. update() does it each frame the game runs; the
    // menu calls this too, as the game waits (update() is not called) while the menu is open.
    void poll_capture();

    // Whether a capture is under way.
    [[nodiscard]] bool capturing() const { return m_capturing; }

    // The input the capture caught, once; nothing until one is pressed.
    std::optional<Binding> take_captured() { return std::exchange(m_captured, std::nullopt); }

    // The player the keyboard is, -1 none.
    [[nodiscard]] int keyboard_player() const { return m_assignment.keyboard; }

    // False: the keyboard table no longer presses its player's buttons (a mod took the keyboard).
    void set_keyboard_table(bool on) { m_keyboard_table = on; }

    // The game's dead zone on its sticks' axes (pad.h): the sticks are pushed out past it. None by
    // default.
    void set_stick_dead_zone(const StickDeadZone& dead_zone) { m_dead_zone = dead_zone; }

    // Whether the cursor is captured now (the frontend sets it: SDL's relative mouse mode).
    void set_captured(bool captured);

    // A scripted run (OPENRAC_KEYS) drives a window that may never get the focus (a hidden test
    // client): its keys and clicks count as the focused window's.
    void set_scripted() { m_scripted = true; }

    // The on-screen pad, which adds to port 0 (touch_pad.h). The frontend tells it the window's
    // shape and draws it while it is visible.
    TouchPad& touch_pad() { return m_touch; }

    // The gamepad `port` reads, null for none.
    [[nodiscard]] SDL_Gamepad* gamepad(int port) const;

private:
    // Plays the game's motor commands (update()): each port's shaper, then its gamepad, or for
    // port 0 without one the device's vibrator.
    void play_rumble();
    // The device's own vibrator (a phone's), opened the first time it is needed; null if none.
    SDL_Haptic* device_vibrator();

    // A gamepad SDL has opened, with what the port notes about it.
    struct Connected {
        SDL_Gamepad* gamepad = nullptr;  // SDL's handle, closed when it leaves
        std::uint64_t active_ns = 0;     // SDL's time of its last press or stick pushed well out
        // Each button pressed since the game last read the pad: how many more reads it counts as
        // held. A press let go before the game's read (a quick tap while the frames are slow)
        // still reaches the game.
        std::array<std::uint8_t, SDL_GAMEPAD_BUTTON_COUNT> tapped{};
    };

    // About a tenth of a second at 60 reads a second: a tap the game never asked about (a
    // pause, a menu) does not turn up later.
    static constexpr std::uint8_t kTapReads = 6;
    // How long port 0's gamepad is left alone before another one pressed takes the port.
    static constexpr std::uint64_t kHandOverNs = 2'000'000'000;

    // The gamepad with SDL's id `which`, or m_gamepads.end().
    std::vector<Connected>::iterator find(std::uint32_t which);  // SDL_JoystickID
    // The mouse's own motion (raw_mouse.h) added to the gathered motion while the cursor is
    // captured, where SDL's is not the device's; dropped otherwise.
    void pull_raw_mouse();
    // A gamepad SDL found (SDL's id `which`): opened, given its id and its device, and the
    // players assigned again. One SDL cannot open is left out.
    void gamepad_added(std::uint32_t which);  // SDL_JoystickID
    // A gamepad that left (SDL's id `which`): closed, and what the port noted about it (its
    // sticks' gates, its motors, the gyro read on it) forgotten; the players assigned again.
    void gamepad_removed(std::uint32_t which);  // SDL_JoystickID
    // A gamepad's sensor sample (`event`): the gyro's or the accelerometer's of the gamepad
    // whose gyro is read; any other is dropped.
    void gamepad_sensor(const SDL_Event& event);
    // A device sensor's sample (`event`), read while no gamepad's gyro is and the device has its
    // own: put on the screen's axes, then the gyro's or the accelerometer's.
    void device_sensor(const SDL_Event& event);
    // A real finger going down on (or moving over) the screen, for the on-screen pad; a finger
    // SDL makes of the mouse is dropped.
    void finger_event(const SDL_Event& event);
    // A key going down: noted for this frame and the device switch (not a repeat), and the
    // on-screen pad put away.
    void key_down(const SDL_Event& event);
    // Text typed while typing is on (set_typing()): its characters queued as code points.
    void text_input(const SDL_Event& event);
    // A gamepad's button going down: shown to the game for a few reads at least, the gamepad
    // maybe moved up the ports, and the on-screen pad put away.
    void gamepad_button_down(const SDL_Event& event);
    // The mouse moving: gathered until the next update(), unless the mouse's own motion stands
    // in for it; a finger or a pen SDL reports as the mouse is dropped.
    void mouse_motion(const SDL_Event& event);
    // One of the mouse's five buttons going down, gathered until the next update().
    void mouse_button_down(const SDL_Event& event);
    // The wheel turning, gathered until the next update(); a real wheel switches to the mouse.
    void mouse_wheel(const SDL_Event& event);
    // A gamepad's stick or trigger moving: pushed well out, it notes the gamepad as used and
    // puts the on-screen pad away.
    void gamepad_axis(const SDL_Event& event);
    // A gamepad's button pressed at SDL's time `ns`: the gamepad may move up the ports.
    void pressed(std::uint32_t which, std::uint64_t ns);
    // Moves the gamepad at from to to, its device with it (the others keep their order).
    void move_gamepad(std::size_t from, std::size_t to);

    // Works out again which controller each player reads, and the devices' players.
    void assign_players();
    // The connected controllers' ids, in the order of m_devices.
    [[nodiscard]] std::vector<std::string> controller_ids() const;
    // The id of the gamepad `g` that has just connected (SDL's id `which`), noted in m_seen.
    std::string new_controller_id(std::uint32_t which, SDL_Gamepad* g);  // SDL_JoystickID
    // Each port's gamepad now, null for none.
    [[nodiscard]] std::array<SDL_Gamepad*, kPadPorts> port_gamepads() const;
    // After assign_players() gave a port another gamepad than it had (`was`, port_gamepads()): what
    // is held on that gamepad reads as let go until it is, as it was not pressed for this player.
    void hold_back_moved(const std::array<SDL_Gamepad*, kPadPorts>& was);
    // Puts the controllers the players had while two played first, in the players' order, so one
    // player going on alone reads the same one.
    void order_by_player();
    // Whether the gamepad with SDL's id `which` speaks for player 1: any does while one plays.
    [[nodiscard]] bool plays_first(std::uint32_t which) const;  // SDL_JoystickID
    // Whether two play and the keyboard is player 2's: neither it nor the mouse is player 1's then.
    [[nodiscard]] bool second_has_keyboard() const;
    // Whether there is a keyboard to play on: SDL lists one, or a key was pressed (Android lists
    // none).
    [[nodiscard]] bool keyboard_there() const;
    // While two play: a press on the on-screen pad gives player 1's gamepad to a player 2 who has
    // nothing to play with (Seats::play_on_screen()).
    void follow_touch();
    // Starts `port`'s sticks and what is held back afresh, if `g` is another gamepad than it read.
    void take_port(int port, SDL_Gamepad* g);
    // Holds back the keys and the mouse's buttons held now, from the pads and from the mods.
    void hold_back_keyboard_mouse();

    // Works out again which gyro is read (set_gyro_options), its sensors on and the others off.
    void choose_gyro();
    // Opens the device's own first gyro and first accelerometer, where the sensor subsystem
    // starts, and starts the filter over. Called on Android and iOS only.
    void open_device_sensors();
    // Closes the device's own gyro and accelerometer. Called on Android and iOS only.
    void close_device_sensors();
    // A sample of the gyro read: its button, then the filter.
    void gyro_sample(const float* data, std::uint64_t ns);

    // The keys as the pad reads them now: those held while the window has the keyboard and no
    // system key is held, noted as the last read, then those held back since the bindings
    // changed read as let go.
    std::array<bool, kKeyCount> read_keyboard();
    // Shows each button of `g` tapped since the game's last read as held in `inputs`, one read
    // less each time. A gamepad the port did not open has none.
    void show_taps(SDL_Gamepad* g, PadInputs& inputs);
    // Reads gamepad `g` into `pad` for `port` (refresh_pads): its taps and labels, its sticks'
    // gates (afresh for another gamepad on the port), what is held back, then its bindings.
    void read_port_gamepad(int port, SDL_Gamepad* g, Pad& pad);

    // One read of the capture: the first pad input pressed that was not held.
    void capture_step();

    std::array<Pad, kPadPorts> m_pads{};  // the pads the game reads, one a port

    // The game's motor commands, and when each was given (SDL's ns).
    struct Motors {
        MotorCommand command;  // what the motors are to play
        std::uint64_t ns = 0;  // when it was given; 0 never
    };

    // How long a motor value stays valid (games resend it every frame).
    static constexpr std::uint64_t kMotorHoldNs = 200'000'000;
    // Each command to the pad lasts kRumbleMs and is resent every kRumbleRenewNs, so the pad
    // stops by itself if frames stop.
    static constexpr std::uint32_t kRumbleMs = 250;
    static constexpr std::uint64_t kRumbleRenewNs = 100'000'000;
    std::array<Motors, kPadPorts> m_motors{};  // the game's commands, one a port

    // The other sources' motor commands (set_extra_motors): one per owner and port.
    struct ExtraMotors {
        const void* owner = nullptr;  // the source, told apart by this address
        int port = 0;                 // the port it plays on
        Motors motors;                // its command and when it was given
    };

    std::vector<ExtraMotors> m_extra_motors;  // every other source's commands

    // What a port's motors play at `now`: the game's and every other source's still held.
    [[nodiscard]] MotorCommand motors_at(int port, std::uint64_t now) const;

    // Per port: the shaper, the gamepad it plays on, and what was sent when.
    struct Rumble {
        RumbleShaper shaper;             // the port's motors over time
        SDL_Gamepad* gamepad = nullptr;  // the gamepad it plays on, null for none
        bool vibrator = false;           // played on the device's vibrator
        float vibrator_sent = 0.0f;      // the strength last sent to the vibrator
        RumbleOutput sent;               // what was last sent
        std::uint64_t sent_ns = 0;       // when it was sent
    };

    // Moves each port whose device changed to where it plays now (`now_on`: its gamepad, null
    // for none; `vibrator_on`: the device's vibrator): the old pad stops unless another port
    // plays on it now, the vibrator stops, and the port starts from rest.
    void retarget_rumble(
        const std::array<SDL_Gamepad*, kPadPorts>& now_on,
        const std::array<bool, kPadPorts>& vibrator_on
    );
    // Sends `out` to gamepad `g`: both motors, and its triggers while `triggers` asks or while
    // `sent` (what was last sent) has them playing, to stop them.
    void rumble_gamepad(
        SDL_Gamepad* g, const RumbleOutput& out, const RumbleOutput& sent, bool triggers
    );
    // Sends `out` to the device's vibrator for port `r`, as one motor in steps of 1/8. False
    // when the step is the one last sent and no renewal is due (`renew`): nothing is sent.
    bool vibrate(Rumble& r, const RumbleOutput& out, bool renew);

    std::array<Rumble, kPadPorts> m_rumble{};  // each port's rumble
    std::uint64_t m_rumble_ns = 0;             // the last play_rumble()
    SDL_Haptic* m_vibrator = nullptr;          // the device's own vibrator, null for none
    bool m_vibrator_tried = false;             // the vibrator was looked for already
    // The gamepads in port order: first those used so far (the first m_used), then the others in
    // the order they came. A gamepad pressed takes port 0 when port 0's has been left alone for
    // kHandOverNs (or was never used). While two play, m_seats says whose each is instead.
    std::vector<Connected> m_gamepads;                        // as m_devices, index for index
    std::size_t m_used = 0;                                   // gamepads pressed so far
    std::vector<Device> m_devices;                            // the controllers, for the menus
    Players m_players = default_players();                    // the players' choices
    Assignment m_assignment = assign(default_players(), {});  // who reads what now
    int m_local_players = 1;                                  // the players sharing the screen
    Seats m_seats;                                            // who keeps what while two play
    std::vector<SeenController> m_seen;                       // the controllers seen, by place
    bool m_key_seen = false;                                  // a key was pressed to play with
    bool m_devices_changed = true;                            // for take_devices_changed()
    // The capture: under way, what each controller held when it began (or since, until let go),
    // and what was pressed.
    bool m_capturing = false;
    std::vector<std::vector<Binding>> m_capture_held;
    std::optional<Binding> m_captured;
    // Each port's sticks, left and right, as their gamepad has shown them (pad.h), and the gamepad
    // that showed it: another one on the port starts afresh.
    std::array<std::array<StickGate, 2>, kPadPorts> m_gates{};
    // What presses each control, by port.
    std::array<Bindings, kPadPorts> m_bindings{default_bindings(), default_bindings()};
    // What each port's gamepad and the keyboard held at the last read, and what was held back when
    // the bindings last changed.
    std::array<PadInputs, kPadPorts> m_last{};
    std::array<Latch, kPadPorts> m_latch{};
    std::array<bool, kKeyCount> m_last_keys{};
    std::array<bool, kKeyCount> m_key_latch{};
    std::array<SDL_Gamepad*, kPadPorts> m_gates_of{};  // the gamepad m_gates were learnt on
    TouchPad m_touch;                                  // the on-screen pad, on port 0
    bool m_menu_chord_on = false;                      // Start+Select opens the menu
    std::array<MenuChord, kPadPorts> m_menu_chord{};   // each port's Start+Select
    KeyboardMouse m_km;                                // the keyboard and mouse for the mods
    bool m_keyboard_table = true;                      // the keyboard presses its player's pad
    // Typing (set_typing()): on, whether it was this that turned SDL's text input on, and the
    // codes typed and not taken yet.
    bool m_typing = false;
    bool m_started_text = false;
    std::vector<std::uint32_t> m_typed;
    StickDeadZone m_dead_zone;  // the game's own stick dead zone
    // Gathered from the events between two update()s.
    std::array<std::uint8_t, kKeyCount> m_went_down{};
    // Keys held back from the mods' table (m_km) until let go, as m_key_latch holds them back from
    // the pad: hold_back_held() fills both.
    std::array<bool, kKeyCount> m_mod_key_latch{};
    // The mouse's buttons held back alike, a bit each: a click that gives the window back its focus.
    std::uint32_t m_mouse_latch = 0;
    bool m_scripted = false;  // set_scripted
    std::uint32_t m_mouse_went_down = 0;
    float m_dx = 0.0f, m_dy = 0.0f, m_wheel_x = 0.0f, m_wheel_y = 0.0f;
    MouseRate m_rate;       // the motion counted in m_dx and m_dy, with its time
    DeviceSwitch m_switch;  // which device the player uses now
    // Gyro aiming: the filter, the gamepad read (or the device's sensors), the sensor it reads on
    // that gamepad (SDL_SensorType), and the turn update() last took.
    GyroAim m_gyro;
    SDL_Gamepad* m_gyro_pad = nullptr;
    SDL_Gamepad* m_gyro_for = nullptr;  // player 1's gamepad when the gyro was chosen
    int m_gyro_sensor = 0;
    int m_accel_sensor = 0;
    SDL_Sensor* m_device_gyro = nullptr;
    SDL_Sensor* m_device_accel = nullptr;
    // The device's sensors were looked for already. Read on Android and iOS only; the header
    // cannot test the platform (it does not include SDL), so the member is kept everywhere.
    [[maybe_unused]] bool m_sensors_tried = false;
    float m_gyro_yaw = 0.0f;    // the turn left update() last took
    float m_gyro_pitch = 0.0f;  // the turn up update() last took
};

}  // namespace openrac::platform
