// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests: they pin the menu sounds' output as it is before render, play and mix are
// split, so the split can be shown to change nothing. The expected values were taken from a run of
// the code under test (section 24.2), not derived. A pin that fails prints the value found.
//
// Each scenario's 16-bit samples are reduced to a few numbers: the peak, the RMS of each quarter,
// the first and last sample that is not zero, and the left channel's zero crossings. They are
// compared with a small tolerance, because the samples come from sin, exp and pow, whose last bits
// differ between C libraries (glibc and the MS CRT); a change to the order of mixing, an envelope
// or a length moves them well past it. The air layers' noise is seeded from how many voices have
// started since the program began, which reset() keeps, so the pins hold only for the tests in the
// order main runs them.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "audio/ui_sounds.h"
#include "tests/check.h"

using namespace openrac::audio;
using ui_sounds::Sound;

namespace {

// 10 ms blocks, as an output asks for them.
constexpr std::size_t kBlock = ui_sounds::kRate / 100;

using Samples = std::vector<int>;

// What a scenario's samples are reduced to (see the file comment).
struct Stats {
    int peak = 0;              // The largest sample's size.
    std::array<int, 4> rms{};  // The RMS of each quarter.
    int first = -1;            // The first sample off zero, -1 for none.
    int last = -1;             // The last sample off zero, -1 for none.
    int crossings = 0;         // The left channel's zero crossings.
};

// Mixes `blocks` blocks into silence and adds every sample to `out`.
void mix_blocks(int blocks, Samples& out) {
    std::vector<std::int16_t> block(kBlock * 2);

    // One block at a time, each from silence.
    for (int i = 0; i < blocks; ++i) {
        std::fill(block.begin(), block.end(), 0);
        ui_sounds::mix(block);
        out.insert(out.end(), block.begin(), block.end());
    }
}

// Returns `blocks` blocks mixed into silence.
Samples mix_blocks(int blocks) {
    Samples out;

    mix_blocks(blocks, out);
    return out;
}

// The RMS of samples [from, to), rounded to 16-bit steps.
int rms(const Samples& s, std::size_t from, std::size_t to) {
    double sum = 0.0;

    // The squares of the range.
    for (std::size_t i = from; i < to; ++i) {
        sum += static_cast<double>(s[i]) * s[i];
    }

    // An empty range has no RMS.
    return to > from
               ? static_cast<int>(std::lround(std::sqrt(sum / static_cast<double>(to - from))))
               : 0;
}

// Returns the peak, each quarter's RMS, the first and last sample off zero and the crossings.
Stats stats(const Samples& s) {
    Stats st;
    int sign = 0;

    // The peak, the first and last sample that is not zero, and the left channel's crossings.
    for (std::size_t i = 0; i < s.size(); ++i) {
        st.peak = std::max(st.peak, std::abs(s[i]));

        // Only samples off zero mark where the sound is.
        if (s[i] != 0) {
            st.first = st.first < 0 ? static_cast<int>(i) : st.first;
            st.last = static_cast<int>(i);
        }

        // The sample's sign.
        const int now = (s[i] > 0 ? 1 : 0) - (s[i] < 0 ? 1 : 0);

        // A crossing is a left sample of the other sign from the last one off zero.
        if (i % 2 == 0 && now != 0) {
            st.crossings += sign != 0 && now != sign ? 1 : 0;
            sign = now;
        }
    }

    const std::size_t q = s.size() / 4;

    // The RMS of each quarter.
    for (std::size_t i = 0; i < 4; ++i) {
        st.rms[i] = rms(s, q * i, i == 3 ? s.size() : q * (i + 1));
    }

    return st;
}

// Whether `got` is within `slack`, or `percent` of `want`, of it.
bool near(int got, int want, int slack, int percent) {
    return std::abs(got - want) <= std::max(slack, std::abs(want) * percent / 100);
}

// Checks a scenario's samples against its pinned numbers; a mismatch prints the numbers found.
void pin(const char* name, const Samples& s, const Stats& want) {
    const Stats got = stats(s);

    bool ok = near(got.peak, want.peak, 2, 1) && near(got.first, want.first, 2, 0)
              && near(got.last, want.last, 48, 1) && near(got.crossings, want.crossings, 4, 1);

    // Each quarter's RMS.
    for (std::size_t i = 0; i < 4; ++i) {
        ok = ok && near(got.rms[i], want.rms[i], 1, 1);
    }

    // Print what was found, so a mismatch can be read.
    if (!ok) {
        std::fprintf(
            stderr,
            "pin %s: {%d, {%d, %d, %d, %d}, %d, %d, %d}\n",
            name,
            got.peak,
            got.rms[0],
            got.rms[1],
            got.rms[2],
            got.rms[3],
            got.first,
            got.last,
            got.crossings
        );
    }

    CHECK(ok);
}

// Checks an exact number; a mismatch prints the number found.
void pin_exact(const char* name, int got, int want) {
    // Print what was found, so a mismatch can be read.
    if (got != want) {
        std::fprintf(stderr, "pin %s: %d\n", name, got);
    }

    CHECK(got == want);
}

// Each made sound, alone, gives the pinned samples over 0.7 s.
void test_each_sound() {
    const Stats want[] = {
        {2170, {268, 0, 0, 0}, 4, 19'184, 361},
        {4286, {781, 1, 0, 0}, 2, 21'935, 213},
        {3534, {620, 0, 0, 0}, 4, 22'985, 166},
        {3358, {628, 4, 0, 0}, 4, 28'304, 180},
        {2922, {815, 62, 0, 0}, 10, 36'496, 1615},
        {2578, {702, 15, 0, 0}, 8, 28'190, 322},
        {2534, {435, 0, 0, 0}, 6, 21'091, 394},
        {3798, {1489, 666, 221, 45}, 58, 67'199, 2475},
        {3660, {1352, 613, 188, 27}, 64, 67'198, 1441},
    };

    // Every sound, the Infobot's made ones too (no clip is loaded).
    for (int s = 0; s <= static_cast<int>(Sound::InfobotClose); ++s) {
        char name[32];

        std::snprintf(name, sizeof name, "each_sound[%d]", s);
        ui_sounds::reset();
        ui_sounds::play(static_cast<Sound>(s));
        pin(name, mix_blocks(70), want[s]);
    }
}

// The same sound again fades the one before out; a layer let go before its delay never starts.
void test_sound_again() {
    const Sound sounds[] = {Sound::Confirm, Sound::Denied, Sound::Open};

    const Stats want[] = {
        {5265, {1372, 30, 0, 0}, 2, 24'803, 247},
        {3358, {935, 355, 3, 0}, 4, 30'224, 194},
        {4114, {1270, 332, 64, 1}, 10, 38'365, 1674},
    };

    // Each sound twice, 20 ms apart; Denied's second layer starts 80 ms in.
    for (std::size_t i = 0; i < 3; ++i) {
        char name[32];

        std::snprintf(name, sizeof name, "sound_again[%zu]", i);
        ui_sounds::reset();
        ui_sounds::play(sounds[i]);
        Samples out = mix_blocks(2);

        ui_sounds::play(sounds[i]);
        mix_blocks(40, out);
        pin(name, out, want[i]);
    }
}

// With all 16 voices taken, a new layer takes the oldest voice.
void test_voices_run_out() {
    ui_sounds::reset();

    // Every sound but the cursor, twice, no block between: 24 layers for 16 voices.
    for (int round = 0; round < 2; ++round) {
        // Each sound in turn.
        for (int s = 1; s <= static_cast<int>(Sound::InfobotClose); ++s) {
            ui_sounds::play(static_cast<Sound>(s));
        }
    }

    pin("voices_run_out", mix_blocks(70), {9175, {2493, 918, 293, 50}, 2, 67'199, 2327});
}

// A cursor sound asked for again at once is dropped, so the output is that of one.
void test_cursor_repeat_dropped() {
    ui_sounds::reset();
    ui_sounds::play(Sound::Cursor);
    const Samples once = mix_blocks(20);

    ui_sounds::reset();
    ui_sounds::play(Sound::Cursor);
    ui_sounds::play(Sound::Cursor);
    CHECK(mix_blocks(20) == once);
}

// The blocks a sound and its room take before the bus rests.
void test_tail_length() {
    const Sound sounds[] = {Sound::Cursor, Sound::InfobotOpen};
    const int want[] = {34, 100};

    // A short sound and a long one.
    for (std::size_t i = 0; i < 2; ++i) {
        char name[32];

        std::snprintf(name, sizeof name, "tail_blocks[%zu]", i);
        ui_sounds::reset();
        ui_sounds::play(sounds[i]);
        int blocks = 0;

        // Mix until the bus rests.
        while (ui_sounds::sounding() && blocks < 1000) {
            mix_blocks(1);
            ++blocks;
        }

        pin_exact(name, blocks, want[i]);
    }
}

// A block mixed while nothing sounds is left exactly as it was, in floats and in 16 bits.
void test_quiet_mix_leaves_the_block() {
    ui_sounds::reset();
    std::vector<float> floats(kBlock * 2, 0.3f);
    std::vector<std::int16_t> shorts(kBlock * 2, 1234);

    ui_sounds::mix(std::span<float>(floats));
    ui_sounds::mix(std::span<std::int16_t>(shorts));
    CHECK(std::all_of(floats.begin(), floats.end(), [](float f) { return f == 0.3f; }));
    CHECK(std::all_of(shorts.begin(), shorts.end(), [](std::int16_t s) { return s == 1234; }));
}

// Mixed over the game's sound, 16-bit blocks clamp at both ends.
void test_mix_over_clamping_game_sound() {
    ui_sounds::reset();
    ui_sounds::play(Sound::Open);
    Samples out;

    // Ten blocks of loud game sound, left high and right low; the clamp shows in what is added.
    for (int b = 0; b < 10; ++b) {
        std::vector<std::int16_t> block(kBlock * 2);

        // Left and right.
        for (std::size_t i = 0; i < block.size(); ++i) {
            block[i] = i % 2 == 0 ? 32'000 : -32'000;
        }

        ui_sounds::mix(block);

        // What the menu added, less the game's sound.
        for (std::size_t i = 0; i < block.size(); ++i) {
            out.push_back(block[i] - (i % 2 == 0 ? 32'000 : -32'000));
        }
    }

    pin("over_game_clamped", out, {2922, {1233, 889, 594, 393}, 10, 9599, 186});
}

// Mixed over the game's sound in odd-sized blocks, whose last sample is no frame and is kept.
void test_mix_over_odd_blocks() {
    ui_sounds::reset();
    ui_sounds::play(Sound::Page);
    Samples out;

    // Ten float blocks of an odd size, less the game's level, in 16-bit steps.
    for (int b = 0; b < 10; ++b) {
        std::vector<float> block(kBlock * 2 + 1, 0.25f);

        ui_sounds::mix(std::span<float>(block));
        CHECK(block.back() == 0.25f);

        // Every sample of the block.
        for (const float s : block) {
            out.push_back(
                static_cast<int>(std::lround((static_cast<double>(s) - 0.25) * 32'768.0))
            );
        }
    }

    pin("over_game_float", out, {2534, {1103, 313, 96, 31}, 6, 9608, 211});
    ui_sounds::reset();
    ui_sounds::play(Sound::Back);
    std::vector<std::int16_t> odd(kBlock * 2 + 1, 101);

    ui_sounds::mix(odd);
    pin_exact("over_game_odd_last", odd.back(), 101);
}

// A receiving clip plays dry; a missing or empty one is refused; -1 and a new clip stop it.
void test_pickup_clips() {
    std::vector<std::int16_t> ramp(2000);

    // A ramp up and back, as a clip.
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<std::int16_t>((i % 200) * 100 - 10'000);
    }

    ui_sounds::reset();
    ui_sounds::set_pickup_audio(7, ramp, 24'000);
    ui_sounds::set_pickup_audio(9, {}, 24'000);
    CHECK(!ui_sounds::play_pickup_audio(8));
    CHECK(!ui_sounds::play_pickup_audio(9));
    CHECK(ui_sounds::play_pickup_audio(7));
    pin("pickup_alone", mix_blocks(12), {10'000, {5681, 5976, 4898, 0}, 0, 7999, 19});

    // Pinned as found: 12 blocks in, the 8.3-block clip is over, yet the bus still counts as
    // sounding for the room's tail, which a dry clip never feeds.
    pin_exact("pickup_sounding", ui_sounds::sounding() ? 1 : 0, 1);
    ui_sounds::reset();
    CHECK(ui_sounds::play_pickup_audio(7));
    Samples out = mix_blocks(1);

    CHECK(ui_sounds::play_pickup_audio(-1));
    mix_blocks(2, out);
    pin("pickup_stopped", out, {10'000, {5296, 4829, 0, 0}, 0, 959, 2});
    CHECK(ui_sounds::play_pickup_audio(7));
    out = mix_blocks(1);
    ui_sounds::set_pickup_audio(7, ramp, 44'100);
    mix_blocks(2, out);
    pin("pickup_replaced", out, {10'000, {5296, 4829, 0, 0}, 0, 959, 2});
    ui_sounds::reset();
    CHECK(ui_sounds::play_pickup_audio(7));
    ui_sounds::play(Sound::Confirm);
    pin("pickup_with_sound", mix_blocks(30), {12'585, {4648, 50, 2, 0}, 0, 21'935, 190});
}

// A loaded Infobot clip plays forward to open and reversed to close, in place of the made sounds.
void test_infobot_clip() {
    std::vector<std::int16_t> cue(4410);

    // A falling saw, so forward and reversed differ.
    for (std::size_t i = 0; i < cue.size(); ++i) {
        cue[i] = static_cast<std::int16_t>(8000 - static_cast<int>(i % 441) * 30);
    }

    ui_sounds::set_infobot_audio(cue, 22'050);
    ui_sounds::reset();
    ui_sounds::play(Sound::InfobotOpen);
    pin("infobot_open", mix_blocks(60), {9315, {4032, 2160, 11, 0}, 0, 41'984, 79});
    ui_sounds::reset();
    ui_sounds::play(Sound::InfobotClose);
    pin("infobot_close", mix_blocks(60), {8228, {3869, 2441, 13, 0}, 0, 42'652, 58});
    ui_sounds::reset();
    ui_sounds::play(Sound::InfobotOpen);
    ui_sounds::play(Sound::Cursor);
    pin("infobot_with_cursor", mix_blocks(60), {9564, {4041, 2160, 11, 0}, 0, 41'984, 79});
    ui_sounds::set_infobot_audio({}, 0);
}

}  // namespace

// Runs each scenario and returns the result of its checks.
int main() {
    test_each_sound();
    test_sound_again();
    test_voices_run_out();
    test_cursor_repeat_dropped();
    test_tail_length();
    test_quiet_mix_leaves_the_block();
    test_mix_over_clamping_game_sound();
    test_mix_over_odd_blocks();
    test_pickup_clips();
    test_infobot_clip();

    return openrac::test::result();
}
