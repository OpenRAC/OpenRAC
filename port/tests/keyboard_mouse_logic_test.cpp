// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The built-in keyboard and mouse's logic (game/common/keyboard_mouse/kbm.hpp) alone: binds read
// from settings, conflicts, the keys' stick, the mouse's stick, the Quick Select's direction, the report the game reads and
// the weapon wheel; and the manifest's keys and defaults against the action table.
//
// Expected values are worked out by hand from the behaviour docs/port/KEYBOARD_MOUSE.md and openrac-mod.json
// describe, and from the game's own stick and Quick Select reading (as kbm.hpp quotes it).
//
// The manifest is the one beside kbm.hpp (KBM_MANIFEST, set by cmake/Window.cmake).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "game/common/keyboard_mouse/controls.hpp"
#include "game/common/keyboard_mouse/kbm.hpp"
#include "game/rac1/keyboard_mouse/menus.hpp"
#include "game/rac2/keyboard_mouse/menus.hpp"

namespace {

// The number of failed checks so far; main returns 1 when it is not 0.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the file's CHECK count
int g_failures = 0;
// Counts a failed condition and prints its file, line and text, then goes on.
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #c);                    \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

// Returns true when `a` and `b` differ by at most `within`.
bool near(float a, float b, float within = 0.02f) {
    return std::fabs(a - b) <= within;
}

using kbm::Action;

// Checks how a bind setting's text is read, and that an unreadable setting falls back to its
// default.
void test_bind_parsing() {
    kbm::Binds b;

    CHECK(kbm::parse_binds("KeyW", b) && b[0] == 26 && b[1] == 0);
    CHECK(kbm::parse_binds("KeyW,ArrowUp", b) && b[0] == 26 && b[1] == 82);
    CHECK(kbm::parse_binds(" KeyW , ArrowUp ", b) && b[0] == 26 && b[1] == 82);
    CHECK(kbm::parse_binds("", b) && b[0] == 0 && b[1] == 0);
    CHECK(
        kbm::parse_binds("MouseRight,WheelDown", b) && b[0] == OPENRAC_BIND_MOUSE_RIGHT
        && b[1] == OPENRAC_BIND_WHEEL_DOWN
    );
    CHECK(!kbm::parse_binds("KeyW,KeyW", b) && b[0] == 0);
    CHECK(!kbm::parse_binds("KeyW,KeyA,KeyS", b));
    CHECK(!kbm::parse_binds("Spacebar", b));
    CHECK(!kbm::parse_binds("keyw", b));  // names are as KeyboardEvent.code has them

    // A setting the mod cannot read is its default; the rest as written.
    std::map<std::string, std::string> settings =
        {{"jump", "KeyJ"}, {"fire", "NotAKey"}, {"walk", ""}};
    const kbm::Bindings bindings = kbm::read_bindings([&](const char* key) {
        const auto it = settings.find(key);
        return it == settings.end() ? std::string("?") : it->second;
    });
    CHECK(bindings.of(Action::Jump)[0] == 13);                       // J
    CHECK(bindings.of(Action::Fire)[0] == OPENRAC_BIND_MOUSE_LEFT);  // its default
    CHECK(bindings.of(Action::Walk)[0] == 0);                        // unbound on purpose
    CHECK(bindings.of(Action::MoveForward)[0] == 26);                // "?": the default, W
}

// Checks that the action's default is a bind the table can read, or empty for the three actions
// only the Modern preset binds.
void check_default_parses(const kbm::ActionInfo& a) {
    kbm::Binds parsed;

    // Aim, Dodge and Last weapon are the three with no default; every other default must parse.
    if (std::strcmp(a.key, "aim") == 0 || std::strcmp(a.key, "dodge") == 0
        || std::strcmp(a.key, "weapon_last") == 0) {
        CHECK(a.fallback[0] == '\0');
        return;
    }

    CHECK(kbm::parse_binds(a.fallback, parsed) && parsed[0] != 0);
}

// Checks that a key on two play actions is a conflict, and that every default parses.
void test_bind_conflicts() {
    // The defaults conflict nowhere.
    const kbm::Bindings defaults = kbm::read_bindings([](const char*) { return std::string("?"); });

    CHECK(kbm::conflicts(defaults).empty());
    // The same key on two play actions is a conflict; on a play and a menu action it is not.
    kbm::Bindings b = defaults;

    b.binds[static_cast<std::size_t>(Action::CameraReset)] = {9, 0};  // F, the wrench's too
    const auto found = kbm::conflicts(b);

    CHECK(
        found.size() == 1 && found[0].a == Action::Wrench && found[0].b == Action::CameraReset
        && found[0].bind == 9
    );
    b = defaults;
    b.binds[static_cast<std::size_t>(Action::MenuBack)] = {41, 0};  // Escape, also Pause (play)
    CHECK(kbm::conflicts(b).empty());

    // Every default's name is one the table knows. Aim, Dodge and Last weapon have none: the Modern
    // preset binds them.
    for (const kbm::ActionInfo& a : kbm::kActions) {
        check_default_parses(a);
    }
}

// Checks the keys' stick: its ramp, the diagonal on the circle, walking, release and opposite keys.
void test_key_stick() {
    kbm::MoveTuning t;

    t.rise_ticks = 4.0f;
    kbm::KeyStick s;

    // W held: up (y < 0), a quarter more each tick, full after four.
    s.step(true, false, false, false, false, t);
    CHECK(near(s.y, -0.25f) && s.x == 0.0f);

    // Five more ticks pass the four the ramp takes, so the stick is full.
    for (int i = 0; i < 5; ++i) {
        s.step(true, false, false, false, false, t);
    }

    CHECK(near(s.y, -1.0f));

    // W and D: the diagonal on the circle.
    for (int i = 0; i < 8; ++i) {
        s.step(true, false, false, true, false, t);
    }

    CHECK(near(s.x, 0.7071f) && near(s.y, -0.7071f));
    CHECK(near(std::sqrt(s.x * s.x + s.y * s.y), 1.0f));

    // Walking: half way.
    for (int i = 0; i < 8; ++i) {
        s.step(true, false, false, false, true, t);
    }

    CHECK(near(s.y, -0.5f) && near(s.x, 0.0f));
    // Let go: back twice as fast as it rose (from 0.5, at 0.5 a tick: at once).
    s.step(false, false, false, false, false, t);
    CHECK(s.x == 0.0f && s.y == 0.0f);
    // No ramp: full at once. Opposite keys cancel.
    t.rise_ticks = 0.0f;
    s.step(false, true, false, false, false, t);
    CHECK(s.y == 1.0f);
    s.step(true, true, false, false, false, t);
    CHECK(s.y == 0.0f);
}

// Checks the mouse's side to side stick: eased over two ticks, then in proportion, clamped at
// full travel, back at rest, and scaled by the sensitivity.
void test_the_mouse_turns_the_stick() {
    kbm::LookTuning t;
    kbm::MouseLook m;

    // A tick's motion at sensitivity 1: eased over two ticks, then proportional.
    m.step(12.0f, 0.0f, false, t);
    CHECK(near(m.x, 0.25f));
    m.step(12.0f, 0.0f, false, t);
    CHECK(near(m.x, 0.5f));
    m.step(100.0f, 0.0f, false, t);
    CHECK(m.x == 1.0f);  // clamped
    m.step(0.0f, 0.0f, false, t);
    m.step(0.0f, 0.0f, false, t);
    CHECK(m.x == 0.0f);  // the mouse at rest: the camera stops
    m.step(-24.0f, 0.0f, false, t);
    m.step(-24.0f, 0.0f, false, t);
    CHECK(near(m.x, -1.0f));
    // Sensitivity doubles it.
    t.sensitivity = 2.0f;
    m.reset();
    m.step(6.0f, 0.0f, false, t);
    m.step(6.0f, 0.0f, false, t);
    CHECK(near(m.x, 0.5f));
    // No curve: twice the motion is twice the stick.
    t.sensitivity = 1.0f;
    kbm::MouseLook slow;
    kbm::MouseLook fast;

    slow.step(2.0f, 0.0f, false, t);
    slow.step(2.0f, 0.0f, false, t);
    fast.step(4.0f, 0.0f, false, t);
    fast.step(4.0f, 0.0f, false, t);
    CHECK(near(fast.x, 2.0f * slow.x));
}

// Checks the mouse's tilt: held where the mouse leaves it, inverted, levelled out at rest, and a
// rate in first person.
void test_the_mouse_tilts_the_stick() {
    kbm::LookTuning t;
    kbm::MouseLook m;

    // The tilt holds where the mouse left it; up (dy < 0) is a stick pushed up.
    m.reset();
    m.step(0.0f, -80.0f, false, t);
    CHECK(near(m.y, -0.5f));
    m.step(0.0f, 0.0f, false, t);
    CHECK(near(m.y, -0.5f));
    m.step(0.0f, -400.0f, false, t);
    CHECK(m.y == -1.0f);
    // Inverted.
    t.invert_y = true;
    m.reset();
    m.step(0.0f, -80.0f, false, t);
    CHECK(near(m.y, 0.5f));
    t.invert_y = false;
    // Levelling out when it rests.
    t.pitch_holds = false;
    m.reset();
    m.step(0.0f, 80.0f, false, t);

    // Sixty resting ticks are long enough for the tilt to level out.
    for (int i = 0; i < 60; ++i) {
        m.step(0.0f, 0.0f, false, t);
    }

    CHECK(m.y == 0.0f);
    // First person: the tilt is a rate too.
    m.reset();
    m.step(0.0f, 12.0f, true, t);
    CHECK(near(m.y, 0.5f));
    m.step(0.0f, 0.0f, true, t);
    CHECK(m.y == 0.0f);
}

// The game's FollowCamera_ReadStickInput and Cam_SteerHeadingFromStick from the stick's y to the
// eased tilt target w: the option's invert, the resting fallback, the dead zone.
float game_follow_target(float stick_y, bool game_inverts, bool* fallback) {
    float b = game_inverts ? -stick_y : stick_y;

    *fallback = b == 0.0f;

    // The stick's 0.3 dead zone each side reads as 0; past it, 0.3 to 1 is rescaled to 0 to 1.
    if (b < -0.3f) {
        b = (b + 0.3f) * 1.4285715f;
    } else if (0.3f < b) {
        b = (b - 0.3f) * 1.4285715f;
    } else {
        b = 0.0f;
    }

    return b;
}

// The view's direction from the follow camera's orbit (Ratchet to the eye): the other way.
kbm::Vec3 view_of(kbm::Vec3 orbit) {
    return kbm::scaled(orbit, -1.0f);
}

// Checks that the stick's y written for target `w` reads back through the game's code as `w`,
// with the game's invert option as `inverts`, and never as the resting fallback.
void check_follow_stick(float w, bool inverts) {
    bool fallback = true;
    const float stick = kbm::follow_stick_for(w, inverts);

    CHECK(std::fabs(stick) <= 1.0f);
    CHECK(near(game_follow_target(stick, inverts, &fallback), w, 1e-5f) && !fallback);
}

// Checks that the direct look turns in proportion to the motion, at once, each axis by its own
// sensitivity, and not at all for a negative one.
void test_direct_look_turns_in_proportion() {
    kbm::LookTuning t;

    // In proportion to the motion, at once: no easing over ticks, no ramp, the same each tick.
    const float one = kbm::DirectLook::yaw(10.0f, 0.0f, t);

    CHECK(near(one, -10.0f * kbm::kRadiansPerPixel, 1e-6f));
    CHECK(near(kbm::DirectLook::yaw(20.0f, 0.0f, t), 2.0f * one, 1e-6f));
    CHECK(
        kbm::DirectLook::yaw(0.0f, 0.0f, t) == 0.0f && kbm::DirectLook::pitch(0.0f, 0.0f, t) == 0.0f
    );
    CHECK(near(kbm::DirectLook::yaw(-10.0f, 0.0f, t), -one, 1e-6f));
    t.sensitivity = 2.0f;
    CHECK(near(kbm::DirectLook::yaw(10.0f, 0.0f, t), 2.0f * one, 1e-6f));
    t.sensitivity = 1.0f;
    // No curve: a fast flick turns exactly its share, and the other axis does not change it.
    CHECK(near(kbm::DirectLook::yaw(40.0f, 0.0f, t), 4.0f * one, 1e-6f));
    CHECK(near(kbm::DirectLook::yaw(10.0f, 300.0f, t), one, 1e-6f));
    // A negative sensitivity or ratio (a broken settings file) turns nothing.
    t.sensitivity = -1.0f;
    CHECK(kbm::DirectLook::yaw(10.0f, 0.0f, t) == 0.0f);
    t.sensitivity = 1.0f;
    // Each sensitivity scales its own axis only.
    const float tilt = kbm::DirectLook::pitch(0.0f, 10.0f, t);

    t.sensitivity_y = 0.5f;
    CHECK(near(kbm::DirectLook::pitch(0.0f, 10.0f, t), 0.5f * tilt, 1e-6f));
    CHECK(near(kbm::DirectLook::yaw(10.0f, 0.0f, t), one, 1e-6f));
    t.sensitivity_y = 1.0f;
    t.sensitivity = 2.0f;
    CHECK(near(kbm::DirectLook::pitch(0.0f, 10.0f, t), tilt, 1e-6f));
    t.sensitivity = 1.0f;
    t.sensitivity_y = -1.0f;
    CHECK(kbm::DirectLook::pitch(0.0f, 10.0f, t) == 0.0f);
    t.sensitivity_y = 1.0f;
}

// Checks that the mouse turns the view the way it moves and looks up when moved up, and that
// Invert Y swaps the tilt only.
void test_the_mouse_turns_and_tilts_the_view_its_way() {
    using kbm::Vec3;
    kbm::LookTuning t;
    const Vec3 up = kbm::kWorldUp;
    const float one = kbm::DirectLook::yaw(10.0f, 0.0f, t);

    // Mouse right turns the view right. The follow camera west of Ratchet looks east (+x); right of
    // that is south (-y), with z up. The game's turn is about up, right-handed (rotate).
    const Vec3 orbit{-4.0f, 0.0f, 1.0f};
    Vec3 turned = kbm::rotate(orbit, up, kbm::DirectLook::yaw(30.0f, 0.0f, t));

    CHECK(view_of(turned).y < -0.1f && near(view_of(turned).x, 4.0f, 0.1f));
    CHECK(near(kbm::length(turned), kbm::length(orbit), 1e-4f) && near(turned.z, orbit.z, 1e-5f));
    turned = kbm::rotate(orbit, up, kbm::DirectLook::yaw(-30.0f, 0.0f, t));
    CHECK(view_of(turned).y > 0.1f);  // left
    // The first-person view's way of looking (east) turns the same way.
    const Vec3 ahead =
        kbm::rotate(Vec3{1.0f, 0.0f, 0.0f}, up, kbm::DirectLook::yaw(30.0f, 0.0f, t));
    CHECK(ahead.y < -0.01f);

    // Mouse up looks up: pitch < 0 (looking down is > 0); the follow camera's eye goes down below
    // Ratchet for it, so the view looks up at him. Invert Y swaps it, and only it.
    CHECK(
        kbm::DirectLook::pitch(0.0f, -10.0f, t) < 0.0f
        && kbm::DirectLook::pitch(0.0f, 10.0f, t) > 0.0f
    );
    CHECK(near(kbm::DirectLook::pitch(0.0f, -10.0f, t), -10.0f * kbm::kRadiansPerPixel, 1e-6f));
    const float e0 = kbm::elevation(orbit, up);

    const Vec3 lowered =
        kbm::with_elevation(orbit, up, e0 + kbm::DirectLook::pitch(0.0f, -40.0f, t));
    CHECK(kbm::elevation(lowered, up) < e0 && view_of(lowered).z > view_of(orbit).z);
    CHECK(near(kbm::length(lowered), kbm::length(orbit), 1e-4f));
    CHECK(
        near(std::atan2(lowered.y, lowered.x), std::atan2(orbit.y, orbit.x), 1e-5f)
    );  // the same way round
    t.invert_y = true;
    CHECK(kbm::DirectLook::pitch(0.0f, -10.0f, t) > 0.0f);
    CHECK(near(kbm::DirectLook::yaw(10.0f, 0.0f, t), one, 1e-6f));
    t.invert_y = false;
}

// Checks the vector helpers: elevation, with_elevation, unit_or and rotate.
void test_the_vector_helpers() {
    using kbm::Vec3;
    const Vec3 up = kbm::kWorldUp;

    // The vectors' helpers.
    CHECK(near(kbm::elevation(Vec3{1.0f, 0.0f, 1.0f}, up), 0.785398f, 1e-5f));
    CHECK(near(
        kbm::elevation(kbm::with_elevation(Vec3{3.0f, 4.0f, 0.0f}, up, -0.5f), up), -0.5f, 1e-5f
    ));
    const Vec3 straight{0.0f, 0.0f, 2.0f};

    CHECK(kbm::with_elevation(straight, up, 0.0f).z == 2.0f);  // no way round: left alone
    CHECK(
        kbm::unit_or(Vec3{}, up).z == 1.0f
        && near(kbm::unit_or(Vec3{0.0f, 0.0f, 5.0f}, Vec3{}).z, 1.0f)
    );
    CHECK(near(
        kbm::length(
            kbm::rotate(Vec3{1.0f, 2.0f, 3.0f}, kbm::unit_or(Vec3{1.0f, 1.0f, 0.0f}, up), 1.0f)
        ),
        kbm::length(Vec3{1.0f, 2.0f, 3.0f}),
        1e-4f
    ));
}

// Checks that the follow camera's tilt is held through the game's own target at every elevation.
void test_the_follow_tilt_is_held_through_the_game_target() {
    // The follow camera's tilt held through the game's own target: for every elevation the mouse
    // can reach, the stick's y written reads back, through the game's code, as the target that
    // holds it, whichever way the game's invert option is set; never the resting fallback.
    const float limit = kbm::follow_max_elevation();

    CHECK(near(limit, 0.99563f, 1e-4f));
    CHECK(
        near(kbm::follow_target_of(limit), 1.0f, 1e-4f)
        && near(kbm::follow_target_of(-limit), -1.0f, 1e-4f)
    );

    // Every reachable elevation, in steps of 0.05 radians.
    for (float e = -limit; e <= limit; e += 0.05f) {
        const float w = kbm::follow_target_of(e);

        // The game aims the eye at atan(sin(elevation)) = w * 40 degrees.
        CHECK(near(std::atan(std::sin(e)), w * kbm::kFollowTiltRange, 1e-4f));

        // Both settings of the game's invert option must hold the same target.
        for (const bool inverts : {false, true}) {
            check_follow_stick(w, inverts);
        }
    }

    bool fallback = true;

    CHECK(
        game_follow_target(kbm::follow_stick_for(0.0f, true), true, &fallback) == 0.0f && !fallback
    );
    // The same eye, whatever the game's option: the stick's y it is held with flips with it.
    CHECK(kbm::follow_stick_for(0.5f, true) == -kbm::follow_stick_for(0.5f, false));
}

// A mouse motion and the slot it must point at, or -1 for none.
struct RingCase {
    float dx;  // The motion across, in pixels.
    float dy;  // The motion down, in pixels.
    int slot;  // The slot it points at.
};

// Checks the slot one motion from rest points the stick at, with the dead zone `dead` in pixels.
void check_ring_case(const RingCase& c, float dead) {
    kbm::RingPointer p;

    p.add(c.dx, c.dy, dead);
    const auto [x, y] = p.stick(dead);
    CHECK(kbm::ring_slot(x, y) == c.slot);

    // A motion that picks a slot pushes the stick fully out.
    if (c.slot >= 0) {
        CHECK(near(std::sqrt(x * x + y * y), 1.0f, 1e-4f));  // past the game's 0.9
    }
}

// Checks the Quick Select ring's slots, and the slot the mouse's motion points the stick at.
void test_the_quick_select_ring_slots() {
    // The game's ring: slot 0 at the top, clockwise.
    CHECK(kbm::ring_slot(0.0f, -1.0f) == 0);
    CHECK(kbm::ring_slot(0.7071f, -0.7071f) == 1);
    CHECK(kbm::ring_slot(1.0f, 0.0f) == 2);
    CHECK(kbm::ring_slot(0.7071f, 0.7071f) == 3);
    CHECK(kbm::ring_slot(0.0f, 1.0f) == 4);
    CHECK(kbm::ring_slot(-1.0f, 0.0f) == 6);
    CHECK(kbm::ring_slot(-0.7071f, -0.7071f) == 7);
    CHECK(kbm::ring_slot(0.0f, 0.0f) == -1);
    // The mouse's motion points the stick at the slot the way it moves; within the dead zone, none.
    const float dead = 30.0f;

    const RingCase cases[] =
        {{0, -50, 0},
         {40, -40, 1},
         {50, 0, 2},
         {35, 35, 3},
         {0, 60, 4},
         {-30, 30, 5},
         {-45, 0, 6},
         {-40, -40, 7},
         {10, -10, -1},
         {45, -10, 2},
         {-5, 45, 4}};

    // Each motion is the pointer's first, from rest.
    for (const RingCase& c : cases) {
        check_ring_case(c, dead);
    }
}

// Checks that small motions add up on the ring and that the pointer is held within twice the dead
// zone.
void test_small_motions_add_up_on_the_ring() {
    const float dead = 30.0f;

    // Small motions add up; the pointer is held within twice the dead zone, so turning back
    // answers soon: a long way right, then a little left, points left.
    kbm::RingPointer p;

    // Eight small steps right add up past the dead zone.
    for (int i = 0; i < 8; ++i) {
        p.add(5.0f, 0.0f, dead);
    }

    CHECK(kbm::ring_slot(p.stick(dead).first, p.stick(dead).second) == 2);

    // A long way right is held at twice the dead zone, 60 pixels.
    for (int i = 0; i < 100; ++i) {
        p.add(10.0f, 0.0f, dead);
    }

    CHECK(near(p.x, 60.0f));
    p.add(-100.0f, 0.0f, dead);
    CHECK(kbm::ring_slot(p.stick(dead).first, p.stick(dead).second) == 6);
}

// Checks the stick bytes the game reads back, and how the mod's buttons and sticks merge into the
// pad's.
void test_report() {
    // The game reads the mod's stick bytes back as what they meant, dead zone and all.
    CHECK(kbm::stick_byte(0.0f) == 0x80);
    CHECK(kbm::game_axis(kbm::stick_byte(1.0f)) == 1.0f);
    CHECK(kbm::game_axis(kbm::stick_byte(-1.0f)) == -1.0f);

    // Every stick value in steps of 0.05 reads back within the byte's rounding.
    for (float v = 0.05f; v <= 1.0f; v += 0.05f) {
        CHECK(near(kbm::game_axis(kbm::stick_byte(v)), v, 0.02f));
        CHECK(near(kbm::game_axis(kbm::stick_byte(-v)), -v, 0.02f));
    }

    // Buttons held on top of the pad's; a pad's stick kept where the mod's rests.
    std::uint8_t r[18];

    // The report starts with no button and no stick byte set.
    for (std::uint8_t& b : r) {
        b = 0;
    }

    r[0] = 0xFF;
    r[1] = 0xFF & ~(kbm::kSquare >> 8);  // the gamepad holds Square
    r[2] = r[3] = 0x80;
    r[4] = 0x10;  // the gamepad's left stick, pushed left
    r[5] = 0x80;
    kbm::Virtual v;

    v.held = kbm::kCross | kbm::kStart;
    v.right_x = 0.5f;
    kbm::merge(v, r, 18);
    const std::uint16_t buttons = static_cast<std::uint16_t>(r[0] | (r[1] << 8));

    CHECK(
        (buttons & kbm::kCross) == 0 && (buttons & kbm::kStart) == 0
        && (buttons & kbm::kSquare) == 0
    );
    CHECK((buttons & kbm::kCircle) != 0);
    CHECK(r[12] == 0xFF);  // Cross's pressure
    CHECK(r[13] == 0x00);  // Square's: the pad's own report says what it says
    CHECK(near(kbm::game_axis(r[2]), 0.5f) && r[3] == 0x80);
    CHECK(r[4] == 0x10 && r[5] == 0x80);  // the mod's at rest: the gamepad's
    v = kbm::Virtual{};
    v.left_y = -1.0f;
    kbm::merge(v, r, 18);
    CHECK(r[4] == 0x10 && kbm::game_axis(r[5]) == -1.0f);
}

// Checks the next and previous weapon in the ring, skipping empty slots and wrapping.
void test_weapon_wheel() {
    const std::array<std::int32_t, 8> slots = {0x0F, 0, 0x0A, 0x10, 0, 0, 0, 0x17};

    CHECK(kbm::cycle_item(slots, 0x0F, 1) == 0x0A);  // skips the empty slot
    CHECK(kbm::cycle_item(slots, 0x17, 1) == 0x0F);  // wraps
    CHECK(kbm::cycle_item(slots, 0x0F, -1) == 0x17);
    CHECK(kbm::cycle_item(slots, 0x08, 1) == 0x0F);   // the wrench, not in the ring: the first
    CHECK(kbm::cycle_item(slots, 0x08, -1) == 0x17);  // or the last
    const std::array<std::int32_t, 8> one = {0, 0, 0x0F, 0, 0, 0, 0, 0};

    CHECK(kbm::cycle_item(one, 0x0F, 1) == 0x0F);
    const std::array<std::int32_t, 8> none = {};

    CHECK(kbm::cycle_item(none, 0x08, 1) == 0x08);
}

// Checks the context read from the level, its mode word and the boot program's menu.
void test_contexts() {
    using kbm::Context;
    // A level's mode word with a level loaded; the boot program's without one.
    CHECK(kbm::context_of(3, 0, 99) == Context::Play);
    CHECK(kbm::context_of(3, 1, 0) == Context::Movie);
    CHECK(kbm::context_of(3, 2, 0) == Context::Cutscene);
    CHECK(kbm::context_of(3, 3, 0) == Context::Menu);
    CHECK(kbm::context_of(3, 4, 0) == Context::Dialog);
    CHECK(kbm::context_of(3, 5, 0) == Context::Vendor);
    CHECK(kbm::context_of(3, 6, 0) == Context::Flight);
    CHECK(kbm::context_of(3, 7, 0) == Context::Slideshow);
    CHECK(kbm::context_of(3, -1, 0) == Context::Menu);  // the debug menu, and anything unknown
    CHECK(kbm::context_of(-1, 0, 0) == Context::Title);
    CHECK(kbm::context_of(-1, 0, 3) == Context::Menu);  // the main menu
    CHECK(kbm::context_of(-1, 0, 4) == Context::Dialog);
    CHECK(kbm::context_of(-1, 0, 6) == Context::Flight);
    CHECK(kbm::context_of(-1, 0, 1) == Context::Movie);
}

// Returns the buttons `actions` press in context `c`, in a dialog of kind `kind`.
std::uint16_t buttons_of(kbm::Context c, std::initializer_list<Action> actions, int kind = 2) {
    kbm::ActionSet set = 0;

    // The set holds a bit for each action held.
    for (const Action a : actions) {
        set |= kbm::bit(a);
    }

    return kbm::buttons_for(c, set, kind);
}

// Returns the buttons `actions` press on the map screen.
std::uint16_t map_buttons_of(std::initializer_list<Action> actions) {
    kbm::ActionSet set = 0;

    // The set holds a bit for each action held.
    for (const Action a : actions) {
        set |= kbm::bit(a);
    }

    return kbm::buttons_for(kbm::Context::Menu, set, -1, true);
}

// Checks that every confirming or back action skips the scene kind `c` (Start), and Fire nothing.
void check_a_scene_skips(kbm::Context c) {
    // Each scene kind skips on every confirming or back action.
    for (const Action a : {Action::Jump, Action::MenuConfirm, Action::Pause, Action::MenuBack}) {
        CHECK(buttons_of(c, {a}) == kbm::kStart);
    }

    CHECK(buttons_of(c, {Action::Fire}) == 0);
}

// Checks the buttons the actions press in play, on the title and in menus and the vendor.
void test_play_title_and_menu_buttons() {
    using kbm::Context;
    // Play: the console's layout.
    CHECK(buttons_of(Context::Play, {Action::Jump}) == kbm::kCross);
    CHECK(buttons_of(Context::Play, {Action::Pause}) == kbm::kStart);
    CHECK(
        buttons_of(Context::Play, {Action::Fire, Action::Wrench}) == (kbm::kCircle | kbm::kSquare)
    );
    CHECK(
        buttons_of(
            Context::Play,
            {Action::Crouch, Action::Strafe, Action::FirstPerson, Action::R2, Action::Map}
        )
        == (kbm::kR1 | kbm::kL2 | kbm::kL1 | kbm::kR2 | kbm::kSelect)
    );
    CHECK(buttons_of(Context::Play, {Action::MenuConfirm, Action::MenuBack}) == 0);

    // The title: Space, Enter, Escape all start.
    for (const Action a : {Action::Jump, Action::MenuConfirm, Action::Pause}) {
        CHECK(buttons_of(Context::Title, {a}) == kbm::kStart);
    }

    // Menus and the vendor: confirm Cross, back Triangle (Escape too), Select closes, L1 R1 page.
    for (const Context c : {Context::Menu, Context::Vendor}) {
        CHECK(buttons_of(c, {Action::Jump}) == kbm::kCross);
        CHECK(buttons_of(c, {Action::MenuConfirm}) == kbm::kCross);
        CHECK(buttons_of(c, {Action::MenuBack}) == kbm::kTriangle);
        CHECK(buttons_of(c, {Action::Pause}) == kbm::kTriangle);
        CHECK(buttons_of(c, {Action::Map}) == kbm::kSelect);
        CHECK(buttons_of(c, {Action::Crouch, Action::FirstPerson}) == (kbm::kR1 | kbm::kL1));
        CHECK(buttons_of(c, {Action::MenuCircle}) == kbm::kCircle);
        CHECK(buttons_of(c, {Action::MenuPagePrev}) == kbm::kL2);
        CHECK(buttons_of(c, {Action::MenuPageNext}) == kbm::kR2);
    }
}

// Checks the buttons the actions press on the map, and that Menu: Circle presses nothing in play.
void test_map_buttons() {
    using kbm::Context;
    // The map: Enter and a click travel (Circle), Space turns the page (Cross).
    CHECK(map_buttons_of({Action::MenuConfirm}) == kbm::kCircle);
    CHECK(map_buttons_of({Action::Jump}) == kbm::kCross);
    CHECK(
        map_buttons_of({Action::Pause}) == kbm::kTriangle
        && map_buttons_of({Action::MenuBack}) == kbm::kTriangle
    );
    CHECK(buttons_of(Context::Play, {Action::MenuCircle}) == 0);
}

// Checks the buttons the actions press in each kind of dialog.
void test_dialog_buttons() {
    using kbm::Context;

    // Dialogs: "Quit?" (1, 4): Escape goes on (Cross), Backspace quits (Triangle); "Quit race?" (0):
    // Escape goes on (Start), Backspace Circle; a message: confirm Cross, back Triangle.
    for (const int kind : {1, 4}) {
        CHECK(buttons_of(Context::Dialog, {Action::Pause}, kind) == kbm::kCross);
        CHECK(buttons_of(Context::Dialog, {Action::MenuBack}, kind) == kbm::kTriangle);
        CHECK(buttons_of(Context::Dialog, {Action::MenuConfirm}, kind) == kbm::kCross);
    }

    CHECK(buttons_of(Context::Dialog, {Action::Pause}, 0) == kbm::kStart);
    CHECK(buttons_of(Context::Dialog, {Action::MenuBack}, 0) == kbm::kCircle);
    CHECK(buttons_of(Context::Dialog, {Action::Jump}, 0) == kbm::kCross);
    CHECK(buttons_of(Context::Dialog, {Action::MenuBack}, 8) == kbm::kTriangle);

    // The memory card's questions (create save data, format) take Circle for yes: Menu: Circle
    // presses it in every dialog.
    for (const int kind : {0, 1, 3, 4, 8}) {
        CHECK(buttons_of(Context::Dialog, {Action::MenuCircle}, kind) == kbm::kCircle);
    }
}

// Checks that scenes, movies and slideshows skip on Start, and that the ship takes Start and Cross.
void test_scene_buttons() {
    using kbm::Context;

    // Scenes, movies, slideshows: everything that confirms or goes back skips (Start); the ship
    // Start and Cross.
    for (const Context c : {Context::Cutscene, Context::Movie, Context::Slideshow}) {
        check_a_scene_skips(c);
    }

    CHECK(buttons_of(Context::Flight, {Action::Pause}) == (kbm::kStart | kbm::kCross));
}

// Checks that a held direction is down at tick `t` when `t` is in the first 24.
void check_held_tick(int t, bool now) {
    // The first 24 ticks stay down without a break.
    if (t <= 24) {
        CHECK(now);
    }
}

// Checks that a key held across a change of context stays out until let go, and one pressed then
// counts.
void test_the_latch_across_contexts() {
    using kbm::Context;
    // Held across a change of where the game is: out until let go. Pressed then: in.
    kbm::Latch latch;
    const kbm::ActionSet esc = kbm::bit(Action::Pause);

    CHECK(latch.filter(Context::Play, esc) == esc);
    CHECK(latch.filter(Context::Menu, esc) == 0);
    CHECK(latch.filter(Context::Menu, esc) == 0);
    CHECK(latch.filter(Context::Menu, 0) == 0);
    CHECK(latch.filter(Context::Menu, esc) == esc);
    const kbm::ActionSet enter = kbm::bit(Action::MenuConfirm);

    CHECK(latch.filter(Context::Menu, 0) == 0);
    CHECK(latch.filter(Context::Cutscene, enter) == enter);  // down this tick
}

// Checks that queued pulses go a tick down and a tick up each, in order, and at most four wait.
void test_pulses_go_in_order() {
    // Pulses: each one a tick down and a tick up, in order.
    kbm::Pulser p;

    p.push(kbm::kDown);
    p.push(kbm::kDown);
    p.push(kbm::kCross);
    CHECK(p.step() == kbm::kDown && p.step() == 0 && p.step() == kbm::kDown && p.step() == 0);
    CHECK(p.step() == kbm::kCross && !p.idle() && p.step() == 0 && p.idle());

    // Nine pushes overflow the queue, which keeps four.
    for (int i = 0; i < 9; ++i) {
        p.push(kbm::kUp);
    }

    CHECK(p.count == 4);  // at most four wait
}

// Checks that a held direction is down for 24 ticks, then up one tick in six.
void test_a_held_direction_repeats() {
    // A held direction repeats: down 24 ticks, then up one tick in six.
    kbm::Repeat r;
    int edges = 0;
    bool was = false;

    // Sixty held ticks: down for the first 24, then up one tick in six.
    for (int t = 1; t <= 60; ++t) {
        const bool now = r.step(true);

        edges += now && !was ? 1 : 0;
        was = now;

        check_held_tick(t, now);
    }

    CHECK(edges == 6);
    CHECK(!r.step(false) && r.step(true));  // let go: the next press is at once
}

// Checks the widget under the mouse in a menu, and the widgets the focus can reach.
void test_the_widget_under_the_mouse() {
    // The widget under the point.
    const kbm::Rect rects[3] = {{100, 100, 200, 30}, {100, 140, 200, 30}, {0, 0, 0, 0}};

    CHECK(kbm::hit_widget(rects, 3, 150.0f, 110.0f) == 0);
    CHECK(kbm::hit_widget(rects, 3, 150.0f, 155.0f) == 1);
    CHECK(kbm::hit_widget(rects, 3, 50.0f, 155.0f) == -1);
    CHECK(kbm::hit_widget(rects, 3, 301.0f, 155.0f) == 1);  // a margin of two pixels
    CHECK(kbm::hit_widget(rects, 3, 0.0f, 0.0f) == -1);     // an empty rectangle is nothing
    // The widgets the focus can move to, link by link: the Quick Select's grids (1, 2, 3, linked
    // in a chain, 3 back to 1) but not its label (4) or preview (5), which nothing links to.
    {
        const std::uint32_t page[5] = {1, 2, 3, 4, 5};
        const auto links = [](std::uint32_t w, std::uint32_t* out) {
            // The fake links: 1, 2 and 3 in a chain; any other widget links nowhere.
            switch (w) {
                case 1:
                    out[0] = 2;
                    out[1] = 0;
                    return 2;
                case 2:
                    out[0] = 3;
                    out[1] = 1;
                    return 2;
                case 3:
                    out[0] = 1;
                    out[1] = 99;  // not one of the page's
                    return 2;
                default:
                    return 0;
            }
        };
        CHECK(kbm::reachable_widgets(1, page, 5, links) == 0x7u);
        CHECK(kbm::reachable_widgets(4, page, 5, links) == 0u);  // a label leads nowhere
        CHECK(kbm::reachable_widgets(0, page, 5, links) == 0u);
    }
}

// Checks the item grid cell under the mouse where the game draws its icons.
void test_the_grid_cell_under_the_mouse() {
    // An item grid's cells where the game draws their icons: two rows of three in a 240 by 160
    // rectangle at (60, 120), a 3 by 2 unit frame (80 pixels a unit), 0.8 unit icons, 0.1
    // margins. The icons are 64 pixels, 80 apart, from (68, 128); a gap counts half each side.
    {
        kbm::GridLayout g;
        g.rect = {60, 120, 240, 160};
        g.frame_w = 3.0f;
        g.frame_h = 2.0f;
        g.icon_w = 0.8f;
        g.icon_h = 0.8f;
        g.margin_x = 0.1f;
        g.margin_y = 0.1f;
        g.rows = 2;
        g.cols = 3;
        CHECK(kbm::grid_cell_at(g, 70.0f, 130.0f) == 0);
        CHECK(kbm::grid_cell_at(g, 139.0f, 130.0f) == 0);  // the gap, nearer the first
        CHECK(kbm::grid_cell_at(g, 141.0f, 130.0f) == 1);  // nearer the second
        CHECK(kbm::grid_cell_at(g, 260.0f, 240.0f) == 5);
        CHECK(kbm::grid_cell_at(g, 228.0f, 199.0f) == 2);
        CHECK(kbm::grid_cell_at(g, 228.0f, 201.0f) == 5);
        CHECK(kbm::grid_cell_at(g, 301.0f, 240.0f) == -1);  // past the last column's half gap
        CHECK(kbm::grid_cell_at(g, 100.0f, 110.0f) == -1);  // above the grid
        // One row of three (the Quick Select's first): centred in the frame's height.
        g.rows = 1;
        g.rect = {60, 120, 240, 80};
        g.frame_h = 1.0f;
        CHECK(kbm::grid_cell_at(g, 180.0f, 160.0f) == 1);
        CHECK(kbm::grid_cell_at(g, 180.0f, 112.0f) == -1);
        // A fixed row step (flag 2): rows 0.95 units apart from the margin.
        g.rows = 3;
        g.cols = 1;
        g.flags = 2;
        g.rect = {0, 0, 80, 240};
        g.frame_w = 1.0f;
        g.frame_h = 3.0f;
        CHECK(kbm::grid_cell_at(g, 40.0f, 0.1f * 80.0f + 1.0f) == 0);
        CHECK(kbm::grid_cell_at(g, 40.0f, 1.05f * 80.0f + 1.0f) == 1);
        CHECK(kbm::grid_cell_at(g, 40.0f, 2.0f * 80.0f + 1.0f) == 2);
        // A layout the game could not draw has no cells.
        g.frame_w = 0.0f;
        CHECK(kbm::grid_cell_at(g, 40.0f, 9.0f) == -1);
        g.frame_w = 1.0f;
        g.rows = 0;
        CHECK(kbm::grid_cell_at(g, 40.0f, 9.0f) == -1);
    }
}

// Checks the press toward a grid cell, the list row under the mouse and the game's screen size.
void test_grid_steps_and_list_rows() {
    // The press toward a cell: the row first, then the column.
    CHECK(kbm::grid_step(0, 5, 2, 3) == kbm::kDown);
    CHECK(kbm::grid_step(3, 5, 2, 3) == kbm::kRight);
    CHECK(kbm::grid_step(5, 0, 2, 3) == kbm::kUp);
    CHECK(kbm::grid_step(2, 0, 2, 3) == kbm::kLeft);
    CHECK(kbm::grid_step(4, 4, 2, 3) == 0);
    CHECK(kbm::grid_step(0, 6, 2, 3) == 0 && kbm::grid_step(-1, 2, 2, 3) == 0);
    // A list's rows: spread (row i's text at y + h / (n + 1) * (i + 1)).
    const kbm::Rect list{100, 100, 200, 100};

    CHECK(kbm::list_row(list, 3, 0, 110.0f) == 0);
    CHECK(kbm::list_row(list, 3, 0, 125.0f) == 0);
    CHECK(kbm::list_row(list, 3, 0, 150.0f) == 1);
    CHECK(kbm::list_row(list, 3, 0, 176.0f) == 2);
    CHECK(kbm::list_row(list, 3, 0, 199.0f) == 2);
    CHECK(kbm::list_row(list, 3, 0, 99.0f) == -1);
    CHECK(kbm::list_row(list, 3, 0, 200.0f) == -1);
    // Packed (flag 0x10): 15 apart with the 12 font, 17 with flag 4.
    CHECK(kbm::list_row(list, 5, 0x10, 114.0f) == 0 && kbm::list_row(list, 5, 0x10, 116.0f) == 1);
    CHECK(kbm::list_row(list, 5, 0x14, 116.0f) == 0 && kbm::list_row(list, 5, 0x14, 118.0f) == 1);
    CHECK(kbm::list_row(list, 5, 0x10, 199.0f) == 4);  // past the last row: the last
    // The pointer's 0..1 to the game's screen.
    CHECK(kbm::kScreenWidth == 512.0f && kbm::kScreenHeight == 416.0f);
}

// Checks that the mouse steps a menu every 48 pixels along the way it mostly goes.
void test_the_mouse_steps_in_menus() {
    // Stepping: 48 pixels along the way it mostly goes.
    kbm::Stepper s;

    CHECK(s.step(30.0f, 0.0f) == 0);
    CHECK(s.step(30.0f, 5.0f) == kbm::kRight);
    CHECK(s.step(0.0f, -60.0f) == kbm::kUp);
    CHECK(s.step(-60.0f, 0.0f) == kbm::kLeft);
    s.reset();
    CHECK(
        s.step(0.0f, 100.0f) == kbm::kDown && s.step(0.0f, 0.0f) == kbm::kDown
        && s.step(0.0f, 0.0f) == 0
    );
}

// The map dragged and zoomed within the game's bounds.
void test_map_drag() {
    // Dragged right, the pan goes back (the map follows the mouse), less at a closer zoom.
    const std::int32_t far = kbm::map_pan(0x08000000, 10.0f, 1.0f, false);
    const std::int32_t near = kbm::map_pan(0x08000000, 10.0f, 2.0f, false);

    CHECK(far < near && near < 0x08000000);
    CHECK(kbm::map_pan(0x00000100, 100.0f, 1.0f, false) == 0);
    CHECK(kbm::map_pan(0x0FFFFF00, -100.0f, 1.0f, false) == 0x10000000);
    // Down, a margin of 1280 / zoom at each end.
    CHECK(kbm::map_pan(0, 0.0f, 1.0f, true) == (1280 << 15));
    CHECK(kbm::map_zoom(1.0f, 1.0f) > 1.0f && kbm::map_zoom(1.0f, -1.0f) < 1.0f);
    CHECK(kbm::map_zoom(3.9f, 5.0f) == 4.0f && kbm::map_zoom(0.7f, -5.0f) == 0.65f);
}

// A click on a button icon of the game's text, or the text after it, presses that button.
void test_prompt_spots() {
    const kbm::PromptSpot spots[3] = {
        {0, kbm::Rect{41, 268, 139, 16}},  // Cross: View Missions
        {9, kbm::Rect{41, 340, 24, 16}},   // the right stick: presses nothing
        {2, kbm::Rect{41, 358, 63, 16}},   // Triangle: Exit
    };
    CHECK(kbm::prompt_button_at(spots, 3, 100.0f, 275.0f) == kbm::kCross);
    CHECK(kbm::prompt_button_at(spots, 3, 60.0f, 365.0f) == kbm::kTriangle);
    CHECK(kbm::prompt_button_at(spots, 3, 50.0f, 347.0f) == 0);
    CHECK(kbm::prompt_button_at(spots, 3, 300.0f, 275.0f) == 0);
    CHECK(kbm::button_of_cell(7) == kbm::kR2 && kbm::button_of_cell(8) == 0);
}

// Going Commando's menu texts: the list item under the pointer and the d-pad's step to it.
void test_text_nav() {
    const auto text = [](std::uint32_t element, std::uint32_t colour, float x, float y, float w) {
        kbm::MenuText m;
        m.element = element;
        m.colour = colour;
        m.x0 = x;
        m.y0 = y;
        m.x1 = x + w;
        m.y1 = y + 16.0f;
        return m;
    };
    // A column of four, the second selected; then a plain print with Triangle's icon.
    kbm::MenuText t[5] = {
        text(1, 0x80f0f0f0, 200, 100, 80),
        text(2, 0x70fffeed, 205, 130, 70),
        text(3, 0x80f0f0f0, 210, 160, 60),
        text(4, 0x80f0f0f0, 200, 190, 80),
        text(0, 0x80808080, 393, 293, 40),
    };
    t[4].cell = 2;

    kbm::TextNav nav = kbm::text_nav(t, 5, 240.0f, 195.0f);

    CHECK(nav.hit == 3 && nav.selected == 1 && nav.step == kbm::kDown);
    nav = kbm::text_nav(t, 5, 240.0f, 105.0f);
    CHECK(nav.hit == 0 && nav.selected == 1 && nav.step == kbm::kUp);
    nav = kbm::text_nav(t, 5, 240.0f, 135.0f);
    CHECK(nav.hit == 1 && nav.step == 0);
    // The print: no list, its icon presses Triangle.
    nav = kbm::text_nav(t, 5, 400.0f, 300.0f);
    CHECK(
        nav.hit == 4 && nav.selected < 0 && kbm::button_of_cell(t[nav.hit].cell) == kbm::kTriangle
    );
    CHECK(kbm::text_nav(t, 5, 20.0f, 20.0f).hit < 0);
    // Two selected colours: no way to tell.
    t[3].colour = 0x70ffffff;
    CHECK(kbm::text_nav(t, 5, 240.0f, 195.0f).selected < 0);
    // A row of three side by side, the right one selected.
    const kbm::MenuText r[3] = {
        text(1, 0x80f0f0f0, 100, 50, 50),
        text(2, 0x80f0f0f0, 200, 50, 50),
        text(3, 0x70fffeed, 300, 50, 50),
    };
    nav = kbm::text_nav(r, 3, 120.0f, 55.0f);
    CHECK(nav.hit == 0 && nav.selected == 2 && nav.step == kbm::kLeft && nav.steps == 2);
    // A list of prints that scrolls round its middle, its ends faded: the middle is selected.
    const kbm::MenuText sc[5] = {
        text(1, 0x40808080, 200, 316, 80),
        text(1, 0x80f0f0f0, 210, 339, 60),
        text(1, 0x80f0f0f0, 205, 362, 70),
        text(1, 0x80f0f0f0, 200, 385, 80),
        text(1, 0x40808080, 215, 408, 50),
    };
    nav = kbm::text_nav(sc, 5, 240.0f, 412.0f);
    CHECK(nav.hit == 4 && nav.selected == 2 && nav.scrolls && nav.step == kbm::kDown);
    CHECK(nav.steps == 2);
}

// Moves the grid's highlight at (`hx`, `hy`) one cell the way `pressed` points, from the last cell
// round to the first, as the game's cursor does.
void move_grid_highlight(std::uint16_t pressed, float& hx, float& hy) {
    // Left from the first column goes to the last.
    if (pressed == kbm::kLeft) {
        hx = hx < 60.0f ? 216.5f : hx - 53.5f;
    } else if (pressed == kbm::kRight) {
        // Right from the last column goes to the first.
        hx = hx > 210.0f ? 56.0f : hx + 53.5f;
    } else if (pressed == kbm::kUp) {
        // Up from the first row goes to the last.
        hy = hy < 90.0f ? 328.0f : hy - 48.0f;
    } else if (pressed == kbm::kDown) {
        // Down from the last row goes to the first.
        hy = hy > 320.0f ? 88.0f : hy + 48.0f;
    }
}

// A click on a Going Commando grid's cell: the frame, found by a first step, goes there and
// confirms (a grid that wraps round at its edges, its cursor moving a few ticks after a press).
void test_grid_seek() {
    std::vector<kbm::GuiSprite> s;
    float hx = 56.0f;
    float hy = 88.0f;

    const auto frame = [&] {
        s.clear();

        // Six rows of four cells, 53.5 pixels apart across and 48 down.
        for (int r = 0; r < 6; ++r) {
            // One row of cells.
            for (int c = 0; c < 4; ++c) {
                s.push_back(
                    {0x2420,
                     56.0f + 53.5f * static_cast<float>(c),
                     88.0f + 48.0f * static_cast<float>(r)}
                );
            }
        }

        s.push_back({0x259c, hx, hy});
        s.push_back({0x2388, 250.0f, 200.0f});
    };
    frame();
    kbm::GridSeek g;

    CHECK(!g.seek(s.data(), static_cast<int>(s.size()), 400.0f, 400.0f, true));
    CHECK(g.seek(s.data(), static_cast<int>(s.size()), 162.7f, 177.6f, true));

    int pending = 0;
    std::uint16_t pressed = 0;
    std::uint16_t last = 0;

    // The seek ends with its confirm, or after 200 ticks if it never does.
    for (int t = 0; t < 200 && g.active(); ++t) {
        // A pressed direction moves the highlight three ticks later, wrapping at the grid's edges.
        const bool due = pending == 1;

        pending = std::max(pending - 1, 0);

        // The tick the wait runs out is the one the highlight moves on.
        if (due) {
            move_grid_highlight(pressed, hx, hy);
        }

        frame();
        const std::uint16_t step = g.update(s.data(), static_cast<int>(s.size()), pending == 0);

        // A new press waits three ticks before the highlight moves, as the game's cursor does.
        if (step != 0) {
            pressed = step;
            last = step;
            pending = 3;
        }
    }

    CHECK(!g.active() && g.known() && last == kbm::kCross);
    CHECK(hx == 163.0f && hy == 184.0f);
}

// Going Commando's vendor: an icon of the strip is that many steps from the one in the middle,
// the item's panel buys.
void test_gc_vendor() {
    const kbm::StripIcon strip[4] =
        {{181, 329, 221, 369}, {237, 329, 277, 369}, {293, 329, 333, 369}, {349, 329, 389, 369}};
    CHECK(kbm::gc_strip_steps(strip, 4, 200, 350) == -1);
    CHECK(kbm::gc_strip_steps(strip, 4, 255, 350) == 0);
    CHECK(kbm::gc_strip_steps(strip, 4, 370, 350) == 2);
    CHECK(kbm::gc_strip_steps(strip, 4, 230, 350) == kbm::kGcNoIcon);
    CHECK(kbm::gc_strip_steps(strip, 0, 255, 350) == kbm::kGcNoIcon);
    CHECK(kbm::gc_vendor_panel(256, 170));
    CHECK(!kbm::gc_vendor_panel(420, 170));
}

// Returns the ring's frame after `pressed`: R1 one slot on, L1 one back, round the eight slots.
float turned_ring_frame(std::uint16_t pressed, float frame) {
    // R1 turns the ring one slot on.
    if (pressed == kbm::kR1) {
        return std::fmod(frame + 1.0f, 8.0f);
    }

    // L1 turns it one slot back, seven on round the ring.
    if (pressed == kbm::kL1) {
        return std::fmod(frame + 7.0f, 8.0f);
    }

    return frame;
}

// The Quick Select ring: a slot under the pointer, and its highlight taken there (Cross picks the
// weapon up, R1 or L1 a slot at a time, Cross puts it there).
void test_ring_seek() {
    std::vector<kbm::GuiSprite> s;
    float frame = 1.0f;

    const auto draw = [&] {
        s.clear();

        // The nine slot sprites, all at the ring's centre.
        for (int i = 0; i < 9; ++i) {
            s.push_back({0x1000u + static_cast<std::uint32_t>(i) * 0x10, 363.0f, 128.0f, 0.0f});
        }

        s.push_back({0x2928, 363.0f, 128.0f, frame});
    };
    draw();
    const int n = 10;

    // Slots count clockwise from the top right one, 80 pixels out.
    CHECK(kbm::RingSeek::slot_at(s.data(), n, 363.0f + 57.0f, 128.0f - 57.0f) == 0);
    CHECK(kbm::RingSeek::slot_at(s.data(), n, 363.0f, 208.0f) == 3);
    CHECK(kbm::RingSeek::slot_at(s.data(), n, 363.0f - 80.0f, 128.0f) == 5);
    CHECK(kbm::RingSeek::slot_at(s.data(), n, 363.0f, 128.0f) < 0);

    kbm::RingSeek r;

    r.seek(6);
    std::vector<std::uint16_t> presses;
    int pending = 0;
    std::uint16_t pressed = 0;

    // The seek ends with its last confirm, or after 300 ticks if it never does.
    for (int t = 0; t < 300 && r.active(); ++t) {
        // R1 and L1 turn the ring one slot three ticks after the press.
        const bool due = pending == 1;

        pending = std::max(pending - 1, 0);

        // The tick the wait runs out is the one the ring turns on.
        if (due) {
            frame = turned_ring_frame(pressed, frame);
        }

        draw();
        const std::uint16_t b = r.update(s.data(), n, pending == 0);

        // A new press waits three ticks before the ring turns.
        if (b != 0) {
            presses.push_back(b);
            pressed = b;
            pending = 3;
        }
    }

    // Picked up, then the short way round: 1 to 6 is three back.
    CHECK(!presses.empty() && presses.front() == kbm::kCross && presses.back() == kbm::kCross);
    CHECK(frame == 6.0f);
}

// The vendor's monitors under the pointer (window places of a 640x480 run).
void test_vendor() {
    const auto at = [](float wx, float wy, int count, int cursor, int scroll = 0) {
        return kbm::vendor_hit(wx / 640.0f, wy / 480.0f, count, cursor, scroll);
    };

    CHECK(at(115, 311, 2, 1).spot == kbm::VendorSpot::Buy);
    CHECK(at(527, 309, 2, 1).spot == kbm::VendorSpot::Exit);
    CHECK(at(320, 200, 2, 1).spot == kbm::VendorSpot::None);
    // Two rows: the ammo icon left of the selected one, and the selected one.
    CHECK(at(286, 420, 2, 1).spot == kbm::VendorSpot::Item && at(286, 420, 2, 1).steps == -1);
    CHECK(at(355, 420, 2, 1).spot == kbm::VendorSpot::Item && at(355, 420, 2, 1).steps == 0);
    // Off the narrow monitor of two rows, but on the wider one of seven.
    CHECK(at(450, 420, 2, 1).spot == kbm::VendorSpot::None);
    CHECK(at(450, 420, 7, 0).spot == kbm::VendorSpot::Item && at(450, 420, 7, 0).steps == 5);
    // Many rows: the middle is the selected one, a slot to the right one step on.
    CHECK(at(320, 420, 12, 3).steps == 0 && at(320, 420, 12, 3).spot == kbm::VendorSpot::Item);
    CHECK(at(390, 420, 12, 3).steps == 1);
    CHECK(at(250, 420, 12, 3).steps == -1);
    CHECK(at(320, 420, 0, 0).spot == kbm::VendorSpot::None);

    CHECK(kbm::vendor_step(1, 1, 2) == 0);
    CHECK(kbm::vendor_step(1, 0, 2) == kbm::kLeft);
    CHECK(kbm::vendor_step(0, 4, 7) == kbm::kRight);
    CHECK(kbm::vendor_step(0, 11, 12) == kbm::kLeft);  // round the end
    CHECK(kbm::vendor_step(10, 1, 12) == kbm::kRight);
}

// The action each button icon stands for (key prompts), in the cells' order.
void test_prompts() {
    using kbm::Action;
    using kbm::Context;
    const auto play = kbm::prompt_actions(Context::Play, -1);

    CHECK(play[0] == Action::Jump);         // Cross
    CHECK(play[1] == Action::Wrench);       // Square
    CHECK(play[2] == Action::QuickSelect);  // Triangle
    CHECK(play[3] == Action::Fire);         // Circle
    CHECK(play[4] == Action::FirstPerson);  // L1
    CHECK(play[5] == Action::Strafe);       // L2
    CHECK(play[6] == Action::Crouch);       // R1
    CHECK(play[7] == Action::R2);           // R2
    // Without lock-strafe the strafe key presses nothing: L2 keeps its icon.
    CHECK(kbm::prompt_actions(Context::Play, -1, false, false)[5] == Action::Count);

    const auto menu = kbm::prompt_actions(Context::Menu, -1);

    CHECK(menu[0] == Action::MenuConfirm);
    CHECK(menu[2] == Action::MenuBack);
    CHECK(menu[3] == Action::MenuCircle);
    CHECK(menu[5] == Action::MenuPagePrev);
    CHECK(menu[7] == Action::MenuPageNext);
    // On the map confirm travels (Circle) and Space turns the page (Cross).
    const auto map = kbm::prompt_actions(Context::Menu, -1, true);

    CHECK(map[3] == Action::MenuConfirm);
    CHECK(map[0] == Action::Jump);
    // The race's quit dialog: back is Circle.
    CHECK(kbm::prompt_actions(Context::Dialog, kbm::kDialogQuitRace)[3] == Action::MenuBack);

    // Where only Start counts, no icon changes.
    for (const Action a : kbm::prompt_actions(Context::Cutscene, -1)) {
        CHECK(a == Action::Count);
    }
}

// Checks that the page's preset `p` is the manifest's in `text`: the same name and, in its values,
// the same keys with the same texts and no other.
void check_preset(const std::string& text, const kbm::controls::Preset& p) {
    // The default preset is the page's own defaults, not a manifest preset.
    if (std::string_view(p.id) == "default") {
        return;
    }

    const std::size_t at = text.find(std::string("\"id\": \"") + p.id + "\"");

    CHECK(at != std::string::npos);

    // A missing preset is already a failed check; there is nothing to compare.
    if (at == std::string::npos) {
        return;
    }

    const std::size_t open = text.find("\"values\": {", at);
    const std::size_t close = text.find('}', open);
    const std::string values = text.substr(open, close - open);

    CHECK(
        text.substr(at, open - at).find(std::string("\"name\": \"") + p.name + "\"")
        != std::string::npos
    );
    int ours = 0;

    // Each value the page sets must be in the manifest's values.
    for (const kbm::controls::PresetValue& v : p.values) {
        // Rows with no key are spare room in the preset's table.
        if (v.key == nullptr) {
            continue;
        }

        ++ours;
        CHECK(
            values.find(std::string("\"") + v.key + "\": \"" + v.value + "\"") != std::string::npos
        );
    }

    int theirs = 0;

    // Counts every key the manifest's values have; the loop ends at the last match.
    for (std::size_t i = values.find("\": \""); i != std::string::npos;
         i = values.find("\": \"", i + 1)) {
        ++theirs;
    }

    CHECK(ours == theirs);
}

// Checks that the manifest `text` has a keybind entry for each action, with its default and group.
void test_the_manifest_has_every_keybind(const std::string& text) {
    // Each action has its own keybind entry in the manifest.
    for (const kbm::ActionInfo& a : kbm::kActions) {
        const std::size_t at = text.find(std::string("\"key\": \"") + a.key + "\"");

        CHECK(at != std::string::npos);

        // A missing entry is already a failed check; there is nothing to compare.
        if (at == std::string::npos) {
            continue;
        }

        const std::size_t end = text.find('}', at);
        const std::string object = text.substr(at, end - at);

        CHECK(object.find("\"type\": \"keybind\"") != std::string::npos);
        CHECK(object.find(std::string("\"default\": \"") + a.fallback + "\"") != std::string::npos);
        CHECK(
            object.find(a.group == kbm::Group::Play ? "\"group\": \"play\"" : "\"group\": \"menu\"")
            != std::string::npos
        );
    }
}

// Checks that the manifest `text` has every setting core.hpp reads beside the binds.
void test_the_manifest_has_every_setting(const std::string& text) {
    // Every setting core.hpp reads beside the binds is in the manifest (else it reads its default).
    for (const char* key :
         {"mouse_with_gamepad",
          "mouse_low_latency",
          "prompt_device",
          "gyro",
          "gyro_sensitivity",
          "gyro_sensitivity_y",
          "gyro_space",
          "gyro_invert_x",
          "gyro_invert_y",
          "gyro_button",
          "gyro_button_action",
          "gyro_dead_zone",
          "gyro_smoothing",
          "gyro_calibrate"}) {
        CHECK(text.find(std::string("\"key\": \"") + key + "\"") != std::string::npos);
    }
}

// Checks that the pause menu page's presets are the manifest `text`'s.
void test_the_manifest_has_the_page_presets(const std::string& text) {
    // The pause menu page's presets are the manifest's: the same name and, in its values, the same
    // keys with the same texts and no other.
    for (const kbm::controls::Preset& p : kbm::controls::kPresets) {
        check_preset(text, p);
    }
}

// Checks that the pause menu page's own defaults are the manifest `text`'s.
void test_the_manifest_has_the_page_defaults(const std::string& text) {
    // The page's own defaults are the manifest's.
    for (const kbm::controls::PresetValue& v : kbm::controls::kPageDefaults) {
        const std::size_t at = text.find(std::string("\"key\": \"") + v.key + "\"");

        CHECK(at != std::string::npos);

        // A missing entry is already a failed check; there is nothing to compare.
        if (at == std::string::npos) {
            continue;
        }

        const std::string object = text.substr(at, text.find('}', at) - at);
        const std::string_view value = v.value;
        const bool plain = value == "true" || value == "false" || value.find('.') != value.npos;
        const std::string want = plain ? std::string(value) : "\"" + std::string(value) + "\"";

        CHECK(object.find("\"default\": " + want) != std::string::npos);
    }
}

// Returns the text of the manifest at `path`; a file that cannot be opened is a failed check.
std::string read_manifest(const char* path) {
    const std::ifstream f(path);

    CHECK(f.good());
    std::stringstream s;

    s << f.rdbuf();

    return s.str();
}

// Checks the manifest at `path` against the action table, the settings read and the presets.
void test_manifest(const char* path) {
    const std::string text = read_manifest(path);

    test_the_manifest_has_every_keybind(text);
    test_the_manifest_has_every_setting(text);
    test_the_manifest_has_the_page_presets(text);
    test_the_manifest_has_the_page_defaults(text);
}

// Checks that the pause menu page's pages of keys list every action once.
void test_key_pages_list_every_action_once() {
    std::array<int, kbm::kActionCount> seen{};

    // Each page of keys counts the actions it lists.
    for (const kbm::controls::KeyPage& page : kbm::controls::kKeyPages) {
        CHECK(page.count <= page.actions.size());

        // Counts each action the page lists.
        for (std::size_t i = 0; i < page.count; ++i) {
            ++seen[static_cast<std::size_t>(page.actions[i])];
        }
    }

    // Every action must be on exactly one page, once.
    for (const int n : seen) {
        CHECK(n == 1);
    }
}

// Checks that a key given to an action leaves the others of its group, and the keys' labels.
void test_giving_a_key_and_its_labels() {
    // A key given to an action leaves the others of its group; a menu's key may stay in play.
    kbm::Bindings b;

    b.binds[static_cast<std::size_t>(Action::MoveForward)] = {26, 82};  // W, Up
    b.binds[static_cast<std::size_t>(Action::MenuUp)] = {82, 0};        // Up
    const auto changed = kbm::controls::give(b, Action::Jump, 26);

    CHECK(changed.size() == 2 && changed[0] == Action::Jump && changed[1] == Action::MoveForward);
    CHECK((b.of(Action::MoveForward) == kbm::Binds{82, 0}));
    CHECK((b.of(Action::MenuUp) == kbm::Binds{82, 0}));
    CHECK(kbm::controls::binds_text(b.of(Action::Jump)) == "KeyW");
    CHECK(kbm::controls::binds_label({20, 0}) == "Q");
    CHECK(kbm::controls::binds_label({OPENRAC_BIND_NONE, OPENRAC_BIND_NONE}) == "None");
    // Signs the game's fonts lack read as words.
    CHECK(kbm::controls::game_font_draws("Num -, Left click"));
    CHECK(!kbm::controls::game_font_draws("Num *") && !kbm::controls::game_font_draws("["));
    CHECK(!kbm::controls::game_font_draws("#") && !kbm::controls::game_font_draws("&"));
    CHECK(kbm::controls::key_label("Equal") == "Equals");
    CHECK(kbm::controls::key_label("NumpadMultiply") == "Num multiply");
    CHECK(kbm::controls::key_label("IntlBackslash") == "ISO backslash");
    CHECK(kbm::controls::key_label("NumpadSubtract") == "Num -");
    CHECK(kbm::controls::key_label("KeyW") == "W");
}

// Checks the sensitivity's and the aim sensitivity's steps, and a value off the steps.
void test_the_sensitivity_steps() {
    // The sensitivity's steps, 0.1 to 3.0 by tenths.
    const kbm::controls::Steps& look = kbm::controls::kSensitivitySteps;
    const auto looks = kbm::controls::step_choices(look, 1.0f);

    CHECK(
        looks.labels.size() == 30 && looks.labels.front() == "0.1" && looks.labels.back() == "3.0"
    );
    CHECK(looks.chosen == 9 && kbm::controls::step_value(look, 1.0f, 9) == 1.0);
    // A value the launcher set off the steps is a choice of its own, in its place.
    const auto high = kbm::controls::step_choices(look, 9.8f);

    CHECK(high.labels.size() == 31 && high.chosen == 30 && high.labels.back() == "9.8");
    CHECK(kbm::controls::step_value(look, 9.8f, 30) == static_cast<double>(9.8f));
    const auto between = kbm::controls::step_choices(look, 1.25f);

    CHECK(between.labels.size() == 31 && between.chosen == 12 && between.labels[12] == "1.25");
    CHECK(between.labels[11] == "1.2" && between.labels[13] == "1.3");
    const auto low = kbm::controls::step_choices(look, 0.05f);

    CHECK(low.chosen == 0 && low.labels.front() == "0.05" && low.labels[1] == "0.1");
    CHECK(kbm::controls::step_value(look, 1.0f, 99) == 1.0);

    // The aim's sensitivity by twentieths from 0.10 to 2.00.
    const kbm::controls::Steps& aim = kbm::controls::kAimSensitivitySteps;
    const auto aims = kbm::controls::step_choices(aim, 1.0f);

    CHECK(
        aims.labels.size() == 39 && aims.labels.front() == "0.10" && aims.labels[8] == "0.50"
        && aims.labels.back() == "2.00"
    );
    CHECK(aims.chosen == 18 && kbm::controls::step_value(aim, 1.0f, 18) == 1.0);
    const auto wide = kbm::controls::step_choices(aim, 3.0f);

    CHECK(wide.chosen == 39 && wide.labels.back() == "3.00");
}

// Checks that the gyro's turn, as mouse motion at sensitivity `sens` and the invert `invert`, turns
// the camera by the gyro's own turn.
void check_gyro_turn(float sens, bool invert) {
    kbm::LookTuning t;

    t.sensitivity = sens;
    t.sensitivity_y = sens * 0.5f;
    t.invert_y = invert;
    float dx = 0.0f;
    float dy = 0.0f;

    kbm::gyro_pixels(0.05f, 0.02f, t, dx, dy);
    // 0.05 rad left; 0.02 rad up, which is a pitch below zero (> 0 looks down).
    CHECK(near(kbm::DirectLook::yaw(dx, dy, t), 0.05f, 1e-5f));
    CHECK(near(kbm::DirectLook::pitch(dx, dy, t), -0.02f, 1e-5f));
}

// The gyro as mouse motion (gyro_pixels): whatever the mouse's sensitivity and invert, the camera
// turns by the gyro's own turn, the right way.
void test_gyro_pixels() {
    // Small to large mouse sensitivities.
    for (const float sens : {0.1f, 1.0f, 3.7f, 10.0f}) {
        // Inverting the mouse must not flip the gyro's turn.
        for (const bool invert : {false, true}) {
            check_gyro_turn(sens, invert);
        }
    }

    // A sensitivity of 0 (a hand-edited file): no division by zero.
    kbm::LookTuning zero;

    zero.sensitivity = 0.0f;
    zero.sensitivity_y = 0.0f;
    float dx = 0.0f;
    float dy = 0.0f;

    kbm::gyro_pixels(0.05f, 0.02f, zero, dx, dy);
    CHECK(std::isfinite(dx) && std::isfinite(dy));
}

// Checks odd separators and spaces in a bind setting.
void test_edges_of_bind_parsing() {
    kbm::Binds b;

    // Separators alone, or around a name, hold no bind; a comma at the end is no third bind.
    CHECK(kbm::parse_binds(",, ,", b) && b[0] == 0 && b[1] == 0);
    CHECK(kbm::parse_binds("KeyW,", b) && b[0] == 26 && b[1] == 0);
    CHECK(!kbm::parse_binds("KeyW,,KeyA,KeyS", b) && b[0] == 0 && b[1] == 0);
    CHECK(!kbm::parse_binds("Key W", b));  // no name has a space
}

// Checks the keys' stick with a ramp below zero and all four keys held.
void test_edges_of_the_key_stick() {
    // The keys' stick: a ramp below zero is no ramp, a walk past 1 is held at the stick's reach.
    kbm::MoveTuning move;

    move.rise_ticks = -5.0f;
    kbm::KeyStick keys;

    keys.step(false, false, false, true, false, move);
    CHECK(keys.x == 1.0f);

    // All four keys: they cancel out, and the stick comes back to rest.
    for (int i = 0; i < 3; ++i) {
        keys.step(true, true, true, true, false, move);
    }

    CHECK(keys.x == 0.0f && keys.y == 0.0f);
}

// Checks the mouse's stick with no up and down sensitivity, a huge flick and a long rest.
void test_edges_of_the_mouse_stick() {
    // The mouse's stick: no up and down sensitivity, no tilt; a huge flick stops at the stick's end.
    kbm::LookTuning look;

    look.sensitivity_y = 0.0f;
    kbm::MouseLook m;

    m.step(1e6f, 500.0f, false, look);
    CHECK(m.x == 1.0f && m.y == 0.0f);
    m.step(-1e6f, 0.0f, true, look);
    CHECK(m.x == 0.0f || std::fabs(m.x) <= 1.0f);
    m.step(-1e6f, 0.0f, true, look);
    CHECK(m.x == -1.0f && m.y == 0.0f);
    // Levels out: a held tilt goes back to level once the mouse rests.
    look.sensitivity_y = 1.0f;
    look.pitch_holds = false;
    m.reset();
    m.step(0.0f, 80.0f, false, look);
    CHECK(m.y > 0.0f);

    // Two hundred resting ticks are long enough to level out.
    for (int i = 0; i < 200; ++i) {
        m.step(0.0f, 0.0f, false, look);
    }

    CHECK(m.y == 0.0f);
}

// Checks a short report, a stick value past its reach and the smallest push.
void test_edges_of_the_report() {
    // The report: a short one (no pressure bytes) takes the buttons and sticks only; one too short
    // for the sticks is left alone.
    kbm::Virtual v;

    v.held = kbm::kCross;
    v.left_x = 1.0f;
    std::uint8_t six[6] = {0xFF, 0xFF, 0x80, 0x80, 0x80, 0x80};

    kbm::merge(v, six, 6);
    CHECK(six[1] == static_cast<std::uint8_t>(~(kbm::kCross >> 8)) && six[4] != 0x80);
    std::uint8_t five[5] = {0xFF, 0xFF, 0x80, 0x80, 0x80};

    kbm::merge(v, five, 5);
    CHECK(five[0] == 0xFF && five[1] == 0xFF && five[4] == 0x80);
    // A stick value past its reach is full travel, and the game reads it back so.
    CHECK(
        kbm::stick_byte(5.0f) == kbm::stick_byte(1.0f)
        && kbm::stick_byte(-5.0f) == kbm::stick_byte(-1.0f)
    );
    CHECK(
        kbm::game_axis(kbm::stick_byte(1.0f)) == 1.0f
        && kbm::game_axis(kbm::stick_byte(-1.0f)) == -1.0f
    );
    // The smallest push is past the game's dead zone, never lost in it.
    CHECK(kbm::game_axis(kbm::stick_byte(0.001f)) > 0.0f);
}

// Checks the Quick Select pointer at its dead zone, the slots' borders and an empty weapon ring.
void test_edges_of_the_ring() {
    // The Quick Select: a pointer exactly on the dead zone rests; a dead zone of 0 still caps the
    // pointer (at twice 1 pixel), so turning back answers.
    kbm::RingPointer r;

    r.add(30.0f, 0.0f, 30.0f);
    CHECK(r.stick(30.0f).first == 0.0f);
    r.reset();
    r.add(1000.0f, 0.0f, 0.0f);
    CHECK(r.x == 2.0f && r.stick(0.0f).first == 1.0f);
    r.add(-4.0f, 0.0f, 0.0f);
    CHECK(r.stick(0.0f).first == -1.0f);

    // The ring's slots at their exact borders, and every way round.
    for (int s = 0; s < 8; ++s) {
        const float a = static_cast<float>(s) * 3.14159265f / 4.0f - 3.14159265f / 2.0f;

        CHECK(kbm::ring_slot(std::cos(a), std::sin(a)) == s);
    }

    // The weapon wheel: an empty ring keeps what is in hand; nothing in hand starts at the first.
    const std::array<std::int32_t, 8> empty{};

    CHECK(kbm::cycle_item(empty, 7, 1) == 7 && kbm::cycle_item(empty, 0, -1) == 0);
    const std::array<std::int32_t, 8> one = {0, 0, 5, 0, 0, 0, 0, 0};

    CHECK(kbm::cycle_item(one, 5, 1) == 5 && kbm::cycle_item(one, 0, 1) == 5);
    CHECK(kbm::cycle_item(one, 0, -1) == 5);
}

// Checks unknown modes, a full pulse queue, a menu key's repeat and a diagonal mouse step.
void test_edges_of_contexts_pulses_and_steps() {
    // Where the game is: modes no table has are a menu (its keys are the safe ones).
    CHECK(kbm::context_of(3, 99, -1) == kbm::Context::Menu);
    CHECK(kbm::context_of(-1, -1, -1) == kbm::Context::Menu);

    // The pulses: a fifth waiting one is dropped, the rest go one a tick with a rest between.
    kbm::Pulser p;

    // Five pushes, one more than the queue keeps.
    for (int i = 0; i < 5; ++i) {
        p.push(static_cast<std::uint16_t>(1u << i));
    }

    int sent = 0;

    // Twelve ticks are enough for the four kept pulses and their rests.
    for (int i = 0; i < 12; ++i) {
        sent += p.step() != 0 ? 1 : 0;
    }

    CHECK(sent == 4 && p.idle());
    // A held key in a menu repeats: let go one tick in six after the first 24.
    kbm::Repeat rep;
    int released = 0;

    // The first 24 ticks and two repeat periods of six.
    for (int i = 0; i < 24 + 12; ++i) {
        released += rep.step(true) ? 0 : 1;
    }

    CHECK(released == 2 && !rep.step(false) && rep.ticks == 0);
    // The mouse's steps in a menu: the way it mostly goes wins, a diagonal is not two steps.
    kbm::Stepper st;

    CHECK(st.step(47.0f, 46.0f) == 0);
    CHECK(st.step(1.0f, 0.0f) == kbm::kRight);
}

// Checks the menus' rows and grid cells off their edges and with a layout that cannot be drawn.
void test_edges_of_menu_rows_and_cells() {
    // The menus' rows and cells off the edges.
    const kbm::Rect list{10, 10, 100, 0};

    CHECK(kbm::list_row(list, 3, 0u, 10.0f) == -1);  // no height: no rows
    const kbm::Rect rows{10, 10, 100, 40};

    CHECK(kbm::list_row(rows, 0, 0u, 20.0f) == -1 && kbm::list_row(rows, 3, 0u, 50.0f) == -1);
    CHECK(kbm::list_row(rows, 3, 0u, 49.9f) == 2 && kbm::list_row(rows, 3, 0u, 10.0f) == 0);
    kbm::GridLayout grid;

    CHECK(kbm::grid_cell_at(grid, 0.0f, 0.0f) == -1);  // no layout read
    grid.rect = {0, 0, 100, 100};
    grid.frame_w = grid.frame_h = 10.0f;
    grid.icon_w = grid.icon_h = std::nanf("");
    grid.rows = grid.cols = 2;
    CHECK(!kbm::grid_layout_valid(grid) && kbm::grid_cell_at(grid, 10.0f, 10.0f) == -1);
    CHECK(
        kbm::grid_step(0, 4, 2, 2) == 0 && kbm::grid_step(-1, 0, 2, 2) == 0
        && kbm::grid_step(1, 1, 2, 2) == 0
    );
    CHECK(kbm::grid_step(0, 3, 2, 2) == kbm::kDown && kbm::grid_step(3, 2, 2, 2) == kbm::kLeft);
}

// Checks that the strafe key presses nothing, and draws no icon, without the lock-strafe mod.
void test_strafe_without_the_lock_strafe_mod() {
    // Without the lock-strafe mod the strafe key presses nothing, and no icon is drawn for L2's
    // strafe (the first-person key keeps L1).
    const kbm::ActionSet strafe = kbm::bit(Action::Strafe);

    CHECK(kbm::buttons_for(kbm::Context::Play, strafe, -1, false, false) == 0);
    CHECK(kbm::buttons_for(kbm::Context::Play, strafe, -1, false, true) == kbm::kL2);
    const auto icons = kbm::prompt_actions(kbm::Context::Play, -1, false, false);

    CHECK(icons[5] == Action::Count && icons[4] == Action::FirstPerson);
}

// Checks that a key held into a new context stays out until let go, and one pressed there counts.
void test_edges_of_the_latch() {
    // The latch: a key held into a new place stays out until let go; one pressed there counts.
    kbm::Latch latch;
    const kbm::ActionSet esc = kbm::bit(Action::Pause);
    const kbm::ActionSet space = kbm::bit(Action::Jump);

    CHECK(latch.filter(kbm::Context::Play, esc) == esc);
    CHECK(latch.filter(kbm::Context::Menu, esc | space) == space);
    CHECK(latch.filter(kbm::Context::Menu, esc) == 0);
    CHECK(latch.filter(kbm::Context::Menu, 0) == 0);
    CHECK(latch.filter(kbm::Context::Menu, esc) == esc);
}

}  // namespace

int main(int argc, char** argv) {
    test_bind_parsing();
    test_bind_conflicts();
    test_key_stick();
    test_the_mouse_turns_the_stick();
    test_the_mouse_tilts_the_stick();
    test_direct_look_turns_in_proportion();
    test_the_mouse_turns_and_tilts_the_view_its_way();
    test_the_vector_helpers();
    test_the_follow_tilt_is_held_through_the_game_target();
    test_the_quick_select_ring_slots();
    test_small_motions_add_up_on_the_ring();
    test_report();
    test_weapon_wheel();
    test_contexts();
    test_play_title_and_menu_buttons();
    test_map_buttons();
    test_dialog_buttons();
    test_scene_buttons();
    test_the_latch_across_contexts();
    test_pulses_go_in_order();
    test_a_held_direction_repeats();
    test_the_widget_under_the_mouse();
    test_the_grid_cell_under_the_mouse();
    test_grid_steps_and_list_rows();
    test_the_mouse_steps_in_menus();
    test_vendor();
    test_prompt_spots();
    test_map_drag();
    test_text_nav();
    test_grid_seek();
    test_ring_seek();
    test_gc_vendor();
    test_prompts();
    test_edges_of_bind_parsing();
    test_edges_of_the_key_stick();
    test_edges_of_the_mouse_stick();
    test_edges_of_the_report();
    test_edges_of_the_ring();
    test_edges_of_contexts_pulses_and_steps();
    test_edges_of_menu_rows_and_cells();
    test_strafe_without_the_lock_strafe_mod();
    test_edges_of_the_latch();
    test_gyro_pixels();

    test_manifest(argc > 1 ? argv[1] : KBM_MANIFEST);
    test_key_pages_list_every_action_once();
    test_giving_a_key_and_its_labels();
    test_the_sensitivity_steps();

    // A clean run says so on stdout.
    if (g_failures == 0) {
        std::puts("keyboard-mouse logic: all passed");
    }

    return g_failures == 0 ? 0 : 1;
}
