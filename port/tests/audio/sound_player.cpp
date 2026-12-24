// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The sound player on banks made here: volumes and pans, a tone keyed on a
// voice and released, the register and skipping grains, instance limits,
// pausing, group volumes, unloading and banks prepared away from the player.

#include "audio/sound_player.h"

#include <algorithm>
#include <cmath>

#include "assets/bytes.h"
#include "tests/check.h"

using namespace openrac;
using namespace openrac::audio;
using assets::ByteWriter;

namespace {

// A grain: type, delay, 32 bytes of parameters.
struct GrainSpec {
    std::uint32_t type;                    // The grain's type number.
    std::int32_t delay = 0;                // The ticks before the grain runs.
    std::array<std::int16_t, 4> params{};  // The grain's first parameters; the rest stay zero.
    std::uint16_t adsr2 = 0x1fc0;          // A tone's: held sustain, fastest linear release.
    std::int8_t priority = 64;             // A tone's voice-steal priority.
};

// The grain types these tests write into their banks.
constexpr std::uint32_t kTone = 1;
constexpr std::uint32_t kLoopStart = 21;
constexpr std::uint32_t kLoopEnd = 22;
constexpr std::uint32_t kStop = 24;
constexpr std::uint32_t kSetRegister = 30;
constexpr std::uint32_t kTestRegister = 34;
constexpr std::uint32_t kKeyOff = 41;

// A sound: its header fields and its grains.
struct SoundSpec {
    std::uint8_t volume = 127;      // The sound's volume, 0 to 127.
    std::uint8_t group = 0;         // The volume group it plays in.
    std::uint8_t limit = 0;         // How many copies may play at once; 0 for no limit.
    std::uint16_t flags = 0;        // The limit mode and other sound flags.
    std::vector<GrainSpec> grains;  // The script the sound runs.
};

// Appends grain `g` to `block`: 0x28 bytes, tones and the other types alike.
void put_grain(ByteWriter& block, const GrainSpec& g) {
    const std::size_t at = block.size();

    block.put(g.type);
    block.put(g.delay);

    // A tone names the sample and its envelope; other grains store their parameters.
    if (g.type == kTone) {
        block.put(g.priority);
        block.put<std::int8_t>(127);  // volume
        block.put<std::int8_t>(-60);  // a 48 kHz sample at note 60
        block.put<std::int8_t>(0);
        block.put<std::int16_t>(0);  // pan
        block.put<std::int8_t>(0);
        block.put<std::int8_t>(127);
        block.put<std::int8_t>(2);
        block.put<std::int8_t>(2);
        block.put<std::uint16_t>(0x000f);  // fastest attack, full sustain
        block.put(g.adsr2);
        block.put<std::uint16_t>(0);
        block.put<std::uint32_t>(0);  // the sample
    } else {
        // The grain's parameters, in order.
        for (const std::int16_t p : g.params) {
            block.put(p);
        }
    }

    block.resize(at + 0x28);
}

// Returns the bank file around `block`: the file header, the block, then `sample`.
std::vector<std::uint8_t> wrap_bank(
    const ByteWriter& block, const std::vector<std::uint8_t>& sample
) {
    ByteWriter file;
    const auto size = static_cast<std::uint32_t>(block.size());

    // The file header: its fields, then the block's size and where the sample starts.
    for (const std::uint32_t w : {3u, 2u, 0x18u, size, 0x18u + size, 16u}) {
        file.put(w);
    }

    file.put_bytes(block.bytes());
    file.put_bytes(sample);

    return file.bytes();
}

// A bank file: one looping sample (a single ADPCM frame of loud samples)
// and the sounds given; every tone plays it with a fast attack and release.
std::vector<std::uint8_t> make_bank(const std::vector<SoundSpec>& sounds) {
    std::vector<std::uint8_t> sample(16, 0x77);

    sample[0] = 0x00;  // shift 0, filter 0
    sample[1] = 0x07;  // loop start, loop end, repeat

    std::size_t grain_total = 0;

    // The block header counts the grains of every sound.
    for (const SoundSpec& s : sounds) {
        grain_total += s.grains.size();
    }

    const std::uint32_t first_sound = 0x3c;
    const auto first_grain = static_cast<std::uint32_t>(first_sound + 12 * sounds.size());
    ByteWriter block;

    block.put_bytes(std::vector<std::uint8_t>{'S', 'B', 'l', 'k'});
    block.put<std::uint32_t>(1);
    block.put_at<std::int16_t>(0x16, static_cast<std::int16_t>(sounds.size()));
    block.put_at<std::int16_t>(0x18, static_cast<std::int16_t>(grain_total));
    block.put_at<std::int16_t>(0x1a, 1);
    block.put_at<std::uint32_t>(0x1c, first_sound);
    block.put_at<std::uint32_t>(0x20, first_grain);
    block.resize(first_sound);
    std::uint32_t grain_offset = 0;

    // One 12-byte header per sound, each pointing at its first grain.
    for (const SoundSpec& s : sounds) {
        block.put(s.volume);
        block.put(s.group);
        block.put<std::int16_t>(0);  // pan
        block.put(static_cast<std::uint8_t>(s.grains.size()));
        block.put(s.limit);
        block.put(s.flags);
        block.put(grain_offset);
        grain_offset += static_cast<std::uint32_t>(0x28 * s.grains.size());
    }

    // Each grain takes 0x28 bytes, tones and the other types alike.
    for (const SoundSpec& s : sounds) {
        // The sound's grains, in script order.
        for (const GrainSpec& g : s.grains) {
            put_grain(block, g);
        }
    }

    return wrap_bank(block, sample);
}

// Returns how many of the mixer's voices are playing.
std::size_t active_voices(SoundPlayer& p) {
    return p.mixer().active_voices();
}

// Renders `ticks` script ticks and returns the loudest sample, in 16-bit steps.
int render_ticks(SoundPlayer& p, int ticks) {
    std::vector<float> out(static_cast<std::size_t>(2 * kFramesPerTick * ticks));

    p.render(out);
    float loudest = 0.0f;

    // The loudest sample of either channel.
    for (const float s : out) {
        loudest = std::max(loudest, std::abs(s));
    }

    return static_cast<int>(std::lround(loudest * 32768.0f));
}

// Checks the volume of each side for a pan, and that group volume follows a square law.
void volume_and_pan() {
    // Ahead: equal on both sides; 90 degrees: all right; 270: all left.
    const auto ahead = make_volume(127, 0, 127, 0, 127, 0);

    CHECK(ahead[0] == ahead[1] && ahead[0] > 20000);
    const auto right = make_volume(127, 0, 127, 90, 127, 0);

    CHECK(right[0] == 0 && right[1] > 32000);
    const auto left = make_volume(127, 0, 127, 0, 127, 270);

    CHECK(left[1] == 0 && left[0] > 32000);
    CHECK((make_volume(127, 0, 0, 0, 127, 0) == std::array<std::int16_t, 2>{0, 0}));
    // Group volume is square law.
    CHECK(group_volume(0x7ffe, kFullVolume) == 0x7ffe);
    CHECK(group_volume(0x7ffe, kFullVolume / 2) < 0x7ffe / 3);
    CHECK(group_volume(0x7ffe, 0) == 0);
    CHECK(group_volume(-0x4000, kFullVolume) < 0);
}

// Checks that a tone sounds while played, stops when told, and that bad handles play nothing.
void tone_on_and_off() {
    SoundPlayer p;
    const auto bytes = make_bank({{127, 0, 0, 0, {{kTone}}}});
    const BankHandle bank = p.load_bank(bytes);
    const SoundHandle s = p.play(bank, 0);

    CHECK(s != 0 && p.playing(s) && active_voices(p) == 1);
    CHECK(render_ticks(p, 4) > 1000);
    // The script is done (one grain) but its voice still plays.
    p.tick();
    CHECK(p.playing(s));
    p.stop(s);
    render_ticks(p, 200);
    CHECK(!p.playing(s) && active_voices(p) == 0);
    CHECK(p.play(bank, 7) == 0);      // no such sound
    CHECK(p.play(bank + 1, 0) == 0);  // no such bank
}

// Checks the register grains that skip a tone, and a grain delayed by ticks.
void registers_and_skips() {
    SoundPlayer p;

    // r0 = 5, then "skip the next grain unless r0 == cmp": the tone plays
    // when cmp is 5 and is skipped when it is 4.
    const auto bank = p.load_bank(make_bank({
        {127,
         0,
         0,
         0,
         {{kSetRegister, 0, {0, 5}}, {kTestRegister, 0, {0, 1, 5}}, {kTone}, {kStop}}},
        {127,
         0,
         0,
         0,
         {{kSetRegister, 0, {0, 5}}, {kTestRegister, 0, {0, 1, 4}}, {kTone}, {kStop}}},
    }));
    p.play(bank, 0);
    CHECK(active_voices(p) == 1);
    p.stop_all();
    p.play(bank, 1);
    CHECK(active_voices(p) == 0);

    // A delayed grain runs on its tick: key off after 10 ticks.
    SoundPlayer q;
    const auto b2 = q.load_bank(make_bank({{127, 0, 0, 0, {{kTone}, {kKeyOff, 10}}}}));
    const SoundHandle s = q.play(b2, 0);

    // Nine ticks: one short of the key off.
    for (int i = 0; i < 9; ++i) {
        q.tick();
    }

    CHECK(q.mixer().voice(0).envelope().phase() != EnvelopePhase::Release);
    q.tick();
    CHECK(q.mixer().voice(0).envelope().phase() == EnvelopePhase::Release);
    render_ticks(q, 200);
    CHECK(!q.playing(s));
}

// Checks that a timed Stop grain ends a looping tone each time the sound is played.
void stop_grain_releases_looping_tones() {
    SoundPlayer p;
    // An explicitly timed Stop ends a looping tone even though the sample has no natural end.
    // Replaying the effect must not leave earlier instances sounding behind it.
    const auto bank = p.load_bank(make_bank({{127, 0, 0, 0, {{kTone}, {kStop, 24}}}}));

    // Each round plays the sound again after the last copy ended.
    for (int play = 0; play < 4; ++play) {
        const auto sound = p.play(bank, 0);

        CHECK(render_ticks(p, 12) > 1000);
        CHECK(p.playing(sound) && active_voices(p) == 1);
        render_ticks(p, 200);
        CHECK(!p.playing(sound));
        CHECK(active_voices(p) == 0);
        CHECK(render_ticks(p, 4) == 0);
    }
}

// Checks that a script that keeps starting looped tones which fade by themselves (Up Your Arsenal's
// arena crowd) does not use up the voices, so that a sound of low priority still plays.
void faded_tones_free_their_voices() {
    SoundPlayer p;
    // A tone every 60 ticks, 0.25 s, each silent within 0.4 s.
    const GrainSpec fading{kTone, 60, {}, 0x4e40, 20};
    const auto bank = p.load_bank(make_bank({
        {127, 0, 0, 1, {{kLoopStart}, fading, {kLoopEnd}}},
        {127, 0, 0, 0, {{kTone, 0, {}, 0x1fc0, 0}}},
    }));
    const SoundHandle crowd = p.play(bank, 0);

    // 60 tones: more than there are voices.
    render_ticks(p, 60 * 60);
    CHECK(p.playing(crowd) && active_voices(p) <= 2);
    const SoundHandle effect = p.play(bank, 1);

    render_ticks(p, 4);
    CHECK(p.playing(effect) && p.unsupported().empty());
}

// Checks the instance limit with the mode where the oldest copy gives way and with neither mode.
void instance_limits() {
    // Limit 1, the oldest gives way.
    SoundPlayer p;

    const auto bank = p.load_bank(make_bank({
        {127, 0, 1, 8 | 0x20, {{kTone}}},
        {127, 0, 1, 8, {{kTone}}},
    }));
    const SoundHandle first = p.play(bank, 0);
    const SoundHandle second = p.play(bank, 0);

    CHECK(first != 0 && second != 0);
    render_ticks(p, 200);
    CHECK(!p.playing(first) && p.playing(second));
    // Limit 1 with neither mode: the new one does not start.
    const SoundHandle a = p.play(bank, 1);

    CHECK(a != 0 && p.play(bank, 1) == 0);
}

// Checks that pausing a group and its master volume mute its voices, and that unloading stops them.
void pausing_and_groups() {
    SoundPlayer p;
    const auto bank = p.load_bank(make_bank({{127, 3, 0, 0, {{kTone}}}}));

    p.play(bank, 0);
    const auto before = p.mixer().voice(0).gain();

    CHECK(before[0] != 0.0f);
    p.pause_groups(1u << 3);
    CHECK((p.mixer().voice(0).gain() == std::array<float, 2>{0.0f, 0.0f}));
    CHECK(p.mixer().voice(0).speed() == 0.0f);
    p.continue_groups(1u << 3);
    CHECK(p.mixer().voice(0).gain() == before && p.mixer().voice(0).speed() != 0.0f);
    p.set_master_volume(3, 0);
    CHECK((p.mixer().voice(0).gain() == std::array<float, 2>{0.0f, 0.0f}));
    p.set_master_volume(3, kFullVolume);
    CHECK(p.mixer().voice(0).gain() == before);
    // Unloading the bank silences its sounds.
    p.unload_bank(bank);
    CHECK(p.sounds_playing() == 0 && active_voices(p) == 0 && !p.bank(bank));
}

// Checks that a pause holds the envelope where it was, in the attack and in the release.
void pausing_keeps_envelopes() {
    SoundPlayer p;
    SoundPlayer reference;
    const auto bytes = make_bank({{127, 3, 0, 0, {{kTone}}}});
    const SoundHandle sound = p.play(p.load_bank(bytes), 0);

    reference.play(reference.load_bank(bytes), 0);

    // Pausing before the first frame must keep the attack at its start, even while the output
    // keeps pulling audio. The first frames after continuing match an uninterrupted voice.
    p.pause_groups(1u << 3);
    CHECK(render_ticks(p, 4) == 0);
    CHECK(p.mixer().voice(0).envelope().level() == 0.0f);
    CHECK(p.mixer().voice(0).envelope().phase() == EnvelopePhase::Attack);
    p.continue_groups(1u << 3);
    std::vector<float> resumed(32);
    std::vector<float> expected(resumed.size());

    p.render(resumed);
    reference.render(expected);
    CHECK(resumed == expected);

    // A paused release must not expire either. After continuing, the same remaining release
    // plays and the voice can then be reclaimed normally.
    p.stop(sound);
    p.pause_groups(1u << 3);
    const float level = p.mixer().voice(0).envelope().level();

    CHECK(render_ticks(p, 4) == 0);
    CHECK(p.playing(sound) && active_voices(p) == 1);
    CHECK(p.mixer().voice(0).envelope().phase() == EnvelopePhase::Release);
    CHECK(p.mixer().voice(0).envelope().level() == level);
    p.continue_groups(1u << 3);
    render_ticks(p, 4);
    CHECK(!p.playing(sound) && active_voices(p) == 0);
}

// Checks that a bank prepared away from the player plays as load_bank() would load it, and that
// add_bank_at() refuses a handle in use.
void prepared_bank_plays_as_loaded() {
    SoundPlayer p;
    SoundPlayer reference;
    const auto bytes = make_bank({{127, 3, 0, 0, {{kTone}}}});
    const BankHandle bank = p.add_bank(SoundPlayer::prepare_bank(bytes));

    CHECK(bank == reference.load_bank(bytes) && p.bank(bank) != nullptr);
    p.play(bank, 0);
    reference.play(bank, 0);
    std::vector<float> played(64);
    std::vector<float> expected(played.size());

    p.render(played);
    reference.render(expected);
    CHECK(played == expected);

    bool refused = false;

    // The handle is taken, so the second bank under it is refused.
    try {
        p.add_bank_at(bank, SoundPlayer::prepare_bank(bytes));
    } catch (const assets::AssetError&) {
        refused = true;
    }

    CHECK(refused);
}

}  // namespace

// Runs each check; the exit code is 1 when any of them failed.
int main() {
    volume_and_pan();
    tone_on_and_off();
    registers_and_skips();
    stop_grain_releases_looping_tones();
    faded_tones_free_their_voices();
    instance_limits();
    pausing_and_groups();
    pausing_keeps_envelopes();
    prepared_bank_plays_as_loaded();

    return openrac::test::result();
}
