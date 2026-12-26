// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests program::MovieClock (game/common/program/movie_clock.h) against a simulated sound device:
// a movie's sound does not break off and its time keeps to real time when the player's loop runs
// slower than the game's blanks, its subtitles' blank count follows the sound, and it goes on
// without a device or past the end of its sound. The loop that handed over one blank's sound a
// pass is simulated beside it, to show that these runs did break it.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>

#include "game/common/program/movie_clock.h"
#include "tests/check.h"

namespace {

using openrac::program::FieldRate;
using openrac::program::kMovieReserveMs;
using openrac::program::kNtscFields;
using openrac::program::kPalFields;
using openrac::program::MovieClock;

constexpr int kRate = 48'000;                 // The movies' sound rate (platform::kAudioRate).
constexpr double kBlanks = kNtscFields.hz();  // The console's blanks a second, 59.94.
constexpr int kPerBlank = 800;                // The whole sound frames of one blank at those rates.
constexpr int kDevicePiece = 1024;  // Frames a device takes at a time (SDL's default at 48 kHz).

// A sound device that takes kDevicePiece frames each time that much real time has passed, and
// plays silence for what it does not get.
struct Device {
    double clock = 0.0;         // Real time, in frames of sound.
    double due = 0.0;           // When the device takes its next piece.
    std::uint64_t queued = 0;   // Frames handed over and not taken.
    std::uint64_t missing = 0;  // Frames of silence played for want of sound.
    bool started = false;       // The device has had its first sound.

    // Takes `frames` more into the queue.
    void queue(std::size_t frames) {
        queued += frames;
        started = true;
    }

    // Lets `seconds` of real time pass.
    void pass(double seconds) {
        clock += seconds * kRate;

        // Each piece the device asks for in that time.
        while (due <= clock) {
            const std::uint64_t got = std::min<std::uint64_t>(queued, kDevicePiece);

            queued -= got;
            due += kDevicePiece;

            // Silence before the movie's first sound is no gap.
            if (started) {
                missing += kDevicePiece - got;
            }
        }
    }
};

// How long each pass of the player's loop takes, in seconds, by its number.
using PassTime = std::function<double(int)>;

// A pass time of `fps` passes a second.
PassTime at_fps(double fps) {
    return [fps](int) {
        return 1.0 / fps;
    };
}

// What a simulated movie came to.
struct Outcome {
    std::uint64_t missing = 0;  // Frames of silence in the sound.
    double real = 0.0;          // Seconds of real time that passed.
    double heard = 0.0;         // Seconds of the movie heard.
    int blanks = 0;             // The subtitles' blank count.
};

// Plays `passes` passes with the clock, each taking `pass_time`.
Outcome play_with_clock(int passes, const PassTime& pass_time) {
    MovieClock clock(kRate, kNtscFields);
    Device device;
    Outcome out;

    // One pass of the player's loop: the sound, the picture's blanks, then the wait.
    for (int n = 0; n < passes; ++n) {
        const std::size_t wanted = clock.wanted(device.queued);

        device.queue(wanted);
        clock.played(wanted, device.queued);
        out.blanks += clock.take_blanks();
        out.heard = static_cast<double>(clock.heard()) / kRate;
        out.real = device.clock / kRate;
        out.missing = device.missing;
        device.pass(pass_time(n));
    }

    return out;
}

// Plays them as the player did before the clock: one blank's sound and one blank a pass.
Outcome play_a_blank_a_pass(int passes, const PassTime& pass_time) {
    Device device;
    Outcome out;

    // One pass of the old loop.
    for (int n = 0; n < passes; ++n) {
        device.queue(kPerBlank);
        out.blanks += 1;
        out.heard =
            static_cast<double>(static_cast<std::uint64_t>(n + 1) * kPerBlank - device.queued)
            / kRate;
        out.real = device.clock / kRate;
        out.missing = device.missing;
        device.pass(pass_time(n));
    }

    return out;
}

// Returns whether `out`'s sound had no gap, its movie kept to real time and its subtitles to the
// movie. The device takes its sound a piece at a time, so the time heard is up to a piece ahead.
bool in_step(const Outcome& out) {
    const double piece = static_cast<double>(kDevicePiece) / kRate;

    return out.missing == 0 && std::abs(out.heard - out.real) <= piece + 1e-6
           && std::abs(out.blanks - out.heard * kBlanks) <= 1.0;
}

// At the full frame rate the sound has no gap and everything keeps step.
void test_full_frame_rate() {
    CHECK(in_step(play_with_clock(3600, at_fps(kBlanks))));
}

// Below the full frame rate the old loop broke off for the time it lacked and the movie ran slow;
// the clock keeps the sound whole and the movie in real time. 53 and 43 frames a second are what
// the reported Mac's whole runs averaged; 20 is a far slower one.
void test_slower_frame_rates() {
    // Each frame rate plays 30 seconds.
    for (const int fps : {53, 43, 20}) {
        const Outcome old = play_a_blank_a_pass(30 * fps, at_fps(fps));
        const Outcome now = play_with_clock(30 * fps, at_fps(fps));

        // The old loop's share of silence is what its passes fell short of 60 a second.
        CHECK(old.missing > static_cast<std::uint64_t>(30 * kRate * (60 - fps) / 60 * 9 / 10));
        CHECK(old.heard < 30.0 * fps / 60 + 0.1);
        CHECK(in_step(now));
    }
}

// One pass that takes 100 ms, as a stutter does, is played over from the reserve.
void test_a_single_hitch() {
    const PassTime hitch = [](int n) {
        return n == 300 ? 0.1 : 1.0 / 60.0;
    };

    CHECK(play_a_blank_a_pass(600, hitch).missing > 0);
    CHECK(in_step(play_with_clock(600, hitch)));
}

// A pass longer than the reserve leaves a gap, but the movie goes on where its sound does.
void test_a_hitch_past_the_reserve() {
    const PassTime hitch = [](int n) {
        return n == 300 ? 0.5 : 1.0 / 60.0;
    };
    const Outcome out = play_with_clock(600, hitch);
    const double gap = static_cast<double>(out.missing) / kRate;

    CHECK(gap > 0.0 && gap < 0.5);
    CHECK(std::abs(out.heard + gap - out.real) < 0.05);
    CHECK(std::abs(out.blanks - out.heard * kBlanks) <= 1.0);
}

// The reserve is filled up, never over.
void test_the_reserve() {
    const MovieClock clock(kRate, kNtscFields);

    CHECK(clock.reserve() == kRate * kMovieReserveMs / 1000);
    CHECK(clock.wanted(0) == clock.reserve());
    CHECK(clock.wanted(clock.reserve() - 100) == 100);
    CHECK(clock.wanted(clock.reserve()) == 0);
    CHECK(clock.wanted(clock.reserve() + 100) == 0);
}

// Without a device each pass is one blank of the movie, as at 50 blanks a second, so a silent
// movie does not run faster than its pictures.
void test_no_device() {
    // Both rates the games have.
    for (const FieldRate blanks : {kPalFields, kNtscFields}) {
        MovieClock clock(kRate, blanks);

        // As many passes as come to a whole number of seconds, each one blank.
        for (int n = 0; n < blanks.fields; ++n) {
            clock.silent_blank();
            CHECK(clock.take_blanks() == 1);
        }

        CHECK(clock.heard() == static_cast<std::uint64_t>(blanks.seconds * kRate));
    }
}

// NTSC's fields are 60000 in 1001 seconds, PAL's 50 in one.
void test_the_field_rates() {
    CHECK(kNtscFields.period().count() == 16'683'333);
    CHECK(kPalFields.period().count() == 20'000'000);
    CHECK(std::abs(kNtscFields.hz() - 59.94006) < 1e-5);

    std::int64_t samples = 0;

    // Five NTSC fields are 4004 samples at 48 kHz, each 800 or 801 of them.
    for (int n = 0; n < 5; ++n) {
        const std::int64_t field = kNtscFields.samples(n, kRate);

        CHECK(field == 800 || field == 801);
        samples += field;
    }

    CHECK(samples == 4004);
    CHECK(kPalFields.samples(7, kRate) == 960);
}

// A device lost in the middle of a movie leaves the clock where it was, going on by blanks.
void test_a_device_lost() {
    MovieClock clock(kRate, kNtscFields);

    clock.played(clock.reserve(), 0);
    const std::uint64_t heard = clock.heard();

    clock.silent_blank();
    CHECK(clock.heard() == heard + kPerBlank);
}

// The time heard never goes back, whatever the device says it holds.
void test_the_time_heard_never_goes_back() {
    MovieClock clock(kRate, kNtscFields);

    clock.played(2000, 1000);
    CHECK(clock.heard() == 1000);
    clock.played(0, 1500);
    CHECK(clock.heard() == 1000);
    clock.take_blanks();
    CHECK(clock.take_blanks() == 0);
}

}  // namespace

int main() {
    test_full_frame_rate();
    test_slower_frame_rates();
    test_a_single_hitch();
    test_a_hitch_past_the_reserve();
    test_the_reserve();
    test_no_device();
    test_the_field_rates();
    test_a_device_lost();
    test_the_time_heard_never_goes_back();

    return openrac::test::result();
}
