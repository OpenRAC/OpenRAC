// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests: they pin the sound player's behaviour as it is before make_volume, play,
// tick, tick_lfos and run_grain are split, so the split can be shown to change nothing. The
// expected values were taken from a run of the code under test (section 24.2), not derived. A pin
// that fails prints the value found. Each scenario plays sounds from a bank made here and folds the
// state of every active voice (gain, speed, envelope phase, reverb) after each 240 Hz tick into a
// hash.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <vector>

#include "audio/sound_player.h"
#include "tests/check.h"

using namespace openrac;
using namespace openrac::audio;
using assets::ByteWriter;
using assets::GrainType;

namespace {

// Returns the grain type's number as the bank stores it.
constexpr std::uint32_t grain(GrainType type) {
    return static_cast<std::uint32_t>(type);
}

// A tone grain's fields that the scenarios change; the rest are those of
// tests/audio/sound_player.cpp.
struct ToneSpec {
    std::int8_t priority = 64;  // The voice's priority.
    std::int8_t volume = 127;   // The tone's volume, 127 full.
    std::int16_t pan = 0;       // The tone's pan, 0 centre.
    std::uint16_t flags = 0;    // The tone's flags.
};

// An LFO grain's fields (assets::LfoSettings).
struct LfoSpec {
    std::uint8_t which = 0;          // The LFO's slot.
    std::uint8_t target = 1;         // What the LFO moves.
    std::uint8_t shape = 1;          // The LFO's wave shape.
    std::uint16_t duty = 1024;       // The wave's duty.
    std::uint16_t depth = 512;       // How far the LFO moves its target.
    std::uint16_t flags = 0;         // The LFO's flags.
    std::uint16_t start = 0;         // The wave's starting phase.
    std::uint32_t step = 0x10'0000;  // The phase step a tick.
};

// A grain: type, delay, and its parameters as four numbers, a tone or an LFO.
struct GrainSpec {
    std::uint32_t type;                    // The grain type's number.
    std::int32_t delay = 0;                // The ticks before the grain runs.
    std::array<std::int16_t, 4> params{};  // The four numbers of a grain that is neither.
    ToneSpec tone{};                       // A tone grain's fields.
    LfoSpec lfo{};                         // An LFO grain's fields.
};

// A sound of the bank: its table fields and its grains.
struct SoundSpec {
    std::uint8_t volume = 127;      // The sound's volume, 127 full.
    std::uint8_t group = 0;         // The volume group it plays in.
    std::int16_t pan = 0;           // The sound's pan, 0 centre.
    std::uint8_t limit = 0;         // How many copies may play at once, 0 for any.
    std::uint16_t flags = 0;        // The sound's flags.
    std::vector<GrainSpec> grains;  // The sound's grains, in order.
};

// Returns a tone grain of fields `t`, run after `delay` ticks.
GrainSpec tone(ToneSpec t = {}, std::int32_t delay = 0) {
    return {grain(GrainType::Tone), delay, {}, t};
}

// Returns a grain of `type` with the four numbers `params`, run after `delay` ticks.
GrainSpec op(GrainType type, std::array<std::int16_t, 4> params = {}, std::int32_t delay = 0) {
    return {grain(type), delay, params};
}

// Returns an LFO grain of fields `l`, run after `delay` ticks.
GrainSpec lfo(LfoSpec l, std::int32_t delay = 0) {
    return {grain(GrainType::LfoSettings), delay, {}, {}, l};
}

// Writes one grain's 32 bytes of parameters.
void put_grain(ByteWriter& block, const GrainSpec& g) {
    // Tones, LFOs and the rest each lay their parameters out in their own way.
    if (g.type == grain(GrainType::Tone) || g.type == grain(GrainType::Tone2)) {
        // A tone: its fields, then the fixed key, bend, envelope and sample.
        block.put(g.tone.priority);
        block.put(g.tone.volume);
        block.put<std::int8_t>(-60);  // a 48 kHz sample at note 60
        block.put<std::int8_t>(0);
        block.put(g.tone.pan);
        block.put<std::int8_t>(0);
        block.put<std::int8_t>(127);
        block.put<std::int8_t>(2);
        block.put<std::int8_t>(2);
        block.put<std::uint16_t>(0x000F);  // fastest attack, full sustain
        block.put<std::uint16_t>(0x1FC0);  // held sustain, fastest linear release
        block.put(g.tone.flags);
        block.put<std::uint32_t>(0);  // the sample
    } else if (g.type == grain(GrainType::LfoSettings)) {
        // An LFO: its settings in the bank's order.
        block.put(g.lfo.which);
        block.put(g.lfo.target);
        block.put<std::uint8_t>(0);
        block.put(g.lfo.shape);
        block.put(g.lfo.duty);
        block.put(g.lfo.depth);
        block.put(g.lfo.flags);
        block.put(g.lfo.start);
        block.put(g.lfo.step);
    } else {
        // The four numbers, in order.
        for (const std::int16_t p : g.params) {
            block.put(p);
        }
    }
}

// Returns the bank file around `block`: the file header, the block, then `sample`.
std::vector<std::uint8_t> wrap_bank(
    const ByteWriter& block, const std::vector<std::uint8_t>& sample
) {
    ByteWriter file;
    const auto size = static_cast<std::uint32_t>(block.size());

    // The file header: the block and the sample chunk.
    for (const std::uint32_t w : {3u, 2u, 0x18u, size, 0x18u + size, 16u}) {
        file.put(w);
    }

    file.put_bytes(block.bytes());
    file.put_bytes(sample);

    return file.bytes();
}

// A bank file: one looping sample (a single ADPCM frame of loud samples) and the sounds given.
std::vector<std::uint8_t> make_bank(const std::vector<SoundSpec>& sounds) {
    std::vector<std::uint8_t> sample(16, 0x77);

    sample[0] = 0x00;  // shift 0, filter 0
    sample[1] = 0x07;  // loop start, loop end, repeat
    std::size_t grain_total = 0;

    // Count the grains of every sound.
    for (const SoundSpec& s : sounds) {
        grain_total += s.grains.size();
    }

    const std::uint32_t first_sound = 0x3C;
    const auto first_grain = static_cast<std::uint32_t>(first_sound + 12 * sounds.size());
    ByteWriter block;

    block.put_bytes(std::vector<std::uint8_t>{'S', 'B', 'l', 'k'});
    block.put<std::uint32_t>(1);
    block.put_at<std::int16_t>(0x16, static_cast<std::int16_t>(sounds.size()));
    block.put_at<std::int16_t>(0x18, static_cast<std::int16_t>(grain_total));
    block.put_at<std::int16_t>(0x1A, 1);
    block.put_at<std::uint32_t>(0x1C, first_sound);
    block.put_at<std::uint32_t>(0x20, first_grain);
    block.resize(first_sound);
    std::uint32_t grain_offset = 0;

    // The sound table.
    for (const SoundSpec& s : sounds) {
        block.put(s.volume);
        block.put(s.group);
        block.put(s.pan);
        block.put(static_cast<std::uint8_t>(s.grains.size()));
        block.put(s.limit);
        block.put(s.flags);
        block.put(grain_offset);
        grain_offset += static_cast<std::uint32_t>(0x28 * s.grains.size());
    }

    // The grains, sound after sound.
    for (const SoundSpec& s : sounds) {
        // Each grain is 0x28 bytes: type, delay and 32 bytes of parameters.
        for (const GrainSpec& g : s.grains) {
            const std::size_t at = block.size();

            block.put(g.type);
            block.put(g.delay);
            put_grain(block, g);
            block.resize(at + 0x28);
        }
    }

    return wrap_bank(block, sample);
}

// A player with one bank loaded.
struct Rig {
    SoundPlayer p;    // The player.
    BankHandle bank;  // The one bank it holds.

    // Loads a bank of `sounds` into a new player.
    explicit Rig(const std::vector<SoundSpec>& sounds) : bank(p.load_bank(make_bank(sounds))) {}

    // Plays sound `sound` of the bank with the request `r`.
    SoundHandle play(std::uint32_t sound, const PlayRequest& r = {}) {
        return p.play(bank, sound, r);
    }
};

// FNV-1a over the eight bytes of a number.
std::uint64_t fold(std::uint64_t h, std::int64_t v) {
    // One byte at a time, low first.
    for (int i = 0; i < 8; ++i) {
        h ^= static_cast<std::uint64_t>(v >> (8 * i)) & 0xFFu;
        h *= 0x100'0000'01B3u;
    }

    return h;
}

// The FNV-1a 64-bit offset basis, where each hash starts.
constexpr std::uint64_t kBasis = 0xCBF2'9CE4'8422'2325u;

// Folds every active voice's index, gain (in 16-bit steps), speed (in 1e-5), phase and reverb.
std::uint64_t fold_voices(SoundPlayer& p, std::uint64_t h) {
    // Every voice of the mixer; the free ones are left out.
    for (std::size_t v = 0; v < kVoiceCount; ++v) {
        const Voice& x = p.mixer().voices()[v];

        // A free voice adds nothing.
        if (!x.active()) {
            continue;
        }

        h = fold(h, static_cast<std::int64_t>(v));
        h = fold(h, std::lround(x.gain()[0] * 32768.0f));
        h = fold(h, std::lround(x.gain()[1] * 32768.0f));
        h = fold(h, std::lround(static_cast<double>(x.speed()) * 1e5));
        h = fold(h, static_cast<std::int64_t>(x.envelope().phase()));
        h = fold(h, x.reverb() ? 1 : 0);
    }

    return h;
}

// Runs `ticks` ticks; after each folds the voices and whether each sound given still plays.
std::uint64_t trace(SoundPlayer& p, int ticks, std::initializer_list<SoundHandle> sounds = {}) {
    std::vector<float> out(static_cast<std::size_t>(2 * kFramesPerTick));
    std::uint64_t h = fold_voices(p, kBasis);

    // One tick of frames at a time.
    for (int t = 0; t < ticks; ++t) {
        p.render(out);
        h = fold_voices(p, h);

        // Whether each sound plays, in the order given.
        for (const SoundHandle s : sounds) {
            h = fold(h, p.playing(s) ? 1 : 0);
        }
    }

    return h;
}

// The ticks until the first voice sounds, at most `limit`.
int ticks_to_voice(SoundPlayer& p, int limit) {
    std::vector<float> out(static_cast<std::size_t>(2 * kFramesPerTick));
    int t = 0;

    // Tick until a voice is active.
    while (p.mixer().active_voices() == 0 && t < limit) {
        p.render(out);
        ++t;
    }

    return t;
}

// Returns how often the player met the unsupported thing `what`, 0 when never.
std::uint32_t unsupported(const SoundPlayer& p, const char* what) {
    const auto it = p.unsupported().find(what);

    return it == p.unsupported().end() ? 0 : it->second;
}

// Checks a pinned value; a mismatch prints the value found.
void pin(const char* name, std::uint64_t got, std::uint64_t want) {
    // Print what was found, so a mismatch can be read.
    if (got != want) {
        std::fprintf(stderr, "pin %s: 0x%016llx\n", name, static_cast<unsigned long long>(got));
    }

    CHECK(got == want);
}

// Pins a list of hashes, one per scenario, named `name` and the scenario's index.
void pin_all(
    const char* name, const std::vector<std::uint64_t>& got, const std::vector<std::uint64_t>& want
) {
    CHECK(got.size() == want.size());

    // One pin per scenario.
    for (std::size_t i = 0; i < got.size() && i < want.size(); ++i) {
        char label[64];

        std::snprintf(label, sizeof label, "%s[%zu]", name, i);
        pin(label, got[i], want[i]);
    }
}

// One sound played in a fresh player, traced for `ticks` ticks.
std::uint64_t run_one(const std::vector<GrainSpec>& grains, int ticks, const PlayRequest& r = {}) {
    Rig rig({{.grains = grains}});
    const SoundHandle s = rig.play(0, r);

    return fold(trace(rig.p, ticks, {s}), s);
}

struct VolumeCase {
    int vol1, pan1, vol2, pan2, vol3, pan3;
    std::int16_t left, right;
};

// make_volume gives the pinned left and right volume for each volume and pan.
void test_make_volume_curve() {
    const VolumeCase cases[] = {
        {127, 0, 127, 0, 127, 0, 23'168, 23'168},
        {127, 90, 127, 0, 127, 0, 0, 32'766},
        {127, 180, 127, 0, 127, 0, 23'168, 23'168},
        {127, 270, 127, 0, 127, 0, 32'766, 0},
        {127, 45, 127, 0, 127, 0, 12'538, 30'270},
        {127, 315, 127, 0, 127, 0, 30'270, 12'538},
        {127, 359, 127, 0, 127, 0, 23'370, 22'964},
        {127, 360, 127, 0, 127, 0, 23'168, 23'168},
        {127, -90, 127, 0, 127, 0, 32'766, 0},
        {127, 200, 127, 200, 127, 0, 13'846, 29'696},
        {127, 0, 127, 89, 127, 0, 284, 32'764},
        {127, 0, 127, 91, 127, 0, 284, 32'764},
        {127, 0, 127, 269, 127, 0, 32'764, 284},
        {127, 0, 127, 271, 127, 0, 32'764, 284},
        {127, 0, 127, 90, 127, 90, 23'168, 23'168},
        {127, 0, 127, 0, 127, 1000, 32'640, 2854},
        {127, 0, 127, 30, 127, -30, 23'168, 23'168},
        {64, 0, 127, 0, 127, 0, 11'675, 11'675},
        {127, 0, 64, 0, 127, 0, 11'675, 11'675},
        {127, 0, 127, 0, 1, 0, 182, 182},
        {127, 0, 0, 90, 127, 0, 0, 0},
        {127, 0, 127, 90, 0, 0, 0, 0},
        // Pinned as found: a negative volume is not refused and gives negative gains (the player
        // clamps its volumes first, so it never passes one).
        {127, 0, -127, 0, 127, 0, -23'168, -23'168},
        {127, 0, -127, 90, 127, 0, 0, -32'766},
    };

    // Each case against its pinned pair.
    for (const VolumeCase& c : cases) {
        const auto got = make_volume(c.vol1, c.pan1, c.vol2, c.pan2, c.vol3, c.pan3);

        // Print what was found, so a mismatch can be read.
        if (got[0] != c.left || got[1] != c.right) {
            std::fprintf(
                stderr,
                "pin make_volume(%d, %d, %d, %d, %d, %d): {%d, %d}\n",
                c.vol1,
                c.pan1,
                c.vol2,
                c.pan2,
                c.vol3,
                c.pan3,
                got[0],
                got[1]
            );
        }

        CHECK(got[0] == c.left && got[1] == c.right);
    }
}

// play refuses unknown banks and sounds and a sound with no grains, and skips handle 0 on wrapping.
void test_play_refusals_and_handles() {
    Rig rig({{.grains = {}}, {.grains = {tone()}}});

    CHECK(rig.play(0) == 0);
    CHECK(rig.play(2) == 0);
    CHECK(rig.p.play(rig.bank + 1, 1) == 0);
    rig.p.set_next_handles(rig.p.next_bank_handle(), 0xFFFF'FFFFu);
    CHECK(rig.play(1) == 0xFFFF'FFFFu);
    CHECK(rig.p.next_sound_handle() == 1);
    CHECK(rig.play(1) == 1);
}

// Each field of a play request gives the pinned voices: volume, pan and its markers, pitch.
void test_play_request_fields() {
    PlayRequest loud;

    loud.volume = 4096;
    PlayRequest half;

    half.volume = 512;
    PlayRequest silent;

    silent.volume = 0;
    PlayRequest right;

    right.pan = 90;
    PlayRequest keep;

    keep.pan = kPanKeep;
    PlayRequest mod;

    mod.pitch_mod = 128;
    PlayRequest bend_up;

    bend_up.pitch_bend = 0x4000;
    PlayRequest bend_down;

    bend_down.pitch_bend = -0x8000;
    std::vector<std::uint64_t> got;

    // Each request on a sound of volume 100 and pan 45.
    for (const PlayRequest& r :
         {PlayRequest{}, loud, half, silent, right, keep, mod, bend_up, bend_down}) {
        Rig rig({{.volume = 100, .pan = 45, .grains = {tone()}}});
        const SoundHandle s = rig.play(0, r);

        got.push_back(trace(rig.p, 2, {s}));
    }

    pin_all(
        "play_request",
        got,
        {0xC487'7E01'B894'2ADCu,
         0xA0FD'943B'6C10'6A66u,
         0x9113'99CB'0A6D'73C9u,
         0x3581'1689'BD09'B0DAu,
         0xD1EE'9DEE'8E5E'D615u,
         0xC487'7E01'B894'2ADCu,
         0x2040'6ABF'1344'626Fu,
         0x2040'6ABF'1344'626Fu,
         0xAC6C'0572'4A05'89CCu}
    );
}

// Grains due at once run inside play; a first delay of n holds the first tone for n ticks.
void test_play_first_delay() {
    std::vector<std::uint64_t> got;

    // A tone first at each delay.
    for (const std::int32_t delay : {0, 1, 3, -2}) {
        Rig rig({{.grains = {tone({}, delay)}}});

        rig.play(0);
        got.push_back(rig.p.mixer().active_voices());
        got.push_back(static_cast<std::uint64_t>(ticks_to_voice(rig.p, 20)));
    }

    pin_all("first_delay", got, {1, 0, 0, 1, 0, 3, 1, 0});
}

// An instance limit of 2 in each mode gives the pinned handles and voices for five plays.
void test_instance_limit_modes() {
    std::vector<std::uint64_t> got;

    // No mode flag, refuse, quietest gives way, oldest gives way, and both.
    for (const std::uint16_t flags :
         std::initializer_list<std::uint16_t>{0x00, 0x08, 0x18, 0x28, 0x38}) {
        Rig rig({{.limit = 2, .flags = flags, .grains = {tone()}}});
        std::vector<SoundHandle> handles;
        std::uint64_t h = kBasis;

        // Plays at these volumes, a tick apart.
        for (const std::int32_t volume : {1024, 512, 2048, 256, 4096}) {
            PlayRequest r;

            r.volume = volume;
            handles.push_back(rig.play(0, r));
            h = fold(fold(h, trace(rig.p, 1)), handles.back());

            // Which of the plays so far still play.
            for (const SoundHandle s : handles) {
                h = fold(h, rig.p.playing(s) ? 1 : 0);
            }
        }

        got.push_back(h);
    }

    pin_all(
        "instance_limit",
        got,
        {0xE055'9B58'25FB'8FEFu,
         0x8BD5'E0DF'AECD'DAF3u,
         0x61A7'8CAD'80F6'AD26u,
         0x76CA'A82A'E7E0'AE83u,
         0xC2CE'6625'5AB2'4889u}
    );
}

// The instance limit counts only plays of its own sound.
void test_instance_limit_is_per_sound() {
    Rig rig(
        {{.limit = 1, .flags = 0x08, .grains = {tone()}},
         {.limit = 1, .flags = 0x08, .grains = {tone()}}}
    );
    CHECK(rig.play(0) != 0);
    CHECK(rig.play(1) != 0);
    CHECK(rig.play(0) == 0);
}

// With every voice taken, a tone takes the lowest-priority oldest voice at or below its own, or is
// dropped.
void test_voice_stealing() {
    Rig rig(
        {{.grains = {tone({.priority = 64})}},
         {.grains = {tone({.priority = 100})}},
         {.grains = {tone({.priority = 10})}},
         {.grains = {tone({.priority = 64, .volume = 50})}}}
    );
    std::vector<SoundHandle> handles;

    // Two waves of 24 plays, a tick apart, fill the 48 voices.
    for (int i = 0; i < 48; ++i) {
        handles.push_back(rig.play(0));

        // A tick after the first wave, so the second wave is younger.
        if (i == 23) {
            trace(rig.p, 1);
        }
    }

    handles.push_back(rig.play(1));
    handles.push_back(rig.play(2));
    handles.push_back(rig.play(3));
    std::uint64_t h = trace(rig.p, 3);

    // Which plays still play.
    for (const SoundHandle s : handles) {
        h = fold(h, rig.p.playing(s) ? 1 : 0);
    }

    pin("voice_stealing", h, 0xF3A3'9B50'F0D4'06FDu);
    pin("voice_stealing_dropped", unsupported(rig.p, "tone dropped: no voice"), 1);
}

// Noise and reverb-only tones play nothing and are counted; a reverb tone and a Tone2 play.
void test_tone_flags() {
    GrainSpec tone2 = tone();

    tone2.type = grain(GrainType::Tone2);
    Rig rig(
        {{.grains = {tone({.flags = assets::kToneNoise})}},
         {.grains = {tone({.flags = assets::kToneReverbOnly})}},
         {.grains = {tone({.flags = assets::kToneToReverb})}},
         {.grains = {tone2}}}
    );
    std::vector<std::uint64_t> got;

    // Each sound alone: its voices after two ticks.
    for (std::uint32_t sound = 0; sound < 4; ++sound) {
        rig.p.stop_all();
        trace(rig.p, 20);
        rig.play(sound);
        got.push_back(trace(rig.p, 2));
    }

    got.push_back(unsupported(rig.p, "noise tone"));
    got.push_back(unsupported(rig.p, "reverb-only tone"));
    pin_all(
        "tone_flags",
        got,
        {0xCBF2'9CE4'8422'2325u,
         0xCBF2'9CE4'8422'2325u,
         0xF118'F6D7'DBE8'C6EBu,
         0xCA85'FABB'6833'AFCEu,
         1,
         1}
    );
}

// A tone's volume and pan read from a sound register, the random one and the global ones.
void test_tone_registers() {
    PlayRequest r;

    r.registers = {90, 64, 0, 0};
    const std::vector<std::vector<GrainSpec>> scripts = {
        {tone({.volume = -1})},
        {tone({.volume = -1, .pan = -2})},
        {tone({.volume = -5})},
        {tone({.pan = -5})},
        {op(GrainType::SetRegister, {-1, 77}), tone({.volume = -6})},
        {op(GrainType::SetRegister, {-40, 55}), tone({.volume = -37})},
        {op(GrainType::SetRegister, {7, 33}), tone({.volume = -4})},
        {op(GrainType::SetRegister, {0, -20}), tone({.volume = -1})},
    };
    std::vector<std::uint64_t> got;

    got.reserve(scripts.size());

    // Each script alone in a fresh player.
    for (const auto& grains : scripts) {
        got.push_back(run_one(grains, 2, r));
    }

    pin_all(
        "tone_registers",
        got,
        {0x40D8'B6A1'2FE4'A97Bu,
         0x81F6'497F'A5E8'B0FDu,
         0x2996'8BF9'ADF9'781Fu,
         0xF6D6'04CD'7D09'2D43u,
         0x8EFE'57D5'3CF8'2CDBu,
         0xF65E'0E6D'2351'38BBu,
         0x47D1'0239'7D87'DA4Bu,
         0x2FD1'0A0D'D5D4'1A3Bu}
    );
}

// A paused sound runs no grains and moves no LFO until its group continues.
void test_paused_sound_waits() {
    Rig rig(
        {{.group = 1, .grains = {lfo({.target = 2, .shape = 4}), tone(), tone({.volume = 60}, 5)}}}
    );
    const SoundHandle s = rig.play(0);
    std::uint64_t h = trace(rig.p, 2, {s});

    rig.p.pause_groups(1u << 1);
    h = fold(h, trace(rig.p, 10, {s}));
    rig.p.continue_groups(1u << 1);
    h = fold(h, trace(rig.p, 10, {s}));
    pin("paused_sound", h, 0x9544'4196'0DFE'4633u);
}

// A finished sound goes once its voices are silent, handed back by take_ended when kept.
void test_finished_sounds() {
    Rig rig({{.grains = {tone(), op(GrainType::Stop, {}, 2)}}});

    rig.p.keep_ended(true);
    const SoundHandle s = rig.play(0);
    int ticks = 0;

    // Tick until the sound is gone.
    while (rig.p.playing(s) && ticks < 100) {
        trace(rig.p, 1);
        ++ticks;
    }

    pin("finished_ticks", static_cast<std::uint64_t>(ticks), 3);
    CHECK(rig.p.take_ended() == std::vector<SoundHandle>{s});
    rig.p.keep_ended(false);
    rig.play(0);
    trace(rig.p, 100);
    CHECK(rig.p.take_ended().empty());
}

// Every LFO shape on every target gives the pinned voices over a cycle.
void test_lfo_shapes_and_targets() {
    std::vector<std::uint64_t> got;

    // Targets volume, pan, pitch modulation and pitch bend.
    for (std::uint8_t target = 1; target <= 4; ++target) {
        // Shapes 1 to 5, and the unknown 0 and 6.
        for (std::uint8_t shape = 0; shape <= 6; ++shape) {
            got.push_back(run_one({lfo({.target = target, .shape = shape}), tone()}, 140));
        }
    }

    pin_all("lfo", got, {0x7C31'8205'86F1'517Bu, 0xD293'8167'947D'618Bu, 0x3BD0'A09A'EC2D'685Bu,
                         0xE540'FDFF'9EE9'8A8Bu, 0xCB21'9F01'EEDC'2C7Bu, 0x26A3'B16E'D06A'87FBu,
                         0x7C31'8205'86F1'517Bu, 0x1917'1B3E'97C7'BA5Bu, 0xE43C'AADB'14E9'9647u,
                         0xC4FC'CAA5'713E'99A3u, 0x4DA5'1110'713A'1627u, 0x5F23'BC18'2A1B'48D3u,
                         0xCF7E'73F3'5AD0'D203u, 0x1917'1B3E'97C7'BA5Bu, 0x1917'1B3E'97C7'BA5Bu,
                         0xB044'4ED4'1CF4'515Fu, 0xF21B'C2D1'C747'075Bu, 0x4B05'5BB4'C1E5'DEAFu,
                         0x9F44'853F'9077'3C4Bu, 0x7305'1FEF'BF71'6FDBu, 0x1917'1B3E'97C7'BA5Bu,
                         0x1917'1B3E'97C7'BA5Bu, 0xDEDA'4D99'8CCB'F8E7u, 0x0BC8'62AF'BBA2'7C73u,
                         0xAD14'175F'DBE7'0BC3u, 0x228B'DBF9'08DA'A727u, 0x6FED'BB0D'EE0D'A54Bu,
                         0x1917'1B3E'97C7'BA5Bu});
}

// The LFO flags, slot, duty, depth and start, an unknown target and an LFO switched off.
void test_lfo_settings() {
    const std::vector<std::vector<GrainSpec>> scripts = {
        {lfo({.target = 2, .shape = 3, .flags = 1}), tone()},
        {lfo({.target = 1, .shape = 1, .flags = 2}), tone()},
        {lfo({.target = 3, .shape = 5, .flags = 3}), tone()},
        {lfo({.which = 5, .target = 2, .shape = 4}),
         lfo({.which = 1, .target = 1, .shape = 2}),
         tone()},
        {lfo({.target = 1, .shape = 2, .duty = 300}), tone()},
        {lfo({.target = 1, .shape = 1, .depth = 0}), tone()},
        {lfo({.target = 4, .shape = 1, .depth = 2048}), tone()},
        {lfo({.target = 2, .shape = 1, .start = 700}), tone()},
        {lfo({.target = 2, .shape = 1, .step = 0x400'0000}), tone()},
        {lfo({.target = 5, .shape = 1}), tone()},
        {lfo({.target = 2, .shape = 4}), tone(), lfo({.target = 0}, 10)},
        {tone(), lfo({.target = 1, .shape = 3}, 4)},
    };
    std::vector<std::uint64_t> got;

    got.reserve(scripts.size());

    // Each script alone in a fresh player.
    for (const auto& grains : scripts) {
        got.push_back(run_one(grains, 140));
    }

    pin_all(
        "lfo_settings",
        got,
        {0xE63F'340C'2E79'6053u,
         0x1D90'DD89'FFF5'F4EBu,
         0x3AC5'A019'CCF8'E553u,
         0x3BD0'A09A'EC2D'685Bu,
         0x96A1'A591'81AF'D5FBu,
         0x1917'1B3E'97C7'BA5Bu,
         0x6A2A'906B'EEE8'1453u,
         0x6397'4D69'1C0D'62CFu,
         0x3C8F'91AD'C60C'5E23u,
         0x1917'1B3E'97C7'BA5Bu,
         0x738E'0623'7395'4E3Fu,
         0x767F'DD86'B405'515Bu}
    );
}

// Loop ends jump back to their start, loop continues forward to their end; unmatched ones do
// nothing.
void test_loop_grains() {
    PlayRequest r;

    r.registers = {0, 0, 0, 0};
    const std::vector<std::vector<GrainSpec>> scripts = {
        {op(GrainType::LoopStart),
         op(GrainType::IncRegister, {0}, 1),
         op(GrainType::TestRegister, {0, 0, 3}),
         op(GrainType::LoopEnd),
         tone({.volume = -1})},
        {op(GrainType::LoopEnd), tone()},
        {op(GrainType::LoopStart),
         op(GrainType::LoopContinue),
         tone({.volume = 100}),
         op(GrainType::LoopEnd),
         tone({.volume = 50})},
        {op(GrainType::LoopContinue), tone({.volume = 70})},
    };
    std::vector<std::uint64_t> got;

    got.reserve(scripts.size());

    // Each script alone in a fresh player.
    for (const auto& grains : scripts) {
        got.push_back(run_one(grains, 8, r));
    }

    pin_all(
        "loop",
        got,
        {0xA1DC'5624'FB14'68E4u,
         0xA5B9'3BB2'CC9B'755Bu,
         0x1053'686D'5D2B'1907u,
         0x1B42'FF55'D2AD'3DCBu}
    );
}

// RandPlay and PlayCycle pick one of their options per play, remembered across plays.
void test_choice_grains() {
    const std::vector<GrainSpec> options =
        {tone({.volume = 20}),
         tone({.volume = 40}),
         tone({.volume = 60}),
         tone({.volume = 127, .pan = 90})};
    std::vector<GrainSpec> rand_play = {op(GrainType::RandPlay, {3, 1})};
    std::vector<GrainSpec> cycle = {op(GrainType::PlayCycle, {3, 1})};
    std::vector<GrainSpec> one_option = {op(GrainType::RandPlay, {0, 1})};

    rand_play.insert(rand_play.end(), options.begin(), options.end());
    cycle.insert(cycle.end(), options.begin(), options.end());
    one_option.insert(one_option.end(), options.begin(), options.end());
    std::vector<std::uint64_t> got;

    // Each choice grain, its sound played seven times a tick apart.
    for (const auto& grains : {rand_play, cycle, one_option}) {
        Rig rig({{.grains = grains}});
        std::uint64_t h = kBasis;

        // Seven plays; the voices show which options ran.
        for (int i = 0; i < 7; ++i) {
            rig.play(0);
            h = fold(h, trace(rig.p, 1));
        }

        got.push_back(h);
    }

    pin_all(
        "choice", got, {0x567B'FB85'4F0F'4F70u, 0xF65B'1234'E758'75B6u, 0xBBF8'BAD2'4AD8'E14Fu}
    );
}

// RandDelay holds the next grain for a random number of ticks.
void test_rand_delay() {
    std::vector<std::uint64_t> got;

    // A few amounts, the zero and negative ones, and one past 16 bits (the amount is 32 bits).
    for (const std::int32_t amount : {20, 1, 0, -5, 0x1'0000}) {
        const auto low = static_cast<std::int16_t>(amount & 0xFFFF);
        const auto high = static_cast<std::int16_t>(amount >> 16);
        Rig rig({{.grains = {op(GrainType::RandDelay, {low, high}), tone({}, 2)}}});

        rig.play(0);
        got.push_back(static_cast<std::uint64_t>(ticks_to_voice(rig.p, 400)));
    }

    pin_all("rand_delay", got, {20, 2, 2, 2, 400});
}

// PitchBend, AddPitchBend and RandPitchBend give the pinned speeds, before and after the tone.
void test_pitch_bend_grains() {
    const std::vector<std::vector<GrainSpec>> scripts = {
        {op(GrainType::PitchBend, {127}), tone()},
        {op(GrainType::PitchBend, {-128}), tone()},
        {op(GrainType::PitchBend, {-64}), tone()},
        {tone(), op(GrainType::PitchBend, {64}, 2)},
        {op(GrainType::PitchBend, {100}), tone(), op(GrainType::AddPitchBend, {100}, 2)},
        {tone(), op(GrainType::AddPitchBend, {-50}, 1), op(GrainType::AddPitchBend, {-50}, 1)},
        {tone(), op(GrainType::RandPitchBend, {50}, 1), op(GrainType::RandPitchBend, {-100}, 1)},
        {op(GrainType::RandPitchBend, {0}), tone()},
    };
    std::vector<std::uint64_t> got;

    got.reserve(scripts.size());

    // Each script alone in a fresh player.
    for (const auto& grains : scripts) {
        got.push_back(run_one(grains, 6));
    }

    pin_all(
        "pitch_bend",
        got,
        {0x761D'992A'798F'87ADu,
         0xB236'BF6B'4A8B'741Bu,
         0xD625'DAC5'CC23'AA3Eu,
         0xA640'8B75'D10E'4A89u,
         0x339A'AC72'0A5B'53F5u,
         0x2DA6'6BFB'202A'9E71u,
         0xCDA2'7630'4041'6159u,
         0x6D96'CD98'A675'AFDBu}
    );
}

// The register grains set, randomise, step, add and copy, clamped to -128..127.
void test_register_grains() {
    PlayRequest r;

    r.registers = {126, -127, 10, 0};
    const std::vector<std::vector<GrainSpec>> scripts = {
        {op(GrainType::IncRegister, {0}), op(GrainType::IncRegister, {0}), tone({.volume = -1})},
        {op(GrainType::DecRegister, {1}),
         op(GrainType::DecRegister, {1}),
         op(GrainType::AddRegister, {200, 1}),
         tone({.volume = -2})},
        {op(GrainType::AddRegister, {-50, 2}), tone({.volume = -3})},
        {op(GrainType::CopyRegister, {0, 3}), tone({.volume = -4})},
        {op(GrainType::SetRegisterRand, {0, 10, 100}), tone({.volume = -1})},
        {op(GrainType::SetRegisterRand, {0, 100, 10}), tone({.volume = -1})},
        {op(GrainType::SetRegisterRand, {-2, 20, 30}), tone({.volume = -7})},
        {op(GrainType::IncRegister, {-3}),
         op(GrainType::CopyRegister, {-3, 2}),
         tone({.volume = -3})},
    };
    std::vector<std::uint64_t> got;

    got.reserve(scripts.size());

    // Each script alone in a fresh player.
    for (const auto& grains : scripts) {
        got.push_back(run_one(grains, 2, r));
    }

    pin_all(
        "registers",
        got,
        {0x59F8'5E9E'CC20'4ADBu,
         0x806E'71C9'07B2'201Bu,
         0x2FD1'0A0D'D5D4'1A3Bu,
         0xBD9A'C5D8'D594'6027u,
         0x280D'D794'0F6C'2B1Bu,
         0x73D1'BAB4'27C5'0BB7u,
         0xF170'D897'578C'C2A7u,
         0x9CB3'8F53'9AF1'5C5Bu}
    );
}

// TestRegister skips the next grain when its comparison holds.
void test_test_register() {
    const std::array<std::array<std::int16_t, 3>, 9> cases = {{
        {5, 0, 5},
        {4, 0, 5},
        {6, 0, 5},
        {5, 1, 5},
        {4, 1, 5},
        {6, 1, 5},
        {5, 2, 5},
        {4, 2, 5},
        {6, 2, 5},
    }};
    std::vector<std::uint64_t> got;

    // The voices left: one when the first tone was skipped, two when not.
    for (const auto& [value, mode, against] : cases) {
        Rig rig(
            {{.grains =
                  {op(GrainType::SetRegister, {0, value}),
                   op(GrainType::TestRegister, {0, mode, against}),
                   tone({.volume = 30}),
                   tone({.volume = 90})}}}
        );
        rig.play(0);
        got.push_back(rig.p.mixer().active_voices());
    }

    pin_all("test_register", got, {1, 2, 1, 2, 1, 1, 1, 1, 2});
}

// GotoMarker jumps to its marker or is ignored; GotoRandomMarker picks one; OnStopMarker ends.
void test_marker_grains() {
    const std::vector<GrainSpec> random_marker = {
        op(GrainType::GotoRandomMarker, {1, 3}),
        op(GrainType::Marker, {1}),
        tone({.volume = 20}),
        op(GrainType::OnStopMarker),
        op(GrainType::Marker, {2}),
        tone({.volume = 40}),
        op(GrainType::OnStopMarker),
        op(GrainType::Marker, {3}),
        tone({.volume = 60}),
        op(GrainType::OnStopMarker),
        tone({.volume = 127, .pan = 90}),
    };
    std::vector<std::uint64_t> got;

    got.push_back(run_one(
        {op(GrainType::GotoMarker, {5}),
         tone({.volume = 30}),
         op(GrainType::Marker, {5}),
         tone({.volume = 90})},
        2
    ));
    got.push_back(run_one(
        {op(GrainType::GotoMarker, {9}),
         tone({.volume = 30}),
         op(GrainType::Marker, {5}),
         tone({.volume = 90})},
        2
    ));
    got.push_back(run_one({op(GrainType::GotoRandomMarker, {7, 7}), tone({.volume = 30})}, 2));
    Rig rig({{.grains = random_marker}});
    std::uint64_t h = kBasis;

    // Six plays; the voices show which markers were picked.
    for (int i = 0; i < 6; ++i) {
        rig.play(0);
        h = fold(h, trace(rig.p, 1));
    }

    got.push_back(h);
    pin_all(
        "markers",
        got,
        {0x40D8'B6A1'2FE4'A97Bu,
         0x2794'3F1B'30FA'7E95u,
         0xCFAD'B38C'1444'3B6Bu,
         0x5ED0'34AE'B5FF'472Bu}
    );
}

// Stop, WaitForAllVoices, KeyOffVoices and KillVoices act on the sound's voices as pinned.
void test_voice_grains() {
    const std::vector<std::vector<GrainSpec>> scripts = {
        {tone(), op(GrainType::Stop, {}, 2), tone({.volume = 50}, 1)},
        {tone(),
         op(GrainType::KeyOffVoices, {}, 3),
         op(GrainType::WaitForAllVoices),
         tone({.volume = 50})},
        {op(GrainType::WaitForAllVoices), tone({.volume = 50})},
        {tone(), op(GrainType::KillVoices, {}, 3), tone({.volume = 50}, 3)},
        {tone(), op(GrainType::KeyOffVoices, {}, 2), tone({.volume = 50}, 2)},
    };
    std::vector<std::uint64_t> got;

    got.reserve(scripts.size());

    // Each script alone in a fresh player.
    for (const auto& grains : scripts) {
        got.push_back(run_one(grains, 30));
    }

    pin_all(
        "voice_grains",
        got,
        {0x6352'89AC'3B0D'B5DAu,
         0xACC3'0770'22D6'5FBAu,
         0x5520'55C9'3373'15C7u,
         0xDABF'19B1'F777'891Au,
         0xD832'59DB'D05E'0FE7u}
    );
}

// The inert grains do nothing; the cross-bank, child, branch and plugin grains are counted.
void test_inert_and_unsupported_grains() {
    Rig rig(
        {{.grains =
              {op(GrainType::Null),
               op(GrainType::ControlNull),
               op(GrainType::LoopStart),
               op(GrainType::Marker, {1}),
               op(GrainType::XrefId),
               op(GrainType::XrefNum),
               op(GrainType::StartChildSound),
               op(GrainType::StopChildSound),
               op(GrainType::Branch),
               op(GrainType::PluginMessage),
               tone()}}}
    );
    const SoundHandle s = rig.play(0);

    pin("inert", trace(rig.p, 2, {s}), 0xB2C4'4254'7FE4'0D7Au);
    pin("unsupported_xref", unsupported(rig.p, "cross-bank reference grain"), 2);
    pin("unsupported_child", unsupported(rig.p, "child sound or branch grain"), 3);
    pin("unsupported_plugin", unsupported(rig.p, "plugin message grain"), 1);
    pin("unsupported_kinds", rig.p.unsupported().size(), 3);
}
}  // namespace

// Runs each scenario and returns the result of its pins.
int main() {
    test_make_volume_curve();
    test_play_refusals_and_handles();
    test_play_request_fields();
    test_play_first_delay();
    test_instance_limit_modes();
    test_instance_limit_is_per_sound();
    test_voice_stealing();
    test_tone_flags();
    test_tone_registers();
    test_paused_sound_waits();
    test_finished_sounds();
    test_lfo_shapes_and_targets();
    test_lfo_settings();
    test_loop_grains();
    test_choice_grains();
    test_rand_delay();
    test_pitch_bend_grains();
    test_register_grains();
    test_test_register();
    test_marker_grains();
    test_voice_grains();
    test_inert_and_unsupported_grains();

    return openrac::test::result();
}
