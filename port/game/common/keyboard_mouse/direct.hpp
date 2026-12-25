// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the games whose mouse turns their cameras itself share (Going Commando, Up Your Arsenal):
// the state every tick keeps, the Quick Select, the weapon keys, the cameras the mouse turns (a
// follow camera and a first-person one) and reading their vectors from game memory. A game's
// keyboard_mouse.cpp says where its cameras keep what the mouse turns.

#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "game/common/keyboard_mouse/core.hpp"
#include "game/common/keyboard_mouse/kbm.hpp"
#include "openrac/game_host.h"
#include "openrac/mod.hpp"

namespace kbm {

// A tick number that stands for none yet.
inline constexpr std::uint32_t kNoTick = 0xFFFFFFFFu;
// The console's main RAM, 32 MiB (documented).
inline constexpr std::uint32_t kRamBytes = 32u << 20;
// The lowest address of a game's own data, above the kernel's and the program's start.
inline constexpr std::uint32_t kGameDataStart = 0x00100000u;
// A camera hook seen within this many ticks is still running.
inline constexpr std::uint32_t kCameraSeenTicks = 2;
// How long an item the keys asked for stands for the one in hand while he takes it out, so that a
// second notch of the wheel goes on from it (a weapon switch takes about half a second).
inline constexpr std::uint32_t kAskedTicks = 30u;

// ---- Game memory ----

// Whether `address` and the `bytes` after it lie in the game's data.
inline bool in_ram(std::uint32_t address, std::uint32_t bytes) {
    return address >= kGameDataStart && address < kRamBytes - bytes;
}

// Reads the three floats at guest address `a` as a vector.
inline Vec3 read_vec(const openrac::Memory& m, std::uint32_t a) {
    return {m.read<float>(a), m.read<float>(a + 4u), m.read<float>(a + 8u)};
}

// Writes `v` as three floats at guest address `a`.
inline void write_vec(const openrac::Memory& m, std::uint32_t a, Vec3 v) {
    m.write<float>(a, v.x);
    m.write<float>(a + 4u, v.y);
    m.write<float>(a + 8u, v.z);
}

// Whether every part of `v` is a finite number.
inline bool finite(Vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// The game's ticks a second: the PAL discs' 50, the others' 60.
inline float ticks_per_second(const openrac::Mod& mod) {
    return mod.version() == "pal" ? 50.0f : 60.0f;
}

// ---- Where the game is ----

// The tick's input `in` with where the game is: the on-screen pad's context (`touch`, null when
// unknown), the keyboard and mouse's context for it (`context_of`), and where the mouse counts.
// `Tick` is the game's tick, a TickInput with a `touch` name and, if it likes, a `hint`.
template <class Tick, class ContextOf>
Tick touch_tick(const openrac_input* in, ContextOf context_of) {
    Tick t;

    t.in = in;
    const char* hints[OPENRAC_TOUCH_HINTS_MAX] = {};

    // No touch hook, or no context from it: where the game is stays unknown.
    if (openrac_game_touch == nullptr || openrac_game_touch(&t.touch, hints) < 0) {
        t.touch = nullptr;
        hints[0] = nullptr;
    }

    // A game whose tick asks for the context's first hint gets it.
    if constexpr (requires { t.hint; }) {
        t.hint = hints[0];
    }

    t.where = context_of(t.touch);
    where_mouse_counts(t);

    return t;
}

// The pad's buttons for the actions `held` where the game is (`where`): a dialog's Escape is
// Triangle (back), never Cross, which could answer yes.
inline std::uint16_t buttons_with_dialog(Context where, ActionSet held) {
    const bool dialog_escape = where == Context::Dialog && (held & bit(Action::Pause)) != 0;
    std::uint16_t buttons =
        buttons_for(where, dialog_escape ? held & ~bit(Action::Pause) : held, -1);

    // Escape in a dialog is Triangle, which goes back.
    if (dialog_escape) {
        buttons = static_cast<std::uint16_t>(buttons | kTriangle);
    }

    return buttons;
}

// ---- The tick's state ----

// What the keys and the mouse hold from tick to tick.
struct PlayState {
    Virtual pad;                   // The pad the keys and mouse make.
    KeyStick keys;                 // The movement keys' stick.
    MouseLook look;                // The mouse as the right stick.
    RingPointer ring;              // The mouse pointing in the Quick Select.
    Latch latch;                   // Keys held across a change of place.
    Pulser pulses;                 // Menu steps still queued.
    MenuDirections dirs;           // The menu directions.
    bool ring_open = false;        // The Quick Select ring was open at the last tick.
    std::uint32_t tick = kNoTick;  // The tick now, kNoTick before the first.
    Capture capture;               // Holds the cursor in the window while in play.

    // Resets it all, as at a new load.
    void reset() { *this = PlayState{}; }

    // Starts tick `t` of game `mod`: the cursor captured in play, and the actions held, with keys
    // held across a change of place left out. `changed` says whether the place changed since the
    // last tick; a change drops every menu step still queued.
    ActionSet begin(openrac::Mod& mod, const Settings& s, const TickInput& t, bool& changed) {
        capture.update(mod, s.capture, t.where == Context::Play, t.in);
        changed = latch.last != t.where;
        const ActionSet held = latch.filter(t.where, actions_held(s.binds, t));

        // A new place drops every press still queued from the last one.
        if (changed) {
            pulses.clear();
        }

        return held;
    }

    // The first pad's report from game `mod`, read at the host's pad read (`port`, the `size`
    // bytes of `report`): `step(in, pad)` once a tick, then the keys' and mouse's pad merged in
    // (kbm::on_pad).
    template <class Step>
    void read_pad(openrac::Mod& mod, int port, std::uint8_t* report, int size, Step step) {
        on_pad(mod, port, report, size, tick, pad, step);
    }

    // Out of `play` the menu directions of the actions `held` step by pulses into `v` (the wheel
    // too when `wheel_steps`); in play none are left queued.
    // NOLINTNEXTLINE(readability-function-size): 6 parameters; the tick's binds, actions and pad
    void menu_steps(
        const Bindings& binds,
        const TickInput& t,
        ActionSet held,
        bool wheel_steps,
        bool play,
        Virtual& v
    ) {
        // Out of play the directions step; in play the queue is dropped.
        if (!play) {
            dirs.step(binds, t, held, wheel_steps, pulses, v);
        } else {
            pulses.clear();
        }
    }

    // The Quick Select: Triangle held while its bind is, the mouse pointing the left stick into
    // `v`, else the movement keys. Returns whether the ring is open.
    bool quick_select(const TickInput& t, ActionSet held, const Settings& s, Virtual& v) {
        const bool open = t.where == Context::Play && (held & bit(Action::QuickSelect)) != 0;

        // The ring opens with its pointer at the middle.
        if (open && !ring_open) {
            ring.reset();
        }

        ring_open = open;
        left_stick(t, held, open, s, ring, keys, v);

        return open;
    }
};

// The data a moby `moby` keeps its own state in (its +0x70, as every game's mobys do), read from
// game memory `m`.
inline std::uint32_t moby_vars(const openrac::Memory& m, std::uint32_t moby) {
    return m.read<std::uint32_t>(moby + 0x70u);
}

// ---- The weapon keys ----

// The item ids in the Quick Select's slots at `slots` in game memory `m` (one 32-bit id each, 0 for
// an empty one).
inline std::array<std::int32_t, kQuickSelectSlots> slots_at(
    const openrac::Memory& m, std::uint32_t slots
) {
    std::array<std::int32_t, kQuickSelectSlots> out{};

    // Each slot is a 32-bit item id, one after another.
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = m.read<std::int32_t>(slots + static_cast<std::uint32_t>(4 * i));
    }

    return out;
}

// The number keys, the wheel and Last weapon: which Quick Select item to ask the game for.
struct WeaponKeys {
    std::int32_t asked = 0;              // The item the keys asked for last.
    std::uint32_t asked_tick = kNoTick;  // The tick they asked at.
    std::int32_t seen = 0;               // The item in hand at the last tick.
    std::int32_t previous = 0;           // The one in hand before it, for Last weapon.

    // Returns the item to ask for at tick `tick` (0 for none): the item of a number key's slot,
    // else the next one round for the wheel, else the item held before for Last weapon. `slots`
    // are the Quick Select's items, `held` the one in hand. An item asked for and not yet in hand
    // stands for the one in hand, so two notches go two on, and is asked for again: the hero drops
    // a request made while he is still switching.
    std::int32_t pick(
        const Bindings& binds,
        const TickInput& t,
        const std::array<std::int32_t, kQuickSelectSlots>& slots,
        std::int32_t held,
        std::uint32_t tick
    ) {
        // The item before the one in hand, for Last weapon. An empty hand is no weapon.
        if (held != seen) {
            previous = seen != 0 ? seen : previous;
            seen = held;
        }

        const bool asking = asked != 0 && asked != held && asked_tick != kNoTick
                            && tick - asked_tick <= kAskedTicks;
        std::int32_t item = 0;

        // The first number key pressed this tick names its slot's item.
        for (int n = 0; n < kQuickSelectSlots && item == 0; ++n) {
            const auto a = static_cast<Action>(static_cast<int>(Action::Weapon1) + n);

            // Weapon1 to Weapon8 follow each other, one per slot.
            if (pressed_now(binds, t, a)) {
                item = slots[static_cast<std::size_t>(n)];
            }
        }

        // One slot on wins over one back.
        const int step = pressed_now(binds, t, Action::WeaponNext)   ? 1
                         : pressed_now(binds, t, Action::WeaponPrev) ? -1
                                                                     : 0;

        // No number key: the wheel takes the next item round from the one in hand.
        if (item == 0 && step != 0) {
            item = cycle_item(slots, asking ? asked : held, step);
        }

        // Neither: Last weapon takes the item held before this one.
        if (item == 0 && pressed_now(binds, t, Action::WeaponLast)) {
            item = previous;
        }

        // An empty slot, or the item already in hand, changes nothing.
        return item != 0 && (item != held || asking) ? item : 0;
    }

    // Whether an item asked for is still on its way to the hand, which holds `held`, at tick `tick`.
    [[nodiscard]] bool asking(std::int32_t held, std::uint32_t tick) const {
        return asked != 0 && asked != held && asked_tick != kNoTick
               && tick - asked_tick <= kAskedTicks;
    }

    // Notes that the game was asked for `item` at tick `tick`.
    void asked_for(std::int32_t item, std::uint32_t tick) {
        asked = item;
        asked_tick = tick;
    }
};

// ---- The cameras ----

// The cameras the mouse turns itself: a follow camera and a first-person one. Each tick the mouse's
// motion goes to the one that ran lately (the game's hook for it noted the tick), else it is the
// right stick. The hooks take the motion when the game turns the camera.
struct DirectCameras {
    float follow_dx = 0.0f;               // The follow camera's motion since its last turn.
    float follow_dy = 0.0f;               // Its motion down.
    std::uint32_t follow_tick = kNoTick;  // The tick it last ran at.
    bool follows = false;                 // The mouse turns the follow camera itself now.
    float aim_dx = 0.0f;                  // The first-person camera's motion since its last turn.
    float aim_dy = 0.0f;                  // Its motion down.
    std::uint32_t aim_tick = kNoTick;     // The tick it last ran at.
    bool aims = false;                    // The mouse turns the first-person camera now.
    OrbitTilt tilt;                       // The tilt the mouse holds on the follow camera.
    OrbitLocks follow_locks;              // What the game locked at the follow camera's turn.
    Vec3 follow_up = kWorldUp;            // The axis the follow camera turned about last.
    bool gyro_on = false;       // The gyro aimed at the last tick: the frames between follow it.
    bool mouse_counts = false;  // The mouse counted at the last tick (cursor captured in play).
    bool pad_look = false;      // The pad's right stick has the camera.
    float tick_yaw = 0.0f;      // The mouse's turn since the last frame (mouse_turn.h's tick_yaw).

    // Resets it all, as at a new load.
    void reset() { *this = DirectCameras{}; }

    // Whether what turns by the stick now, no camera of the mouse's own, reads its up and down as a
    // speed (a vehicle's gun), not as a held tilt.
    bool stick_speed = false;

    // Whether a camera last seen at `seen` still runs at tick `now`.
    static bool running(std::uint32_t seen, std::uint32_t now) {
        return seen != kNoTick && now - seen <= kCameraSeenTicks;
    }

    // The tick's motion for the cameras: whether the mouse (or the gyro) looks, and how far.
    struct Motion {
        bool looks = false;  // The mouse or the gyro turns a camera this tick.
        float dx = 0.0f;     // The motion across, screen pixels.
        float dy = 0.0f;     // The motion down.
    };

    // The mouse and the gyro this tick `now`: the mouse counts with the cursor captured in play,
    // the gyro wherever it aims ("only while aiming": first person, or L2 or R2 in `buttons`).
    // Nothing turns with the Quick Select open (`ring`) or the pad's stick turning (`pad`). The
    // mouse turns by `mouse_scale`; with the picture `mirrored` the motion across turns round,
    // so the view still turns the way the mouse moves.
    // NOLINTNEXTLINE(readability-function-size): 8 parameters; the tick's input and its settings
    Motion motion(
        const TickInput& t,
        const Settings& s,
        bool ring,
        bool pad,
        std::uint16_t buttons,
        float mouse_scale,
        bool mirrored,
        std::uint32_t now
    ) {
        const bool aiming = running(aim_tick, now) || (buttons & (kL2 | kR2)) != 0;
        const GyroLook gyro = ring ? GyroLook{} : gyro_look(t, s, aiming);
        Motion m;

        gyro_on = gyro.on;
        mouse_counts = t.play;
        m.looks = (t.play || gyro.on) && !ring && !pad;
        m.dx = (t.play ? t.in->mouse_dx * mouse_scale : 0.0f) + gyro.dx;
        m.dy = (t.play ? t.in->mouse_dy * mouse_scale : 0.0f) + gyro.dy;
        m.dx = mirrored ? -m.dx : m.dx;

        return m;
    }

    // Sets which camera the mouse turns this tick `now`: with the mouse looking (`looks`, the pad's
    // stick not: `pad`), the first-person camera when it runs, else the follow camera when it runs.
    void choose(bool looks, bool pad, std::uint32_t now) {
        const bool first_person = running(aim_tick, now);

        pad_look = pad;
        aims = looks && first_person;
        follows = looks && running(follow_tick, now) && !first_person;
    }

    // A camera's motion since its last turn, taken by its hook.
    struct Taken {
        bool turns = false;  // The mouse turns this camera now.
        float dx = 0.0f;     // The motion across.
        float dy = 0.0f;     // The motion down.
    };

    // Takes the follow camera's motion and notes tick `now` as its last.
    Taken take_follow(std::uint32_t now) {
        const Taken t{follows, follow_dx, follow_dy};

        follow_tick = now;
        follow_dx = follow_dy = 0.0f;
        return t;
    }

    // Takes the first-person camera's motion and notes tick `now` as its last.
    Taken take_aim(std::uint32_t now) {
        const Taken t{aims, aim_dx, aim_dy};

        aim_tick = now;
        aim_dx = aim_dy = 0.0f;
        return t;
    }

    // The tick's motion `m` to the camera the mouse turns, the pad's stick turning them or not
    // (`pad`) at tick `now`: choose, then route.
    // NOLINTNEXTLINE(readability-function-size): 7 parameters; one tick's mouse and its targets
    void apply(
        const TickInput& t,
        const Motion& m,
        bool pad,
        std::uint32_t now,
        MouseLook& look,
        const Settings& s,
        Virtual& v
    ) {
        choose(m.looks, pad, now);
        route(t, m.looks, m.dx, m.dy, look, s, v);
    }

    // Gives the mouse's motion (`dx`, `dy`) to the camera it turns: the first-person one, the
    // follow one, or with the mouse looking (`looks`) the right stick into `v` (`look`, turned by
    // `s`). Out of play the stick rests.
    // NOLINTNEXTLINE(readability-function-size): 7 parameters; one tick's mouse and its targets
    void route(
        const TickInput& t,
        bool looks,
        float dx,
        float dy,
        MouseLook& look,
        const Settings& s,
        Virtual& v
    ) {
        // A motion that is no number (a device's bad report) turns nothing, or the camera goes NaN.
        if (!std::isfinite(dx) || !std::isfinite(dy)) {
            dx = 0.0f;
            dy = 0.0f;
        }

        // First person, then the follow camera, then any other camera.
        if (aims) {
            aim_dx += dx;
            aim_dy += dy;
            follow_dx = follow_dy = 0.0f;
            look.reset();
        } else if (follows) {
            follow_dx += dx;
            follow_dy += dy;
            aim_dx = aim_dy = 0.0f;
            look.reset();
        } else {
            follow_dx = follow_dy = 0.0f;
            aim_dx = aim_dy = 0.0f;
            tilt.held = tilt.held && (t.play || gyro_on) && !pad_look;

            // Any other camera gets the mouse as the right stick; out of play the stick rests.
            if (looks) {
                look.step(dx, dy, stick_speed, s.look);
                v.right_x = look.x;
                v.right_y = look.y;
            } else if (t.where != Context::Play) {
                look.reset();
            }
        }
    }

    // The turn the frames between ticks show for mouse motion the next tick has not read yet
    // (`dx`, `dy`; frontend/mouse_turn.h), while the mouse turns a camera itself and Low-latency
    // mouse camera is on (else the frames are the interpolated camera). The first-person camera
    // turns about `aim_up` within `aim_limit` (its `aim_locks`), the follow camera about follow_up
    // within `follow_limit`; with the picture `mirrored` the motion across turns round. Returns
    // false, and nothing in `out`, when the frames take no turn.
    // NOLINTNEXTLINE(readability-function-size): 9 parameters; both cameras' axes and limits
    bool frame_turn(
        float dx,
        float dy,
        const Settings& s,
        bool mirrored,
        Vec3 aim_up,
        OrbitLocks aim_locks,
        float aim_limit,
        float follow_limit,
        openrac::frontend::MouseTurn* out
    ) {
        const float yaw = tick_yaw;

        tick_yaw = 0.0f;

        // Low-latency mouse camera off, no camera the mouse turns, or the pad's stick.
        if (!s.low_latency || (!follows && !aims) || pad_look) {
            return false;
        }

        add_pending_gyro(gyro_on, mouse_counts, s, dx, dy);
        dx = mirrored ? -dx : dx;

        // First person turns about its own up; the follow camera about the axis it turned on.
        if (aims) {
            direct_turn(dx, dy, s.look, aim_up, aim_locks, aim_limit, true, out);
        } else {
            direct_turn(dx, dy, s.look, follow_up, follow_locks, follow_limit, false, out);
        }

        out->tick_yaw = yaw;
        return true;
    }

    // Turns the follow camera's two arms (the one it wants, the one it eases towards) by the
    // mouse's motion (`dx`, `dy`) about follow_up, within tilt `range`. Returns whether they moved.
    bool turn_follow(
        std::array<Vec3, 2>& arms, float range, float dx, float dy, const LookTuning& look_tuning
    ) {
        const bool moved =
            turn_orbit(arms.data(), 2, follow_up, range, follow_locks, dx, dy, look_tuning, tilt);

        tick_yaw += follow_locks.turn ? 0.0f : DirectLook::yaw(dx, dy, look_tuning);
        return moved;
    }
};

// Writes the follow camera's two arms (`arms`) back at `wanted` and `eased` in game memory `m`
// when they `moved`, never as NaN or infinity.
inline void write_arms(
    const openrac::Memory& m,
    std::uint32_t wanted,
    std::uint32_t eased,
    const std::array<Vec3, 2>& arms,
    bool moved
) {
    // Only turned arms that are numbers are written.
    if (moved && finite(arms[0]) && finite(arms[1])) {
        write_vec(m, wanted, arms[0]);
        write_vec(m, eased, arms[1]);
    }
}

// Holds the mouse's tilt as the follow camera's own target: its stick state at the target, at
// rest (`target`, `speed` in game memory `m`), and the value it tilts by (`tilt`). A target that is
// no number is not written.
// NOLINTNEXTLINE(readability-function-size): 6 parameters; the camera's three places and the tilt
inline void hold_tilt(
    const openrac::Memory& m,
    const OrbitTilt& held,
    float range,
    std::uint32_t target,
    std::uint32_t speed,
    std::uint32_t tilt
) {
    const float w = follow_target_of(held.elevation, range);

    // Only a held tilt that is a number is written.
    if (held.held && std::isfinite(w)) {
        m.write<float>(target, w);
        m.write<float>(speed, 0.0f);
        m.write<float>(tilt, follow_stick_for(w, false));
    }
}

}  // namespace kbm
