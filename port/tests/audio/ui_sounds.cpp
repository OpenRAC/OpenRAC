// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The menu's sounds: silence until one plays, a soft start (no click), a quiet peak, an end (with
// the room it rings in) within 0.7 s, mixed over what is there; and a held arrow's fast repeats, or
// every sound pressed at once again and again, never louder than a few tones together nor longer.

#include "audio/ui_sounds.h"

#include <algorithm>
#include <cstdlib>
#include <span>
#include <vector>

#include "tests/check.h"

using namespace openrac::audio;

namespace {

// 10 ms blocks, as an output asks for them.
constexpr std::size_t kBlock = ui_sounds::kRate / 100;

// Returns the largest magnitude among `samples`.
int peak(const std::vector<std::int16_t>& samples) {
    int p = 0;

    // Every sample, both channels.
    for (const std::int16_t s : samples) {
        p = std::max(p, std::abs(static_cast<int>(s)));
    }

    return p;
}

// Mixes `blocks` blocks into silence; returns every sample.
std::vector<std::int16_t> render(int blocks) {
    std::vector<std::int16_t> all;
    std::vector<std::int16_t> block(kBlock * 2);

    // Each block starts silent, so only the menu's sounds are in it.
    for (int i = 0; i < blocks; ++i) {
        std::fill(block.begin(), block.end(), 0);
        ui_sounds::mix(block);
        all.insert(all.end(), block.begin(), block.end());
    }

    return all;
}

// Checks the Infobot cues: the built-in tones, and the disc cues that replace them.
void check_infobot() {
    using ui_sounds::Sound;

    // Portable Infobot motor/chirp cues remain audible, soft and finite.
    for (const Sound s : {Sound::InfobotOpen, Sound::InfobotClose}) {
        ui_sounds::reset();
        ui_sounds::play(s);
        const auto out = render(120);

        CHECK(peak(out) > 300 && peak(out) < 32767 / 4);
        CHECK(!ui_sounds::sounding());
    }

    // Disc cues resample from their native rate and finish in either direction.
    // They replace the fallback tone and survive resetting playback between acquisitions.
    std::vector<std::int16_t> cue(22050, 0);

    std::fill(cue.begin() + 2205, cue.begin() + 6615, 2000);
    ui_sounds::set_infobot_audio(cue, 22050);
    ui_sounds::reset();
    ui_sounds::play(Sound::InfobotOpen);
    const auto opening = render(140);

    CHECK(peak(opening) > 1000);
    CHECK(peak(std::vector<std::int16_t>(opening.begin(), opening.begin() + 4800)) == 0);
    CHECK(!ui_sounds::sounding());
    ui_sounds::reset();
    ui_sounds::play(Sound::InfobotClose);
    const auto closing = render(140);

    CHECK(peak(std::vector<std::int16_t>(closing.begin(), closing.begin() + 48000)) == 0);
    CHECK(peak(closing) > 1000);
    CHECK(!ui_sounds::sounding());
    ui_sounds::set_infobot_audio({}, 0);
}

// Checks silence when nothing plays, then each of `all` alone from silence.
void check_each(std::span<const ui_sounds::Sound> all) {
    using ui_sounds::Sound;

    // Nothing plays: silence.
    ui_sounds::reset();
    CHECK(peak(render(5)) == 0);
    CHECK(!ui_sounds::sounding());

    // Each sound alone, from silence.
    for (const Sound s : all) {
        ui_sounds::reset();
        ui_sounds::play(s);
        CHECK(ui_sounds::sounding());
        const std::vector<std::int16_t> out = render(70);  // 0.7 s
        const int p = peak(out);

        CHECK(p > 300);        // heard
        CHECK(p < 32767 / 4);  // and soft: under -12 dB
        // A soft start: its first 0.2 ms is near silence (no click).
        int first = 0;

        // The first 10 stereo frames.
        for (std::size_t i = 0; i < std::size_t{10} * 2; ++i) {
            first = std::max(first, std::abs(static_cast<int>(out[i])));
        }

        CHECK(first < p / 4);
        CHECK(!ui_sounds::sounding());  // over, its room too, within 0.7 s
    }
}

// Checks a sound mixed over loud input, a held cursor, and all of `all` pressed together.
void check_mixing(std::span<const ui_sounds::Sound> all) {
    using ui_sounds::Sound;

    // Mixed over the game's sound, saturating rather than wrapping.
    ui_sounds::reset();
    ui_sounds::play(Sound::Open);
    std::vector<std::int16_t> loud(kBlock * 2 * 10, 32000);

    // One output block at a time, as an output asks.
    for (std::size_t at = 0; at < loud.size(); at += kBlock * 2) {
        ui_sounds::mix(std::span<std::int16_t>(loud.data() + at, kBlock * 2));
    }

    CHECK(*std::min_element(loud.begin(), loud.end()) > 20000);

    // A held arrow: a cursor sound asked for every frame. The repeats are thinned and fade the one
    // before out, so the level stays that of one tone.
    ui_sounds::reset();
    ui_sounds::play(Sound::Cursor);
    const int one = peak(render(20));

    ui_sounds::reset();
    std::vector<std::int16_t> held;

    // Two seconds of frames at 60 a second, one block each.
    for (int frame = 0; frame < 120; ++frame) {
        ui_sounds::play(Sound::Cursor);
        const std::vector<std::int16_t> block = render(1);

        held.insert(held.end(), block.begin(), block.end());
    }

    CHECK(peak(held) <= one + one / 10);

    // Every sound pressed together, again and again: bounded, and over soon after.
    ui_sounds::reset();
    std::vector<std::int16_t> storm;

    // One second of frames, every sound asked for in each.
    for (int frame = 0; frame < 60; ++frame) {
        // All seven sounds in the same frame.
        for (const Sound s : all) {
            ui_sounds::play(s);
        }

        const std::vector<std::int16_t> block = render(1);

        storm.insert(storm.end(), block.begin(), block.end());
    }

    CHECK(peak(storm) < 32767 * 3 / 4);
    render(70);
    CHECK(!ui_sounds::sounding());
}

}  // namespace

// Checks each menu sound alone, mixed over loud input, held, and all pressed together.
int main() {
    using ui_sounds::Sound;
    const Sound all[] =
        {Sound::Cursor,
         Sound::Confirm,
         Sound::Back,
         Sound::Denied,
         Sound::Open,
         Sound::Close,
         Sound::Page};

    check_infobot();
    check_each(all);
    check_mixing(all);

    return openrac::test::result();
}
