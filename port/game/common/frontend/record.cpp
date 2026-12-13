// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A run's pad and path in a file (docs/port/DEBUGGING.md, Going anywhere). OPENRAC_RECORD writes
// one; OPENRAC_REPLAY plays its pad back, the same buttons at the same frames, which repeats the
// run where the run is deterministic (OPENRAC_AUDIO_TICKED); OPENRAC_WALK walks through its points
// instead, steering the left stick at the next one, so it gets there however the level's timing
// differs, and a path recorded on one build still walks on the next.
//
// The file is text, a line for each change of the pad and one for each point:
//
//   openrac-play 1 rac2-ntsc 4           the game and the level recorded
//   f 120 bfff 128 128 128 128           from window frame 120, before control: buttons (active
//                                        low), right x y, left x y
//   c 30 ffff 128 128 128 0              the same, 30 frames after control
//   p 45 12.50 80.25 31.00               at 45 frames after control the hero was at x y z
//   w 600                                OPENRAC_WALK waits 600 frames at the point before, the
//                                        stick left alone (written by hand: a fight, a scene)

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "common/env.h"
#include "common/log.h"
#include "frontend.h"
#include "game/common/frontend/state.h"
#include "openrac/game_host.h"

namespace openrac::frontend {
namespace {

// A pad as the game reads it.
struct PadState {
    std::uint16_t buttons = 0xFFFF;                 // Active low: 0xFFFF is no button down.
    std::uint8_t analog[4] = {128, 128, 128, 128};  // Right x y, left x y; 128 is the centre.

    // True when both pads have the same buttons and sticks.
    bool operator==(const PadState& o) const {
        return buttons == o.buttons && std::memcmp(analog, o.analog, sizeof analog) == 0;
    }
};

// A pad held from a frame on.
struct Held {
    bool from_control = false;  // True when `frame` counts from control, not from the start.
    std::int64_t frame = 0;     // The frame the pad is held from.
    PadState pad;               // The pad held.
};

// A point of a walk.
struct Point {
    float x, y, z;  // Where the hero was, in game units.
    int wait = 0;   // Window frames to wait once reached; 0 goes on at once.
};

// Every this many frames a recording notes where the hero is.
constexpr std::int64_t kPointEvery = 15;
// A walk counts a point reached this near it, in game units.
constexpr float kArrived = 2.0f;
// A hero that came no nearer the point for this many frames jumps twice...
constexpr int kJumpAfter = 45;
// ...and after this many the point is given up, and the walk goes on to the next.
constexpr int kGiveUpAfter = 300;
// Cross's bit in the pad's buttons (documented: the PS2 pad's button word).
constexpr std::uint16_t kCross = 0x4000;

// Reads OPENRAC_REPLAY's or OPENRAC_WALK's file.
void read_play(const std::string& path, std::vector<Held>* pad, std::vector<Point>* points) {
    std::ifstream in(path);

    // A file that cannot be read plays nothing.
    if (!in) {
        log::warn("cannot read {}", path);
        return;
    }

    std::string line;

    // One row a line, until the file ends.
    while (std::getline(in, line)) {
        std::istringstream row(line);
        std::string kind;

        row >> kind;

        // A pad change, from window frame (f) or from control (c), when the caller wants the pad.
        if ((kind == "f" || kind == "c") && pad != nullptr) {
            Held held;
            std::string buttons;
            unsigned a[4]{};

            row >> held.frame >> buttons >> a[0] >> a[1] >> a[2] >> a[3];
            held.from_control = kind == "c";
            held.pad.buttons =
                static_cast<std::uint16_t>(std::strtoul(buttons.c_str(), nullptr, 16));

            // The four sticks' values.
            for (int i = 0; i < 4; ++i) {
                held.pad.analog[i] = static_cast<std::uint8_t>(a[i]);
            }

            pad->push_back(held);
        } else if (kind == "p" && points != nullptr) {
            // A point of the path; the frame it was written at is read and not kept.
            std::int64_t frame = 0;
            Point p{};

            row >> frame >> p.x >> p.y >> p.z;
            points->push_back(p);
        } else if (kind == "w" && points != nullptr && !points->empty()) {
            // A wait at the point before; one with no point before is skipped.
            row >> points->back().wait;
        }
    }

    log::info(
        "{}: {} pad changes, {} points", path, pad ? pad->size() : 0, points ? points->size() : 0
    );
}

// Writes `line` to the recording.
void write_line(std::FILE* file, const std::string& line) {
    std::fwrite(line.data(), 1, line.size(), file);
}

// The recording's line for pad `now`: before control it counts window frames (f), after it,
// frames since control (`since`, c).
std::string pad_line(const PadState& now, std::int64_t since) {
    return std::format(
        "{} {} {:04x} {} {} {} {}\n",
        since >= 0 ? 'c' : 'f',
        since >= 0 ? since : static_cast<std::int64_t>(g->index),
        static_cast<unsigned>(now.buttons),
        static_cast<unsigned>(now.analog[0]),
        static_cast<unsigned>(now.analog[1]),
        static_cast<unsigned>(now.analog[2]),
        static_cast<unsigned>(now.analog[3])
    );
}

// Writes where the hero is to the recording, after control every kPointEvery frames (`since`
// counts from control), when the game can say.
void write_hero_point(std::FILE* file, std::int64_t since) {
    float p[3]{};
    float r[3]{};
    std::int32_t state = 0;

    // After control, every kPointEvery frames, where the hero is, when the game can say.
    if (since >= 0 && since % kPointEvery == 0 && openrac_game_hero != nullptr
        && openrac_game_hero(p, r, &state) != 0) {
        write_line(file, std::format("p {} {:.2f} {:.2f} {:.2f}\n", since, p[0], p[1], p[2]));
    }
}

// OPENRAC_RECORD: the pad's changes and the hero's path, as they happen.
void record(const PadState& now) {
    static const std::optional<std::string> path = env_string(env::Var::Record);
    static std::FILE* file = nullptr;
    static PadState last;
    static std::uint64_t written_frame = ~std::uint64_t{0};
    static bool first = true;

    // OPENRAC_RECORD is not set.
    if (!path) {
        return;
    }

    // The file is opened at the first pad read.
    if (first) {
        first = false;
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): never closed; flushed each frame, kept to exit
        file = std::fopen(path->c_str(), "w");

        // The file cannot be opened; nothing is recorded this run.
        if (file == nullptr) {
            log::warn("OPENRAC_RECORD: cannot write {}", *path);
        }
    }

    // One record a window frame: a game may read its pad more than once a frame.
    if (file == nullptr || written_frame == g->index) {
        return;
    }

    written_frame = g->index;
    static bool header = false;

    // The header line, once the level is known.
    if (!header && g_route.level >= 0) {
        header = true;
        write_line(file, std::format("openrac-play 1 {} {}\n", openrac_game.id, g_route.level));
    }

    const std::int64_t since = since_control();

    // A line only when the pad changed; before control it counts window frames (f), after it,
    // frames since control (c).
    if (!(now == last)) {
        last = now;
        write_line(file, pad_line(now, since));
    }

    write_hero_point(file, since);
    std::fflush(file);  // a crash keeps every frame before it
}

// OPENRAC_REPLAY: overrides the pad with the file's, frame by frame.
bool replay(PadState* pad) {
    static const std::optional<std::string> path = env_string(env::Var::Replay);
    static std::vector<Held> held;
    static std::size_t next = 0;
    static PadState now;
    static bool read = false;

    // OPENRAC_REPLAY is not set: the player's pad stays.
    if (!path) {
        return false;
    }

    // The file is read at the first pad read.
    if (!read) {
        read = true;
        read_play(*path, &held, nullptr);
    }

    const std::int64_t since = since_control();

    // Every change whose frame has come is taken in order; the loop stops at the first not due.
    while (next < held.size()) {
        const Held& h = held[next];

        // A change counted from control waits for control; one counted from the start, the frame.
        const bool due =
            h.from_control ? since >= h.frame : static_cast<std::int64_t>(g->index) >= h.frame;

        // This change and the ones after it are still to come.
        if (!due) {
            break;
        }

        now = h.pad;
        ++next;
    }

    *pad = now;

    return true;
}

// OPENRAC_WALK: where the walk is.
struct Walk {
    // The path's points, read from the file once.
    std::vector<Point> points;
    // True once the file has been read.
    bool read = false;
    // The point the walk steers at.
    std::size_t next = 0;
    // The points reached and the points given up, for walk_state.
    unsigned reached = 0;
    unsigned gave_up = 0;
    // The nearest the hero has come to the point, in game units.
    float nearest = 0.0f;
    // The frames the hero has come no nearer the point.
    int waited = 0;
    // The frame since control a point's wait ends at; -1 when no wait runs.
    std::int64_t idle_until = -1;
    // The frame since control last steered; -1 before the first.
    std::int64_t frame = -1;
    // True when this frame's stick and buttons were set by the walk.
    bool steered = false;
    // This frame's left stick, x and y.
    std::uint8_t stick[2] = {128, 128};
    // This frame's buttons held by the walk, active low: Cross while it jumps.
    std::uint16_t held = 0xFFFF;
    // The camera's forward on the ground, unit length (scripted_view).
    float forward[2] = {1.0f, 0.0f};
};

// The walk of OPENRAC_WALK. Only the game thread touches it, in the pad read and scripted_view.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): scripted_pad and scripted_view are free functions with no state pointer (11.4)
Walk g_walk;

// Runs a point's wait: starts it once `target` (`distance` away) is reached, and while it runs
// leaves the stick alone; when it ends the walk goes to the next point. True while a wait ran this
// frame, so walk() steers nothing.
bool waiting_at_point(const Point& target, float distance) {
    // A point with a wait: once reached, the wait runs its window frames however far the hero is
    // pushed (a fight), the stick left alone, and only then does the walk go on. Counted in window
    // frames: a game may read its pad more than once a frame.
    if (target.wait > 0 && g_walk.idle_until < 0 && distance < kArrived) {
        g_walk.idle_until = since_control() + target.wait;
    }

    // A wait runs: the stick is left alone until it ends, then the walk goes to the next point.
    if (g_walk.idle_until >= 0) {
        // The wait has frames left.
        if (since_control() < g_walk.idle_until) {
            return true;
        }

        ++g_walk.reached;
        ++g_walk.next;
        g_walk.waited = 0;
        g_walk.idle_until = -1;
        return true;
    }

    return false;
}

// Gives `pad` this frame's stick and buttons again, when the walk steered this frame.
void steer_again(PadState* pad) {
    // This frame was steered: the same stick and buttons again.
    if (g_walk.steered) {
        pad->analog[2] = g_walk.stick[0];
        pad->analog[3] = g_walk.stick[1];
        pad->buttons = static_cast<std::uint16_t>(pad->buttons & g_walk.held);
    }
}

// Counts `target` (`distance` away) as given up and logs it.
void give_up_point(const Point& target, float distance) {
    ++g_walk.gave_up;
    log::info(
        "walk: point {} ({:.1f} {:.1f} {:.1f}) given up, {:.1f} away, {} frames after control",
        g_walk.next,
        target.x,
        target.y,
        target.z,
        distance,
        since_control()
    );
}

// Steers `pad`'s left stick at the point (`dx`, `dy` away, `distance` in all), counting the frames
// the hero comes no nearer, and jumps when it is stuck.
void steer_at_point(float dx, float dy, float distance, PadState* pad) {
    // Nearer by more than 0.25 game units is progress, and the count of frames starts again.
    if (g_walk.waited == 0 || distance < g_walk.nearest - 0.25f) {
        g_walk.nearest = distance;
        g_walk.waited = 1;
    } else {
        // No nearer this frame.
        ++g_walk.waited;
    }

    // The left stick is relative to the camera: up its forward, right its right.
    const float ux = dx / distance;
    const float uy = dy / distance;
    const float fx = g_walk.forward[0];
    const float fy = g_walk.forward[1];
    const float ahead = ux * fx + uy * fy;
    const float across = ux * fy - uy * fx;

    // The stick's centre is 128 and its reach 127 each way; up is the lower value.
    pad->analog[2] = static_cast<std::uint8_t>(std::clamp(128.0f + across * 127.0f, 0.0f, 255.0f));
    pad->analog[3] = static_cast<std::uint8_t>(std::clamp(128.0f - ahead * 127.0f, 0.0f, 255.0f));

    // A full jump (Cross held, as a player holds it for the full height), then Cross again in
    // the air: a double jump onto a step one jump does not reach.
    const int phase = g_walk.waited % kJumpAfter;

    g_walk.held = 0xFFFF;

    // Stuck past kJumpAfter: Cross for frames 0 to 11 of each cycle, and again for 20 to 31.
    if (g_walk.waited > kJumpAfter && (phase < 12 || (phase >= 20 && phase < 32))) {
        g_walk.held = static_cast<std::uint16_t>(~kCross);
        pad->buttons = static_cast<std::uint16_t>(pad->buttons & ~kCross);
    }

    g_walk.steered = true;
    g_walk.stick[0] = pad->analog[2];
    g_walk.stick[1] = pad->analog[3];
}

// Steers the left stick at the next point of OPENRAC_WALK.
void walk(PadState* pad) {
    static const std::optional<std::string> path = env_string(env::Var::Walk);

    // OPENRAC_WALK is not set, or the hero has no control yet.
    if (!path || since_control() < 0) {
        return;
    }

    // The file is read at the first frame with control.
    if (!g_walk.read) {
        g_walk.read = true;
        read_play(*path, nullptr, &g_walk.points);
    }

    // Steered once a window frame: a game that reads its pad again in the same frame (Up Your
    // Arsenal reads it several times) gets the same stick, and the counts below stay in frames.
    if (since_control() == g_walk.frame) {
        steer_again(pad);
        return;
    }

    g_walk.frame = since_control();
    g_walk.steered = false;

    float hero[3]{};
    float rotation[3]{};
    std::int32_t state = 0;

    // The walk is over, or the game cannot say where the hero is.
    if (g_walk.next >= g_walk.points.size() || openrac_game_hero == nullptr
        || openrac_game_hero(hero, rotation, &state) == 0) {
        return;
    }

    const Point& target = g_walk.points[g_walk.next];
    const float dx = target.x - hero[0];
    const float dy = target.y - hero[1];
    const float distance = std::sqrt(dx * dx + dy * dy);

    // A point's wait runs: the stick is left alone this frame.
    if (waiting_at_point(target, distance)) {
        return;
    }

    // The point is reached, given up, or steered at; the first two go on to the next point.
    if (distance < kArrived) {
        ++g_walk.reached;
    } else if (g_walk.waited >= kGiveUpAfter) {
        // The hero came no nearer for too long.
        give_up_point(target, distance);
    } else {
        // Still on the way: steered at.
        steer_at_point(dx, dy, distance, pad);
        return;
    }

    ++g_walk.next;
    g_walk.waited = 0;
    g_walk.idle_until = -1;
}

}  // namespace

void scripted_pad(std::uint16_t& buttons, std::uint8_t analog[4]) {
    PadState now;

    now.buttons = buttons;
    std::memcpy(now.analog, analog, sizeof now.analog);
    replay(&now);
    walk(&now);
    record(now);
    buttons = now.buttons;
    std::memcpy(analog, now.analog, sizeof now.analog);
}

void scripted_pad_after_mods(int port, std::uint8_t* report, int size) {
    // The report's layout (pad_report.h): buttons (2 bytes), right x y, left x y, 12 pressures.
    constexpr int kReport = 18;
    constexpr unsigned kPressureBit[12] = {5, 7, 4, 6, 12, 13, 14, 15, 10, 11, 8, 9};

    // Only the first pad is scripted, and only a report long enough to hold the buttons, sticks and
    // pressures.
    if (port != 0 || size < kReport) {
        return;
    }

    std::uint16_t buttons = static_cast<std::uint16_t>(report[0] | (report[1] << 8));
    std::uint8_t analog[4];

    std::memcpy(analog, report + 2, sizeof analog);
    const std::uint16_t was = buttons;
    std::uint8_t was_analog[4];

    std::memcpy(was_analog, analog, sizeof was_analog);
    scripted_pad(buttons, analog);

    // The script changed nothing: the report stays as the mods left it.
    if (buttons == was && std::memcmp(analog, was_analog, sizeof analog) == 0) {
        return;
    }

    report[0] = static_cast<std::uint8_t>(buttons);
    report[1] = static_cast<std::uint8_t>(buttons >> 8);
    std::memcpy(report + 2, analog, sizeof analog);

    // A button of the scripted pad is pressed hard, as a pad's pressed button reads.
    for (int n = 0; n < 12; ++n) {
        report[6 + n] = ((buttons >> kPressureBit[n]) & 1) != 0 ? 0 : 0xFF;
    }
}

void scripted_view(const float forward[3]) {
    const float length = std::sqrt(forward[0] * forward[0] + forward[1] * forward[1]);

    // A camera looking straight up or down has no forward on the ground; the last one stays.
    if (length > 0.001f) {
        g_walk.forward[0] = forward[0] / length;
        g_walk.forward[1] = forward[1] / length;
    }
}

std::string walk_state() {
    // No walk has started: JSON null.
    if (!g_walk.read) {
        return "null";
    }

    return std::format(
        "{{\"points\":{},\"reached\":{},\"gave_up\":{},\"next\":{}}}",
        g_walk.points.size(),
        g_walk.reached,
        g_walk.gave_up,
        g_walk.next
    );
}

}  // namespace openrac::frontend
