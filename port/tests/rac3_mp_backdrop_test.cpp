// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The same flights serve both releases. Exercise the game camera and the window's switching
// policy without a disc, a graphics device or a server.

#include <array>
#include <cmath>

#include "game/common/frontend/backdrop_cycle.h"
#include "mp_backdrop.h"
#include "tests/check.h"

namespace {

using openrac::frontend::BackdropCycle;
using openrac::frontend::MapRead;
using Point = std::array<float, 3>;
constexpr int kFirst = RAC3_BACKDROP_FIRST;
constexpr int kLast = RAC3_BACKDROP_LAST;

// Distance in level units.
float distance(Point a, Point b) {
    return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

// Sample the real paths ten times a second. No stop, reversal or swing of the view through a key.
void test_camera(int level) {
    constexpr int kSteps = 230;

    Point eye{};
    Point target{};
    Point direction{};
    float fastest_turn = 0;

    rac3_backdrop_camera(level, 0, eye.data(), target.data());
    float shortest = 1000;
    float longest = 0;

    for (int i = 0; i <= kSteps; ++i) {
        const auto last = eye;
        const auto previous = direction;

        rac3_backdrop_camera(level, static_cast<float>(i) / kSteps, eye.data(), target.data());
        const float aim = distance(eye, target);

        CHECK(std::isfinite(aim) && aim > 10);

        for (std::size_t n = 0; n < eye.size(); ++n) {
            direction[n] = (target[n] - eye[n]) / aim;
        }

        // The first sample supplies the reference for the next one.
        if (i > 0) {
            const float step = distance(last, eye);

            shortest = std::min(shortest, step);
            longest = std::max(longest, step);
            fastest_turn = std::max(fastest_turn, distance(direction, previous));
        }
    }

    CHECK(fastest_turn < 0.02f);
    CHECK(shortest > 0);
    CHECK(longest < 1.05f * shortest);
    const auto end = eye;

    rac3_backdrop_camera(level, 2, eye.data(), target.data());
    CHECK(distance(end, eye) == 0);
}

// A cold start keeps the flat picture. Once a map is active there is no more polling until
// three seconds before the next flight. Repeating one chosen map never reads the files again.
void test_read_ahead() {
    BackdropCycle c;
    int polls = 0;

    const auto poll = [&](int number) {
        ++polls;
        CHECK(number == kFirst || number == kFirst + 1);
        return polls == 1 ? MapRead::Waiting : MapRead::Ready;
    };

    c.advance(kFirst, kLast, -1, 1, poll);
    CHECK(c.level == -1);
    c.advance(kFirst, kLast, -1, 1, poll);
    CHECK(c.level == kFirst);
    c.advance(kFirst, kLast, -1, 19, poll);
    CHECK(polls == 2);
    c.advance(kFirst, kLast, -1, 1, poll);
    CHECK(polls == 3 && c.level == kFirst && c.shade() == 0);
    c.advance(kFirst, kLast, kFirst, 3, poll);
    CHECK(polls == 3 && c.level == kFirst && c.elapsed == 0);
}

// A map that is still loading holds the last good view even beyond the scheduled change.
void test_late_read() {
    BackdropCycle c;

    const auto ready = [](int) {
        return MapRead::Ready;
    };
    c.advance(kFirst, kLast, -1, 1, ready);
    CHECK(c.level == kFirst);
    c.advance(kFirst, kLast, -1, 1, ready);
    c.advance(kFirst, kLast, -1, 24, [](int) { return MapRead::Waiting; });
    CHECK(c.level == kFirst && c.shade() == 0);
    c.advance(kFirst, kLast, -1, 0.4f, ready);
    CHECK(c.level == kFirst && c.shade() > 0 && c.shade() < 1);
    c.advance(kFirst, kLast, -1, 0.5f, ready);
    CHECK(c.level == kFirst + 1 && c.shade() == 1 && c.elapsed == 0);
}

// Missing levels are tried once per visit. A missing selection cannot show another map.
void test_missing() {
    BackdropCycle c;
    int reads = 0;

    const auto missing = [&](int) {
        ++reads;
        return MapRead::Missing;
    };
    c.advance(kFirst, kLast, -1, 1, missing);
    c.advance(kFirst, kLast, -1, 1, missing);
    CHECK(c.level == -1 && reads == 10);
    c = {};
    const auto partial = [](int level) {
        return level == kLast ? MapRead::Ready : MapRead::Missing;
    };
    c.advance(kFirst, kLast, -1, 1, partial);
    CHECK(c.level == kLast);
    c.advance(kFirst, kLast, kFirst, 1, partial);
    CHECK(c.level == -1);
    c.advance(kFirst, kLast, kLast, 1, partial);
    CHECK(c.level == kLast);
}

// Returning to the current choice reverses a fade, and only the newest request can win.
void test_changed_selection() {
    BackdropCycle c;

    const auto ready = [](int) {
        return MapRead::Ready;
    };
    c.advance(kFirst, kLast, kFirst, 1, ready);
    c.advance(kFirst, kLast, kFirst, 1, ready);
    c.advance(kFirst, kLast, kLast, 0.4f, ready);
    CHECK(c.level == kFirst && c.shade() > 0);
    c.advance(kFirst, kLast, kFirst, 1, ready);
    CHECK(c.level == kFirst && c.shade() == 0);
    c.advance(kFirst, kLast, kLast, 1, [](int) { return MapRead::Waiting; });
    CHECK(c.level == kFirst);
    c.advance(kFirst, kLast, 44, 1, ready);
    CHECK(c.level == 44);
    c.advance(kFirst, kLast, 44, 24, ready);
    CHECK(c.level == 44 && c.elapsed == 0);
}

// Run two complete tours at each release's tick rate and check the order through the wrap.
void test_rotation(int rate) {
    BackdropCycle c;
    int changes = 0;

    const auto ready = [](int) {
        return MapRead::Ready;
    };

    for (int i = 0; i < 462 * rate; ++i) {
        const int before = c.level;

        c.advance(kFirst, kLast, -1, 1.0f / static_cast<float>(rate), ready);
        CHECK(c.shade() >= 0 && c.shade() <= 1);

        // Between uploads the active level must be stable.
        if (c.level == before) {
            continue;
        }

        CHECK(c.shade() == 1);
        CHECK(c.level == kFirst + changes % 10);
        ++changes;
    }

    CHECK(changes == 21);
}

}  // namespace

int main() {
    for (int level = kFirst; level <= kLast; ++level) {
        test_camera(level);
    }

    test_read_ahead();
    test_late_read();
    test_missing();
    test_changed_selection();
    test_rotation(50);
    test_rotation(60);

    return openrac::test::result();
}
