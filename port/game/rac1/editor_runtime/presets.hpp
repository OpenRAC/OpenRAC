// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the OpenRAC contributors
//
// The behaviour presets' sums, apart from the port so they can be tested: where a moby is and which
// way it faces at a time, from where it started (and where the hero is). The game's axes: z up,
// rotation[2] the yaw in radians, a yaw of 0 facing +x.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

#include "json.hpp"

namespace behaviour {

using cutscene::json::Value;

// Pi, for the turns, which are in radians.
constexpr double kPi = 3.14159265358979323846;
constexpr double kTicksPerSecond = 60.0;  // the port runs every disc at 60 ticks a second

// A point or a turn on the game's axes.
struct V3 {
    float x = 0, y = 0, z = 0;  // Along the game's axes, z up.
};

// The behaviours a moby can be given, by their names in behaviours.json.
enum class Preset {
    Spin,
    Bob,
    Patrol,
    Orbit,
    FaceHero,
    Follow,
    Wander
};

// One moby's behaviour, as behaviours.json gives it, with each field held to a sane range.
struct Behaviour {
    // The placed moby the behaviour drives, by its spawn id; -1 for one the mod makes.
    int spawn_id = -1;
    // A moby the mod makes (another level's class brought for its look): its class, place, turn
    // (radians) and scale; -1 for a placed one, named by spawn_id.
    int oclass = -1;
    float position[3] = {0, 0, 0};
    float rotation[3] = {0, 0, 0};
    float scale = 0;
    // What the moby does.
    Preset preset = Preset::Spin;
    double speed =
        0;  // degrees a second (spin, orbit, face_hero) or units a second (patrol, follow)
    double height = 0;       // bob: how far up and down
    double period = 0;       // bob: seconds for one up and down
    double distance = 0;     // patrol: how far it goes; follow: how near the hero it stops
    double radius = 0;       // orbit
    double range = 0;        // follow: how near the hero must be for it to follow (0: always)
    double pause = 0;        // wander: seconds it stands at each place
    int sequence = -1;       // the class's sequence it plays standing, -1 its own
    int walk_sequence = -1;  // the one it plays while it moves, -1 the standing one
};

// Returns `degrees` in radians.
inline double radians(double degrees) {
    return degrees * kPi / 180.0;
}

// An angle in -pi..pi.
inline double wrap(double a) {
    a = std::fmod(a + kPi, 2.0 * kPi);

    // fmod keeps the sign of a negative angle, so it is moved up into 0..2pi.
    if (a < 0) {
        a += 2.0 * kPi;
    }

    return a - kPi;
}

// `from` turned towards `to` by at most `step` radians, the short way.
inline double turn(double from, double to, double step) {
    const double d = wrap(to - from);

    // Close enough to reach `to` this step: land on it rather than overshoot.
    if (std::fabs(d) <= step) {
        return wrap(to);
    }

    return wrap(from + (d > 0 ? step : -step));
}

// Returns the preset named `name`, or nothing for a name this mod does not know.
inline std::optional<Preset> preset_of(const std::string& name) {
    // Turning in place, at a steady speed.
    if (name == "spin") {
        return Preset::Spin;
    }

    // Up and down in place.
    if (name == "bob") {
        return Preset::Bob;
    }

    // Out along the way it faces and back.
    if (name == "patrol") {
        return Preset::Patrol;
    }

    // Round a centre beside it.
    if (name == "orbit") {
        return Preset::Orbit;
    }

    // Turning in place to face the hero.
    if (name == "face_hero") {
        return Preset::FaceHero;
    }

    // Walking after the hero while the hero is in range.
    if (name == "follow") {
        return Preset::Follow;
    }

    // Roaming between places near its start.
    if (name == "wander") {
        return Preset::Wander;
    }

    return std::nullopt;
}

// A number of `v`, `fallback` when it is missing or not finite, held to lo..hi.
inline double field(const Value& v, double fallback, double lo, double hi) {
    double n = v.number(fallback);

    // A NaN or an infinity in the file falls back to the default.
    if (!std::isfinite(n)) {
        n = fallback;
    }

    // Held to lo..hi, so no value from the file can run a moby away.
    return std::clamp(n, lo, hi);
}

// Each preset's default speed: degrees a second for turns, units a second for moves.
inline double default_speed(Preset preset) {
    // The turning presets in degrees, the moving ones in units.
    switch (preset) {
        case Preset::Spin:
            return 90;
        case Preset::Orbit:
            return 45;
        case Preset::FaceHero:
            return 180;
        case Preset::Wander:
            return 3;
        case Preset::Bob:
        case Preset::Patrol:
        case Preset::Follow:
            return 4;
    }

    return 4;
}

// Reads the class, place, turn and scale of a moby the mod makes of class `oclass` into `b`.
inline void read_made(const Value& v, int oclass, Behaviour& b) {
    b.oclass = oclass;

    // The three axes, each held to a range the game's maps fit in.
    for (int i = 0; i < 3; ++i) {
        b.position[i] = static_cast<float>(field(v["position"][i], 0, -1e6, 1e6));
        b.rotation[i] = static_cast<float>(field(v["rotation"][i], 0, -10, 10));
    }

    b.scale = static_cast<float>(field(v["scale"], 0, 0, 1000));
}

// One entry of behaviours.json' "mobys", or nothing (no spawn id, a preset this mod does not
// know).
// What it leaves out takes the preset's own default.
inline std::optional<Behaviour> behaviour_of(const Value& v) {
    const auto preset = preset_of(v["preset"].string());
    const int id = v["spawn_id"].integer(-1);
    const int oclass = v["class"].integer(-1);
    const bool made = oclass >= 0 && oclass < 0x10000 && v["position"].is_array();

    // An unknown preset, or a placed moby with no usable spawn id (0xFFFF is none), is skipped.
    if (!preset || (!made && (id < 0 || id >= 0xFFFF))) {
        return std::nullopt;
    }

    Behaviour b;

    // A moby the mod makes has no spawn id.
    b.spawn_id = made ? -1 : id;
    b.preset = *preset;

    // Only a moby the mod makes takes its class, place, turn and scale from the file.
    if (made) {
        read_made(v, oclass, b);
    }

    const bool turns =
        *preset == Preset::Spin || *preset == Preset::Orbit || *preset == Preset::FaceHero;
    const double speed = default_speed(*preset);

    b.speed = field(v["speed"], speed, turns ? -3600 : 0, turns ? 3600 : 200);
    b.height = field(v["height"], 1, -100, 100);
    b.period = field(v["period"], 2, 0.05, 600);
    // Follow stops nearer the hero than patrol walks; wander roams wider than orbit circles.
    b.distance = field(v["distance"], *preset == Preset::Follow ? 3 : 8, 0, 1000);
    b.radius = field(v["radius"], *preset == Preset::Wander ? 8 : 4, 0, 1000);
    b.range = field(v["range"], 30, 0, 10000);
    b.pause = field(v["pause"], 2, 0, 600);
    b.sequence = v["sequence"].integer(-1);

    // A sequence index is a byte; anything else means the class's own.
    if (b.sequence < -1 || b.sequence > 255) {
        b.sequence = -1;
    }

    b.walk_sequence = v["walk_sequence"].integer(-1);

    // The walking sequence is held the same way.
    if (b.walk_sequence < -1 || b.walk_sequence > 255) {
        b.walk_sequence = -1;
    }

    return b;
}

// Where a moby is: its start, and where it is now (face_hero and follow go on from there).
struct State {
    V3 start_position, start_rotation;  // Where it began and how it faced.
    V3 position, rotation;              // Where it is now and how it faces.
    V3 target;                          // wander: where it goes next
    double wait = 0;                    // wander: seconds left standing
    std::uint32_t rng = 1;  // wander: its own dice, so a moby wanders the same way each load
};

// Returns the state of a moby starting at `position`, facing `rotation`, with dice seeded by
// `seed`.
// The target starts where it stands, so a wanderer picks its first place on the first step.
inline State start(const V3& position, const V3& rotation, std::uint32_t seed = 1) {
    State s{position, rotation, position, rotation, position};

    // Knuth's multiplicative hash (2654435761) spreads near seeds apart; the + 1 keeps seed 0 from
    // a state of 0, where xorshift stays.
    s.rng = seed * 2654435761u + 1u;

    return s;
}

// A number in 0..1 from the state's dice (xorshift).
inline double dice(State& s) {
    // xorshift32's shifts (13, 17, 5); the low 24 bits over 2^24 make the fraction.
    s.rng ^= s.rng << 13;
    s.rng ^= s.rng >> 17;
    s.rng ^= s.rng << 5;

    return (s.rng & 0xFFFFFF) / double(0x1000000);
}

// The sequence a moby with `b` plays: its walking one while it moved this tick, else its standing
// one.
inline int sequence_for(const Behaviour& b, bool moved) {
    return moved && b.walk_sequence >= 0 ? b.walk_sequence : b.sequence;
}

// The patrol step: out along the way it faced and back.
inline void step_patrol(const Behaviour& b, State& s, double t) {
    const V3& p0 = s.start_position;
    const double yaw0 = s.start_rotation.z;

    // Out along the way it faced, then back, facing the way it goes.
    // A patrol with no speed or no length stands still.
    if (b.speed <= 0 || b.distance <= 0) {
        return;
    }

    const double leg = b.distance / b.speed;
    const double phase = std::fmod(t, 2.0 * leg);
    const bool out = phase < leg;
    const double along = (out ? phase : 2.0 * leg - phase) * b.speed;

    s.position.x = static_cast<float>(p0.x + std::cos(yaw0) * along);
    s.position.y = static_cast<float>(p0.y + std::sin(yaw0) * along);
    // Facing the way it walks, which turns round at each end.
    s.rotation.z = static_cast<float>(out ? wrap(yaw0) : wrap(yaw0 + kPi));
}

// The orbit step: round a centre beside where it started.
inline void step_orbit(const Behaviour& b, State& s, double t) {
    const V3& p0 = s.start_position;
    const double yaw0 = s.start_rotation.z;

    // Round a centre beside it, starting where it stands and facing the way it goes (to its
    // left for a positive speed, to its right for a negative one).
    // The centre is to its left for a positive speed, to its right for a negative one.
    const double side = b.speed >= 0 ? kPi / 2 : -kPi / 2;
    const double from = yaw0 - side;  // the angle of it seen from the centre
    const double cx = p0.x - b.radius * std::cos(from);
    const double cy = p0.y - b.radius * std::sin(from);
    const double a = from + radians(b.speed) * t;

    s.position.x = static_cast<float>(cx + b.radius * std::cos(a));
    s.position.y = static_cast<float>(cy + b.radius * std::sin(a));
    s.rotation.z = static_cast<float>(wrap(a + side));
}

// The face-hero step: turns towards `hero` at the preset's speed.
inline void step_face_hero(const Behaviour& b, State& s, double dt, const V3* hero) {
    // With no hero there is nothing to face.
    if (hero != nullptr) {
        const double to = std::atan2(hero->y - s.position.y, hero->x - s.position.x);

        s.rotation.z = static_cast<float>(turn(s.rotation.z, to, radians(std::fabs(b.speed)) * dt));
    }
}

// The follow step: turns to `hero` and walks up to `distance` short of it.
inline void step_follow(const Behaviour& b, State& s, double dt, const V3* hero) {
    // With no hero there is nothing to follow.
    if (hero == nullptr) {
        return;
    }

    const double dx = hero->x - s.position.x;
    const double dy = hero->y - s.position.y;
    const double far = std::sqrt(dx * dx + dy * dy);

    // Already on the hero, or the hero out of range: stand still.
    if (far < 1e-4 || (b.range > 0 && far > b.range)) {
        return;
    }

    s.rotation.z = static_cast<float>(turn(s.rotation.z, std::atan2(dy, dx), radians(360.0) * dt));
    // It stops `distance` short of the hero.
    const double go = std::fmin(b.speed * dt, far - b.distance);

    // Only move when it is still farther than `distance`.
    if (go > 0) {
        s.position.x = static_cast<float>(s.position.x + dx / far * go);
        s.position.y = static_cast<float>(s.position.y + dy / far * go);
    }
}

// The wander step: walks to a place near its start, stands, picks the next.
inline void step_wander(const Behaviour& b, State& s, double t, double dt) {
    const V3& p0 = s.start_position;

    // Walks to a place within `radius` of where it started, stands there `pause` seconds,
    // then picks the next.
    // Standing at a place until the pause runs out.
    if (s.wait > 0) {
        s.wait -= dt;
        return;
    }

    const double dx = s.target.x - s.position.x;
    const double dy = s.target.y - s.position.y;
    const double far = std::sqrt(dx * dx + dy * dy);

    // At the target, or unable to move: pick the next place, evenly over the circle's area.
    if (far < 0.05 || b.speed <= 0) {
        // The angle's dice come first, then the distance's.
        const double a = 2.0 * kPi * dice(s);
        const double r = b.radius * std::sqrt(dice(s));

        s.target =
            {static_cast<float>(p0.x + r * std::cos(a)),
             static_cast<float>(p0.y + r * std::sin(a)),
             p0.z};

        // It pauses only on arriving, not at the start.
        if (far < 0.05 && t > 0) {
            s.wait = b.pause;
        }

        return;
    }

    s.rotation.z = static_cast<float>(turn(s.rotation.z, std::atan2(dy, dx), radians(360.0) * dt));
    const double go = std::fmin(b.speed * dt, far);

    s.position.x = static_cast<float>(s.position.x + dx / far * go);
    s.position.y = static_cast<float>(s.position.y + dy / far * go);
}

// Moves `s` to time `t` (seconds since the behaviour began; `dt` since the last step). `hero`:
// where the hero is, or null for none.
inline void step(const Behaviour& b, State& s, double t, double dt, const V3* hero) {
    const V3& p0 = s.start_position;
    const double yaw0 = s.start_rotation.z;

    // Each preset moves the moby its own way; the rest of the state stays as it was.
    switch (b.preset) {
        case Preset::Spin:
            s.rotation.z = static_cast<float>(wrap(yaw0 + radians(b.speed) * t));
            break;
        case Preset::Bob:
            s.position.z = static_cast<float>(p0.z + b.height * std::sin(2.0 * kPi * t / b.period));
            break;
        case Preset::Patrol:
            step_patrol(b, s, t);
            break;
        case Preset::Orbit:
            step_orbit(b, s, t);
            break;
        case Preset::FaceHero:
            step_face_hero(b, s, dt, hero);
            break;
        case Preset::Follow:
            step_follow(b, s, dt, hero);
            break;
        case Preset::Wander:
            step_wander(b, s, t, dt);
            break;
    }
}

}  // namespace behaviour
