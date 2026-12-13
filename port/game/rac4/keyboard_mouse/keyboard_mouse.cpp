// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Keyboard and mouse for Ratchet: Deadlocked (NTSC-U), built into the port (keyboard_mouse.h).
// Uses the shared settings, binds, key-to-stick, mouse-to-right-stick, quick-select ring,
// menu direction repeat, latch, and pad report merging from game/common/keyboard_mouse/
// (core.hpp, kbm.hpp), with Deadlocked's Lock-Strafe button mapping and level-0 menu detection.

#include "keyboard_mouse.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "common/env.h"
#include "game/common/keyboard_mouse/core.hpp"
#include "openrac/game_host.h"
#include "openrac/keys.h"
#include "openrac/mod.hpp"

namespace {

using kbm::Action;
using kbm::Context;

constexpr std::uint32_t kNoTick = 0xFFFFFFFFu;
constexpr float kTicksPerSecond = 60.0f;

// The player's state word (the Battledome bolt crank's, measured: 55 while Ratchet holds the bolt
// with his wrench, 22 when a hit knocks him off it). The bolt turns as the left stick goes round,
// at most 0.062 rad a tick, and needs 3.5 turns in one hold.
constexpr std::uint32_t kPlayerState = 0x2304D0u;
constexpr std::int32_t kStateBoltCrank = 55;
// How far the crank's stick goes round each tick while A or D is held: faster than the bolt's
// own limit, so the bolt turns at full speed.
constexpr float kCrankStep = 0.15f;

openrac::Mod* s_mod = nullptr;
kbm::Settings s_set;
kbm::Virtual s_pad;
kbm::KeyStick s_keys;
kbm::MouseLook s_look;
kbm::RingPointer s_ring;
kbm::Latch s_latch;
kbm::Pulser s_pulses;
kbm::MenuDirections s_dirs;
std::array<kbm::Repeat, 4> s_wasd_dirs{};
bool s_ring_open = false;
float s_crank_angle = 0.0f;
std::uint32_t s_tick = kNoTick;
kbm::Capture s_capture;

// Deadlocked's D-pad in play (openrac-mod.json, section "D-pad"; rac4 only). The bots' commands are
// the pad's D-pad (Left: EMP blast, Down: regroup or revive, Right: hack, Up: a further command),
// and the keyboard mod takes the keyboard from the port's own keys, so without keys of their own
// those commands cannot be given. The arrows are free in play (in menus they are the
// menu_* actions, which only count out of play), so they are the defaults.
struct PadKey {
    const char* key;       // the setting's key in openrac-mod.json
    const char* fallback;  // its default, as the manifest's
    std::uint16_t button;  // the pad button it presses
};

constexpr std::array<PadKey, 4> kPadKeys = {{
    {"dpad_up", "ArrowUp", kbm::kUp},
    {"dpad_down", "ArrowDown", kbm::kDown},
    {"dpad_left", "ArrowLeft", kbm::kLeft},
    {"dpad_right", "ArrowRight", kbm::kRight},
}};

// Pad key i's bit in the tick's held set, after the actions' own bits: the latch (a key held as the
// game changes screen waits to be let go) then holds them back as it does an action's.
constexpr kbm::ActionSet pad_bit(std::size_t i) {
    return kbm::ActionSet{1} << (kbm::kActionCount + static_cast<int>(i));
}

static_assert(kbm::kActionCount + static_cast<int>(kPadKeys.size()) <= 64);

std::array<kbm::Binds, kPadKeys.size()> s_pad_binds{};

// Deadlocked defaults layered on top of the shared manifest defaults when the user has not
// rebound QuickSelect: Q (and Right click) are Triangle - Quick Select and the game's "use"
// (teleporters) - and Q no longer resets the camera; Aim (L1) stays unbound, since L1 was the
// owner's jump on Right click. Left Shift walks when Strafe is not separately bound.
void apply_rac4_defaults(kbm::Settings& s) {
    auto& binds = s.binds.binds;

    const auto idx = [](Action a) {
        return static_cast<std::size_t>(a);
    };
    // The bind table's names (openrac/keys.h): "KeyQ", not "Q" (which reads as no key).
    static const int kKeyQ = openrac_bind_from_name("KeyQ");
    static const int kShiftLeft = openrac_bind_from_name("ShiftLeft");
    static const int kAltLeft = openrac_bind_from_name("AltLeft");

    // Quick Select still has the shared default, Right click alone: Q joins it.
    if (binds[idx(Action::QuickSelect)][0] == OPENRAC_BIND_MOUSE_RIGHT
        && binds[idx(Action::QuickSelect)][1] == 0) {
        binds[idx(Action::QuickSelect)] = {kKeyQ, OPENRAC_BIND_MOUSE_RIGHT};

        // Q was Camera Reset in the shared defaults; it is Quick Select now, so Camera Reset gives
        // it up.
        if (binds[idx(Action::CameraReset)][0] == kKeyQ) {
            binds[idx(Action::CameraReset)] = {0, 0};
        }
    }

    // Strafe and Walk are still the shared defaults: Left Shift becomes Walk (Alt Left stays its
    // second key) and Strafe is left unbound.
    if (binds[idx(Action::Strafe)][0] == kShiftLeft && binds[idx(Action::Walk)][0] == kAltLeft) {
        binds[idx(Action::Walk)] = {kShiftLeft, kAltLeft};
        binds[idx(Action::Strafe)] = {0, 0};
    }
}

// The D-pad keys' binds from their settings, warning of one that is also bound to an action of play
// (it would press both).
void read_pad_binds(openrac::Mod& mod) {
    // Each D-pad key's binds are read from its own setting.
    for (std::size_t i = 0; i < kPadKeys.size(); ++i) {
        kbm::Binds& binds = s_pad_binds[i];

        // A text that is not a valid bind list falls back to the key's default.
        if (!kbm::parse_binds(kbm::text_setting(mod, kPadKeys[i].key), binds)) {
            kbm::parse_binds(kPadKeys[i].fallback, binds);
        }

        // Every key bound to this D-pad key is checked against the actions of play.
        for (int bind : binds) {
            // An unbound slot (0) clashes with nothing.
            for (int a = 0; bind != 0 && a < kbm::kActionCount; ++a) {
                const auto& action = s_set.binds.binds[static_cast<std::size_t>(a)];

                // Only an action of play clashes: the D-pad key would press its button as well as
                // the action.
                if (kbm::kActions[static_cast<std::size_t>(a)].group == kbm::Group::Play
                    && (action[0] == bind || action[1] == bind)) {
                    mod.warn(
                        std::string(openrac_bind_to_name(bind)) + " is bound to both "
                        + kPadKeys[i].key + " and " + kbm::kActions[static_cast<std::size_t>(a)].key
                        + ": it does both"
                    );
                }
            }
        }
    }
}

void read_settings(openrac::Mod& mod) {
    s_set = kbm::read_settings(mod, kTicksPerSecond);
    apply_rac4_defaults(s_set);
    read_pad_binds(mod);
}

// Whether one of a D-pad key's binds is held, or went down since the last tick. The same rule as
// a play action's (kbm::bind_counts): the keyboard's always, the mouse's only in play with the
// cursor captured, nothing while the port's overlay has the input.
bool pad_key_active(const kbm::Binds& binds, const kbm::TickInput& t) {
    // The port's overlay has the input, so no D-pad key counts.
    if (t.in->overlay != 0) {
        return false;
    }

    // One active bind is enough for the key to count.
    for (int bind : binds) {
        // A mouse bind counts only in play with the cursor captured; the key is down, or went down
        // since the last tick.
        if (bind != 0 && (!kbm::is_mouse(bind) || t.play)
            && (openrac_bind_held(t.in, bind) || openrac_bind_pressed(t.in, bind))) {
            return true;
        }
    }

    return false;
}

// Deadlocked's frontend (00_multiplayer_menu.elf) reports overlay <= 0 across title/menus;
// treat <= 0 as Menu so Space/Enter confirm (Cross), Esc/Backspace go back (Triangle),
// and arrows/WASD drive the d-pad. Level > 0 is gameplay.
Context where_is_game() {
    return openrac_guest_overlay() <= 0 ? Context::Menu : Context::Play;
}

// Whether any bind in `b` is held or pressed this tick (used for E = Circle interact in Play).
bool any_key_active(const kbm::Binds& b, const openrac_input* in) {
    // The port's overlay has the input, so no key counts as active.
    if (in->overlay != 0) {
        return false;
    }

    // One active bind is enough for the action to count.
    for (int code : b) {
        // Mouse binds do not count here: the key is held, or went down since the last tick.
        if (code != 0 && !kbm::is_mouse(code)
            && (openrac_bind_held(in, code) || openrac_bind_pressed(in, code))) {
            return true;
        }
    }

    return false;
}

// Deadlocked Lock-Strafe button mapping in Play; delegates out-of-play contexts to kbm::buttons_for.
std::uint16_t rac4_buttons_for(Context where, kbm::ActionSet held, const openrac_input* in) {
    // Outside play the shared menu mapping decides the buttons.
    if (where != Context::Play) {
        std::uint16_t menu = kbm::buttons_for(where, held, /*dialog_kind=*/1);

        // Deadlocked's front end never reads as Title or Movie here, so nothing else would press
        // Start there: Enter (and Space) also press it, for "Press Start" and to skip a movie.
        if ((held & (kbm::bit(Action::MenuConfirm) | kbm::bit(Action::Jump))) != 0) {
            menu = static_cast<std::uint16_t>(menu | kbm::kStart);
        }

        return menu;
    }

    const auto on = [&](Action a) {
        return (held & kbm::bit(a)) != 0;
    };
    std::uint16_t b = 0;

    const auto set = [&](bool when, std::uint16_t button) {
        // A button is pressed only while the action it stands for is held.
        if (when) {
            b = static_cast<std::uint16_t>(b | button);
        }
    };

    set(on(Action::Jump), kbm::kCross);
    // Triangle while Quick Select is held: the game's Quick Select, and "use" on a teleporter pad.
    set(on(Action::QuickSelect), kbm::kTriangle);
    set(on(Action::Fire), kbm::kR1);  // Lock-Strafe primary fire
    set(on(Action::Aim), kbm::kL1);   // Lock-Strafe aim / ADS
    set(on(Action::Wrench), kbm::kSquare);
    set(on(Action::Crouch) || on(Action::Strafe), kbm::kL2);
    set(on(Action::R2), kbm::kR2);
    set(any_key_active(s_set.binds.of(Action::MenuCircle), in), kbm::kCircle);  // E = interact
    set(on(Action::Map), kbm::kSelect);
    set(on(Action::Pause), kbm::kStart);

    // The D-pad: the bots' commands.
    for (std::size_t i = 0; i < kPadKeys.size(); ++i) {
        set((held & pad_bit(i)) != 0, kPadKeys[i].button);
    }

    return b;
}

void step(const openrac_input* in, const kbm::PadState& pad) {
    const Context where = where_is_game();

    static const bool kScriptedHidden = [] {
        const auto h = openrac::env::value(openrac::env::Var::Hidden);
        const auto k = openrac::env::value(openrac::env::Var::Keys);
        return h && !h->empty() && k && !k->empty();
    }();
    s_capture.update(*s_mod, s_set.capture, where == Context::Play && !kScriptedHidden, in);

    kbm::TickInput t;

    t.in = in;
    t.where = where;
    kbm::where_mouse_counts(t);

    // A scripted run with a hidden window never has the cursor captured, so the mouse's play binds
    // would not count; count them as if it were.
    if (kScriptedHidden && where == Context::Play && in->overlay == 0) {
        t.play = true;
    }

    kbm::ActionSet raw_held = kbm::actions_held(s_set.binds, t);

    // A D-pad key joins the held set after the actions' bits, so the latch treats it as it does an
    // action.
    for (std::size_t i = 0; i < kPadKeys.size(); ++i) {
        // A D-pad key counts when one of its binds is held or went down since the last tick.
        if (pad_key_active(s_pad_binds[i], t)) {
            raw_held |= pad_bit(i);
        }
    }

    const kbm::ActionSet held = s_latch.filter(where, raw_held);

    s_pad = kbm::Virtual{};
    s_pad.held = rac4_buttons_for(where, held, in);

    // Out of play the keys move the menu's cursor (the arrows and WASD as the D-pad) and nothing of
    // play carries over; the step ends here.
    if (where != Context::Play) {
        s_ring_open = false;
        s_ring.reset();
        s_look.reset();
        s_dirs.step(s_set.binds, t, held, /*wheel_steps=*/true, s_pulses, s_pad);
        constexpr std::array<Action, 4> kMoveDirs =
            {Action::MoveForward, Action::MoveBack, Action::MoveLeft, Action::MoveRight};
        constexpr std::array<std::uint16_t, 4> kPadDirs =
            {kbm::kUp, kbm::kDown, kbm::kLeft, kbm::kRight};

        // W, A, S and D also press the D-pad, each repeating while held as the menu's own
        // directions do.
        for (std::size_t i = 0; i < kMoveDirs.size(); ++i) {
            // A repeat that fires this tick presses the matching D-pad direction.
            if (s_wasd_dirs[i].step((held & kbm::bit(kMoveDirs[i])) != 0)) {
                s_pad.held = static_cast<std::uint16_t>(s_pad.held | kPadDirs[i]);
            }
        }

        kbm::left_stick(t, held, /*ring=*/false, s_set, s_ring, s_keys, s_pad);
        return;
    }

    s_dirs.reset();
    s_wasd_dirs = {};
    s_pulses.clear();

    const bool ring = (held & kbm::bit(Action::QuickSelect)) != 0;

    // The Quick Select opened this tick: its pointer starts at the centre.
    if (ring && !s_ring_open) {
        s_ring.reset();
    }

    s_ring_open = ring;

    kbm::left_stick(t, held, ring, s_set, s_ring, s_keys, s_pad);

    // The bolt crank wants the left stick turned in circles, which keys cannot do: while Ratchet
    // holds a bolt, A turns a full-tilt stick round one way and D the other.
    const bool left = (held & kbm::bit(Action::MoveLeft)) != 0;
    const bool right = (held & kbm::bit(Action::MoveRight)) != 0;

    // The crank turns only while Ratchet holds the bolt and exactly one of A and D is held; both or
    // neither turns nothing.
    if (left != right && s_mod->memory().read<std::int32_t>(kPlayerState) == kStateBoltCrank) {
        s_crank_angle += left ? kCrankStep : -kCrankStep;
        s_pad.left_x = std::cos(s_crank_angle);
        s_pad.left_y = std::sin(s_crank_angle);
    }

    const bool aiming = (held & kbm::bit(Action::Aim)) != 0;
    const kbm::GyroLook gyro = kbm::gyro_look(t, s_set, aiming);

    // The mouse or the gyro turns the camera, unless the Quick Select is open (the mouse points at
    // a slot then) or the gamepad's right stick already does.
    if (!ring && (t.play || gyro.on) && !pad.look) {
        // Deadlocked's positive pad right-stick X turns the camera right, so mouse X keeps that
        // same sign. Gyro yaw already follows the pad convention.
        const float dx = (t.play ? in->mouse_dx : 0.0f) + gyro.dx;
        const float dy = (t.play ? in->mouse_dy : 0.0f) + gyro.dy;

        // Deadlocked's Lock-Strafe right stick is rate-based. A three-tick filter softens sparse
        // mouse events on both axes while returning smoothly to centre and never fighting a pad.
        s_look.step_rate(dx, dy, s_set.look);
        s_pad.right_x = s_look.x;
        s_pad.right_y = s_look.y;
    } else {
        s_look.reset();
    }
}

void on_pad(int port, std::uint8_t* report, int size) {
    // A controller's right stick pushed out of its rest always wins over the mouse: whatever the
    // tick's first read said (kbm::PadState::look), this read's own report decides, so the mouse
    // never writes over a stick the player is holding.
    const bool pad_look =
        port == 0 && size >= kbm::kMinReportSize
        && (std::abs(report[2] - kbm::kStickRestByte) > kbm::kPadLookDeadBytes
            || std::abs(report[3] - kbm::kStickRestByte) > kbm::kPadLookDeadBytes);
    const std::uint8_t right_x = size > 2 ? report[2] : kbm::kStickRestByte;
    const std::uint8_t right_y = size > 3 ? report[3] : kbm::kStickRestByte;

    kbm::on_pad(*s_mod, port, report, size, s_tick, s_pad, step);

    // A right stick out of its rest wins: the bytes the pad sent go back over what the mouse wrote.
    if (pad_look) {
        report[2] = right_x;
        report[3] = right_y;
    }
}

void load(openrac::Mod& mod) {
    // This mod is for Deadlocked only.
    if (mod.game() != "rac4") {
        throw openrac::Error("this is Deadlocked's keyboard and mouse");
    }

    // The port must offer the keyboard and mouse (interface 1.3).
    if (!mod.has_input()) {
        throw openrac::Error("needs OpenRAC with mod interface 1.3 (the keyboard and mouse)");
    }

    s_mod = &mod;
    read_settings(mod);
    s_pad = kbm::Virtual{};
    s_keys = kbm::KeyStick{};
    s_look.reset();
    s_ring.reset();
    s_latch = kbm::Latch{};
    s_pulses.clear();
    s_dirs.reset();
    s_wasd_dirs = {};
    s_ring_open = false;
    s_crank_angle = 0.0f;
    s_tick = kNoTick;
    s_capture.reset();

    mod.take_input(OPENRAC_INPUT_KEYBOARD | OPENRAC_INPUT_MOUSE);
    mod.on_settings([] { read_settings(*s_mod); });
    mod.on_pad([](int port, std::uint8_t* report, int size) { on_pad(port, report, size); });
    mod.info("keyboard and mouse on Ratchet: Deadlocked (" + std::string(mod.version()) + ")");
}

}  // namespace

namespace openrac::keyboard_mouse {

void query(openrac_mod_info* info) {
    info->api_major = OPENRAC_MOD_API_MAJOR;
    info->api_minor = OPENRAC_MOD_API_MINOR;
    info->id = "keyboard-mouse";
    info->version = "2.3.0";
}

int load(const openrac_api* api, openrac_mod* mod) {
    return openrac::detail::load_built_in(api, mod, "keyboard-mouse", ::load);
}

}  // namespace openrac::keyboard_mouse
