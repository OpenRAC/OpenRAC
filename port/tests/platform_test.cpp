// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The platform layer without a window: the DualShock 2 state and its read
// buffer, the keyboard table, the conversions from SDL's ranges, the frame
// pacer on a fake clock, and the audio output on SDL's dummy driver.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

#include "check.h"
#include "platform/audio.h"
#include "platform/audio_ring.h"
#include "platform/clock.h"
#include "platform/input.h"
#include "platform/pad.h"
#include "platform/window.h"

namespace {

using namespace openrac::platform;

// Pins the buttons' bits in the console's order and the pad's held buttons and pressures.
void pad_bits() {
    // The console's order: Select is bit 0, Left bit 7, L2 bit 8, Square bit 15.
    CHECK(static_cast<std::uint16_t>(Button::Select) == 0x0001);
    CHECK(static_cast<std::uint16_t>(Button::Start) == 0x0008);
    CHECK(static_cast<std::uint16_t>(Button::Up) == 0x0010);
    CHECK(static_cast<std::uint16_t>(Button::Left) == 0x0080);
    CHECK(static_cast<std::uint16_t>(Button::L2) == 0x0100);
    CHECK(static_cast<std::uint16_t>(Button::R1) == 0x0800);
    CHECK(static_cast<std::uint16_t>(Button::Triangle) == 0x1000);
    CHECK(static_cast<std::uint16_t>(Button::Cross) == 0x4000);
    CHECK(static_cast<std::uint16_t>(Button::Square) == 0x8000);

    Pad pad;

    CHECK(pad.buttons == 0xFFFF);  // active low: nothing held
    pad.set(Button::Cross, true, 0xC0);
    pad.set(Button::Start, true);
    CHECK(pad.held(Button::Cross));
    CHECK(pad.held(Button::Start));
    CHECK(!pad.held(Button::Circle));
    CHECK(pad.buttons == static_cast<std::uint16_t>(0xFFFF & ~0x4000 & ~0x0008));
    CHECK(pad.pressure[static_cast<std::size_t>(Pressure::Cross)] == 0xC0);
    pad.set(Button::Cross, false);
    CHECK(!pad.held(Button::Cross));
    CHECK(pad.pressure[static_cast<std::size_t>(Pressure::Cross)] == 0);
    CHECK(pressure_of(Button::Select) == Pressure::Count);
    CHECK(pressure_of(Button::R2) == Pressure::R2);
}

// Pins the bytes of the pad's read buffer, disconnected and with buttons, sticks and pressures.
void read_buffer() {
    Pad pad;
    std::array<std::uint8_t, kPadBufferSize> out{};

    pad.write_read_buffer(out);
    CHECK(out[0] == 0xFF);  // disconnected: a failed read

    pad.connected = true;
    pad.set(Button::Left, true, 0x55);
    pad.set(Button::R2, true, 0x99);
    pad.left_x = 0x00;
    pad.right_y = 0xFF;
    pad.write_read_buffer(out);
    CHECK(out[0] == 0x00);
    CHECK(out[1] == kModePressure);
    CHECK(out[2] == static_cast<std::uint8_t>(~0x80));  // Left, low byte
    CHECK(out[3] == static_cast<std::uint8_t>(~0x02));  // R2, high byte
    CHECK(out[4] == 0x80);                              // right stick X
    CHECK(out[5] == 0xFF);                              // right stick Y
    CHECK(out[6] == 0x00);                              // left stick X
    CHECK(out[7] == 0x80);                              // left stick Y
    CHECK(out[9] == 0x55);                              // pressure: left
    CHECK(out[19] == 0x99);                             // pressure: R2
}

// Pins the conversions from SDL's stick and trigger ranges and from keys to the pad's bytes.
void conversions() {
    CHECK(stick_byte(0) == 0x80);
    CHECK(stick_byte(-32768) == 0x00);
    CHECK(stick_byte(32767) == 0xFF);
    CHECK(stick_byte(-128) == 0x7F);
    CHECK(trigger_byte(0) == 0);
    CHECK(trigger_byte(32767) == 0xFF);
    CHECK(trigger_byte(-5) == 0);
    CHECK(key_stick_byte(-1) == 0x00);
    CHECK(key_stick_byte(0) == 0x80);
    CHECK(key_stick_byte(1) == 0xFF);
}

// A round stick's diagonal reaches the square's corner, as a DualShock 2's does; along an axis,
// partly pushed, or already square, it stays where it was.
void squared_sticks() {
    const auto near = [](float a, float b) {
        return std::abs(a - b) < 1e-4f;
    };
    const auto squared = [](float x, float y) {
        square_stick(x, y);
        return std::pair(x, y);
    };
    auto [x, y] = squared(0.7071f, -0.7071f);
    CHECK(near(x, 1.0f) && near(y, -1.0f));
    std::tie(x, y) = squared(0.5f, 0.0f);
    CHECK(near(x, 0.5f) && near(y, 0.0f));
    // Inside 0.8 of the rim, a push and a drift are left as they are.
    std::tie(x, y) = squared(0.25f, 0.25f);
    CHECK(near(x, 0.25f) && near(y, 0.25f));
    std::tie(x, y) = squared(0.55f, 0.55f);
    CHECK(near(x, 0.55f) && near(y, 0.55f));
    std::tie(x, y) = squared(0.03f, -0.04f);
    CHECK(near(x, 0.03f) && near(y, -0.04f));
    // Between, it eases out towards the corner, the direction kept.
    std::tie(x, y) = squared(0.6364f, 0.6364f);
    CHECK(x > 0.6364f && x < 0.9f && near(x, y));
    std::tie(x, y) = squared(1.0f, 0.5f);
    CHECK(near(x, 1.0f) && near(y, 0.5f));
    std::tie(x, y) = squared(0.0f, 0.0f);
    CHECK(x == 0.0f && y == 0.0f);

    // A gamepad's stick that reports a square (a handheld's) is left as it is once its corner
    // has shown it so; a round one keeps being stretched; a new gamepad starts afresh.
    StickGate round;
    float rx = 0.7071f;
    float ry = 0.7071f;

    shape_stick(rx, ry, round);
    CHECK(!round.square && near(rx, 1.0f) && near(ry, 1.0f));
    StickGate square;
    float sx = 1.0f;
    float sy = 1.0f;

    shape_stick(sx, sy, square);
    CHECK(square.square && near(sx, 1.0f) && near(sy, 1.0f));
    sx = 0.7f;
    sy = 0.7f;
    shape_stick(sx, sy, square);
    CHECK(near(sx, 0.7f) && near(sy, 0.7f));

    StickGate gate;
    std::uint8_t bx = 0;
    std::uint8_t by = 0;

    stick_bytes(0, 0, gate, bx, by);
    CHECK(bx == 0x80 && by == 0x80);
    stick_bytes(23170, 23170, gate, bx, by);  // a round stick at 45 degrees, down and right
    CHECK(bx == 0xFF && by == 0xFF);
    stick_bytes(-23170, -23170, gate, bx, by);
    CHECK(bx == 0x00 && by == 0x00);
    stick_bytes(32767, 0, gate, bx, by);
    CHECK(bx == 0xFF && by == 0x80);
    stick_bytes(11585, 11585, gate, bx, by);  // half way: as before the stretch
    CHECK(bx == 0xAD && by == 0xAD);
}

// Pins the keyboard table: Space, Enter, W and L held make Cross, Start, left up and right right.
void keyboard() {
    const std::unique_ptr<bool[]> keys = std::make_unique<bool[]>(SDL_SCANCODE_COUNT);

    keys[SDL_SCANCODE_SPACE] = true;
    keys[SDL_SCANCODE_W] = true;
    keys[SDL_SCANCODE_L] = true;
    keys[SDL_SCANCODE_RETURN] = true;
    Pad pad;

    pad.connected = true;
    apply_keyboard(pad, std::span<const bool>(keys.get(), SDL_SCANCODE_COUNT));
    CHECK(pad.held(Button::Cross));
    CHECK(pad.held(Button::Start));
    CHECK(!pad.held(Button::Square));
    CHECK(pad.left_y == 0x00);  // W: up
    CHECK(pad.left_x == 0x80);
    CHECK(pad.right_x == 0xFF);  // L: right
    CHECK(pad.right_y == 0x80);
}

// Pins the frame pacer on a fake clock: its sleeps, late and long frames, and NTSC's exact rate.
void pacer() {
    // A fake clock that sleeps exactly as asked.
    Nanoseconds now = 1'000'000;
    std::vector<Nanoseconds> sleeps;

    const FramePacer::Clock clock{
        [&] { return now; },
        [&](Nanoseconds d) {
            sleeps.push_back(d);
            now += d;
        }
    };
    CHECK(field_rate(VideoStandard::Pal).hz() == 50.0);
    CHECK(field_rate(VideoStandard::Ntsc).numerator == 60000);

    FramePacer pal(field_rate(VideoStandard::Pal), clock);

    CHECK(pal.wait() == 1);
    CHECK(sleeps.size() == 1 && sleeps[0] == 20'000'000);  // a 50 Hz field
    now += 5'000'000;                                      // a short frame
    CHECK(pal.wait() == 1);
    CHECK(sleeps.back() == 15'000'000);
    now += 50'000'000;  // a long frame: two and a half fields
    CHECK(pal.wait() == 2);
    CHECK(sleeps.size() == 2);  // late: no sleep
    CHECK(pal.wait() == 1);     // back on the schedule
    CHECK(now == pal.deadline(5));
    now += 1'000'000'000;  // a breakpoint: start again
    CHECK(pal.wait() > static_cast<int>(FramePacer::kResyncFields));
    CHECK(pal.wait() == 1);

    // NTSC stays exact over a long run: 60000 fields are 1001 seconds.
    const FramePacer ntsc(field_rate(VideoStandard::Ntsc), clock);

    CHECK(ntsc.deadline(60000) - ntsc.deadline(0) == 1001ull * 1'000'000'000ull);
    CHECK(ntsc.deadline(1) - ntsc.deadline(0) == 16'683'333ull);
}

// Pins that the audio output takes queued samples and opens with a pull callback.
void audio() {
    // The dummy driver (CTest sets SDL_AUDIO_DRIVER=dummy) plays nothing but
    // takes the stream like a device.
    const Platform sdl(kAudio);

    // Without an audio driver the checks cannot run.
    if (!sdl.ok()) {
        std::printf("audio skipped: %s\n", sdl.error().c_str());
        return;
    }

    std::string error;
    auto out = AudioOutput::open(error);

    // A driver that opens no device skips the checks too.
    if (!out) {
        std::printf("audio skipped: %s\n", error.c_str());
        return;
    }

    out->pause(true);
    std::vector<std::int16_t> samples(std::size_t{960} * 2, 1000);  // 20 ms of stereo

    CHECK(out->queue(samples));
    CHECK(out->queued_frames() == 960);
    out->set_gain(0.5f);

    int calls = 0;

    auto pulled = AudioOutput::open(error, [&](std::span<std::int16_t> buffer) {
        ++calls;
        CHECK(buffer.size() % 2 == 0);
    });
    CHECK(pulled != nullptr);
}

// Writes three frames of counting samples into `ring`, then reads them back as two and one, the
// read past the last frame silence; `next` and `expect` carry the count from round to round.
void audio_ring_round(AudioRing& ring, std::int16_t& next, std::int16_t& expect) {
    std::vector<std::int16_t> in(std::size_t{3} * 2);

    // The samples count up, so the order they come out in is checked.
    for (auto& v : in) {
        v = next++;
    }

    CHECK(ring.write(in));
    CHECK(!ring.write(in));  // 3 more do not fit beside 3
    std::vector<std::int16_t> out(std::size_t{2} * 2, -1);

    CHECK(ring.read(out) == 2);

    // The two frames read come in the order they were written.
    for (const std::int16_t v : out) {
        CHECK(v == expect++);
    }

    out.assign(std::size_t{2} * 2, -1);
    CHECK(ring.read(out) == 1);
    const std::int16_t left = expect++;
    const std::int16_t right = expect++;

    CHECK(out[0] == left && out[1] == right);
    CHECK(out[2] == 0 && out[3] == 0);
}

// The frames ahead come out in the order they went in, across the ring's end, and a read past the
// last one is silence for the rest.
void audio_ring() {
    AudioRing ring(5);

    CHECK(ring.capacity() == 5 && ring.ready() == 0 && ring.room() == 5);
    std::int16_t next = 1;
    std::int16_t expect = 1;

    // Seven rounds of three frames in and three out carry the ring past its end several times.
    for (int round = 0; round < 7; ++round) {
        audio_ring_round(ring, next, expect);
    }

    CHECK(ring.read_count() == std::uint64_t{7} * 3);
}

// Mixed ahead: the callback runs on the output's mixer in chunks and keeps frames ready for the
// device, which the output counts as not heard; closing stops the mixer.
void audio_ahead() {
    const Platform sdl(kAudio);

    // Without an audio driver the checks cannot run.
    if (!sdl.ok()) {
        std::printf("audio ahead skipped: %s\n", sdl.error().c_str());
        return;
    }

    std::string error;
    std::atomic<int> calls{0};
    std::atomic<bool> chunks{true};

    auto out = AudioOutput::open(
        error,
        [&](std::span<std::int16_t> buffer) {
            ++calls;
            chunks = chunks && buffer.size() == std::size_t{AudioOutput::kChunkFrames} * 2;
        },
        960
    );

    // A driver that opens no device skips the checks too.
    if (!out) {
        std::printf("audio ahead skipped: %s\n", error.c_str());
        return;
    }

    // Ready before the device's first request.
    CHECK(calls >= 960 / AudioOutput::kChunkFrames);
    CHECK(out->unheard_frames() >= 960);
    std::uint32_t requests = 0;

    // Wait up to a second, in steps of 10 ms, for the device's first request.
    for (int i = 0; i < 100 && requests == 0; ++i) {
        SDL_Delay(10);
        requests += out->take_health().requests;
    }

    CHECK(requests > 0);
    CHECK(chunks);
    out.reset();
}

// A device that stops asking for sound is opened again without holding the caller up, however long
// closing it takes (here for as long as the callback hangs).
void audio_stall() {
    const Platform sdl(kAudio);

    // Without an audio driver the checks cannot run.
    if (!sdl.ok()) {
        std::printf("audio stall skipped: %s\n", sdl.error().c_str());
        return;
    }

    std::string error;
    std::atomic<bool> hang{true};

    // The callback runs on the device's thread and hangs there until the test lets it go.
    auto out = AudioOutput::open(error, [&](std::span<std::int16_t>) {
        // Hang until the test clears `hang`, in steps of 2 ms.
        while (hang) {
            SDL_Delay(2);
        }
    });

    // A driver that opens no device skips the checks too.
    if (!out) {
        std::printf("audio stall skipped: %s\n", error.c_str());
        return;
    }

    std::uint64_t longest = 0;
    const std::uint64_t from = SDL_GetTicks();

    // Past the first wait: by then the output is opening the device again.
    while (SDL_GetTicks() - from < AudioOutput::kStallMs + 700) {
        const std::uint64_t began = SDL_GetTicks();

        CHECK(out->watch(error));
        longest = std::max(longest, SDL_GetTicks() - began);
        SDL_Delay(10);
    }

    CHECK(longest < 100);
    CHECK(out->take_health().reopens == 0);  // still closing: the callback has not returned
    hang = false;
    std::uint32_t reopens = 0;

    // Wait up to two seconds, in steps of 10 ms, for the output to open the device again.
    for (int i = 0; i < 200 && reopens == 0; ++i) {
        SDL_Delay(10);
        CHECK(out->watch(error));
        reopens += out->take_health().reopens;
    }

    CHECK(reopens == 1);
}

// Pins that an output destroyed after SDL quit does not touch SDL's freed state.
void audio_outlives_sdl() {
    // An output destroyed after SDL quit (a static or an exit handler outliving the Platform)
    // must not destroy its stream into SDL's freed state.
    std::unique_ptr<AudioOutput> out;

    {
        const Platform sdl(kAudio);

        // Without an audio driver the check cannot run.
        if (!sdl.ok()) {
            std::printf("audio teardown skipped: %s\n", sdl.error().c_str());
            return;
        }

        std::string error;
        out = AudioOutput::open(error);

        // A driver that opens no device skips the check too.
        if (!out) {
            std::printf("audio teardown skipped: %s\n", error.c_str());
            return;
        }
    }
    out.reset();
}

// Returns rac1's dead zone (process_pad_input: |byte - 0x7F| from 0x30, over 0x4C, per axis).
StickDeadZone rac1_dead_zone() {
    return StickDeadZone{0x30, 0x4C};
}

// Returns the axis value rac1's process_pad_input reads from a stick byte, -1 to 1.
float game_axis(std::uint8_t byte) {
    const int d = std::abs(static_cast<int>(byte) - 0x7F);
    const float f = d >= 0x30 ? std::min(static_cast<float>(d - 0x30) / 76.0f, 1.0f) : 0.0f;

    return byte < 0x7F ? -f : f;
}

// Returns what the game reads for a stick at `x`, `y` turned into bytes through `zone`.
std::pair<float, float> game_read(float x, float y, const StickDeadZone& zone) {
    std::uint8_t bx = 0;
    std::uint8_t by = 0;

    stick_pair_bytes(x, y, zone, bx, by);

    return std::pair(game_axis(bx), game_axis(by));
}

// Checks a push of `length` at several angles against a straight push of that length.
void check_a_push_at_angles(float length) {
    const auto [ax, ay] = game_read(length, 0.0f, rac1_dead_zone());
    const float straight = std::hypot(ax, ay);

    // Angles in radians, a diagonal among them, in all four quarters.
    for (const float angle : {0.3f, 0.7854f, 1.2f, 2.5f, -2.0f}) {
        const float x = length * std::cos(angle);
        const float y = length * std::sin(angle);

        const auto [gx, gy] = game_read(x, y, rac1_dead_zone());
        CHECK(std::abs(std::hypot(gx, gy) - straight) < 0.03f);
        // The direction within the game's steps of 1/76 an axis.
        CHECK(std::abs(std::atan2(gy, gx) - std::atan2(y, x)) < 0.6f / (76.0f * straight));
        // Before, the cross-shaped dead zone took most of a diagonal.
        const auto [ox, oy] = game_read(x, y, StickDeadZone{});
        CHECK(std::hypot(gx, gy) + 1e-4f >= std::hypot(ox, oy));
    }
}

// Returns how far from the centre a stick byte is.
int from_centre(std::uint8_t v) {
    return std::abs(static_cast<int>(v) - 0x7F);
}

// Returns whether a stick at `x`, `y` gives rac1's dead zone the bytes it gives none, or bytes at
// most `further` steps further out.
bool same_bytes(float x, float y, int further = 0) {
    std::uint8_t a = 0;
    std::uint8_t b = 0;
    std::uint8_t c = 0;
    std::uint8_t d = 0;

    stick_pair_bytes(x, y, rac1_dead_zone(), a, b);
    stick_pair_bytes(x, y, StickDeadZone{}, c, d);

    return from_centre(a) - from_centre(c) >= 0 && from_centre(a) - from_centre(c) <= further
           && from_centre(b) - from_centre(d) >= 0 && from_centre(b) - from_centre(d) <= further;
}

// Through rac1's dead zone (process_pad_input: |byte - 0x7F| from 0x30, over 0x4C, per axis) a
// diagonal reads as long as a straight push of the same length, in the stick's own direction;
// without a dead zone, and where the game reads nothing, the bytes are stick_byte()'s.
void sticks_past_the_dead_zone() {
    // Pushes from 0.45 to the rim, each at several angles, against a straight push of that length.
    for (float length = 0.45f; length <= 1.0f; length += 0.05f) {
        check_a_push_at_angles(length);
    }

    // A diagonal at 0.7: was a crawl (each axis 0.49, a little past the dead zone), now a walk.
    const auto [ox, oy] = game_read(0.495f, 0.495f, StickDeadZone{});
    const auto [nx, ny] = game_read(0.495f, 0.495f, rac1_dead_zone());
    CHECK(std::hypot(ox, oy) < 0.3f && std::hypot(nx, ny) > 0.5f);
    // The same bytes as before along an axis, inside the dead zone, and in the corner; left and
    // up a step or two further out, as far as right and down are.
    CHECK(same_bytes(0.8f, 0.0f));
    CHECK(same_bytes(0.0f, -0.6f, 2));
    CHECK(same_bytes(-1.0f, 0.0f));
    CHECK(same_bytes(0.2f, 0.2f));
    CHECK(same_bytes(1.0f, -1.0f));
    CHECK(same_bytes(0.0f, 0.0f));
}

}  // namespace

// Runs each check of the platform layer in turn.
int main() {
    pad_bits();
    read_buffer();
    conversions();
    squared_sticks();
    sticks_past_the_dead_zone();
    keyboard();
    pacer();
    audio();
    audio_ring();
    audio_ahead();
    audio_stall();
    audio_outlives_sdl();

    return openrac::test::result();
}
