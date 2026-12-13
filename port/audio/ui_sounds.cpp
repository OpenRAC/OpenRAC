// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The menu's sounds (ui_sounds.h): rounded "pops", short sines whose pitch falls (or, opening,
// rises) as they die, with a little filtered air under the menu's opening and closing. Each layer
// starts softly (a raised cosine, so there is never a click) and falls exponentially. The layers
// are summed on a bus that takes the top off (a one-pole low-pass at 5 kHz) and puts the sound in
// a small room: a feedback delay network of four lines a side, about 0.2 s long, mixed in low.

#include "audio/ui_sounds.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <numbers>
#include <vector>

namespace openrac::audio::ui_sounds {

namespace {

using Clock = std::chrono::steady_clock;

enum class Kind : std::uint8_t {
    Body,
    Air
};

// One layer of a sound.
struct Layer {
    Kind kind;
    float delay_ms;        // after the sound starts
    float from_hz, to_hz;  // the body's pitch, or the centre of the air's band
    float glide_ms;        // from_hz to to_hz over this, easing out
    float attack_ms;
    float decay_ms;  // the time the level takes to fall to 1/e after the attack
    float length_ms;
    float gain;      // 0..1 of full scale
    float q = 1.0f;  // the air's band: higher is narrower
};

struct Shape {
    std::array<Layer, 2> layers;
    int count;
};

// The levels: the loudest near -18 dB.
Shape shape_of(Sound s) {
    // Each sound's layers, in Layer's field order: kind, delay, pitch from and to, glide, attack,
    // decay, length, gain and, for air, q.
    switch (s) {
        case Sound::InfobotOpen:
            return {
                {{{Kind::Body, 30, 700, 1400, 350, 15, 160, 450, 0.10f},
                  {Kind::Air, 0, 600, 1800, 600, 25, 230, 700, 0.045f, 1.6f}}},
                2
            };
        case Sound::InfobotClose:
            return {
                {{{Kind::Body, 30, 1400, 550, 350, 15, 160, 450, 0.09f},
                  {Kind::Air, 0, 1800, 600, 600, 25, 230, 700, 0.045f, 1.6f}}},
                2
            };
        case Sound::Cursor:
            return {{{{Kind::Body, 0, 1400, 800, 14, 1, 9, 45, 0.07f}}}, 1};
        case Sound::Confirm:
            return {
                {{{Kind::Body, 0, 900, 420, 25, 1, 22, 120, 0.13f},
                  {Kind::Body, 0, 1800, 840, 25, 1, 10, 60, 0.02f}}},
                2
            };
        case Sound::Back:
            return {{{{Kind::Body, 0, 600, 330, 30, 1, 20, 110, 0.11f}}}, 1};
        case Sound::Denied:
            return {
                {{{Kind::Body, 0, 420, 300, 20, 1, 12, 70, 0.11f},
                  {Kind::Body, 80, 420, 300, 20, 1, 12, 70, 0.09f}}},
                2
            };
        case Sound::Open:
            return {
                {{{Kind::Body, 0, 500, 1100, 90, 6, 45, 220, 0.09f},
                  {Kind::Air, 60, 800, 2000, 120, 60, 50, 220, 0.04f, 1.6f}}},
                2
            };
        case Sound::Close:
            return {
                {{{Kind::Body, 0, 1100, 480, 90, 4, 45, 220, 0.08f},
                  {Kind::Air, 0, 2000, 700, 120, 30, 50, 200, 0.035f, 1.6f}}},
                2
            };
        case Sound::Page:
            return {{{{Kind::Body, 0, 700, 1150, 40, 2, 18, 90, 0.08f}}}, 1};
    }

    return {{}, 0};
}

// A layer sounding.
struct Voice {
    Layer layer{};
    int sound = -1;                 // which Sound it is part of; -1 free
    std::uint32_t age = 0;          // the order the voices started in
    int at = 0;                     // samples since the sound started
    double phase = 0.0;             // the body's
    float low = 0.0f, band = 0.0f;  // the air's filter
    std::uint32_t noise = 0x9E3779B9u;
    float fade = 1.0f;  // 1, falling once released
    bool released = false;
};

constexpr std::size_t kVoices = 16;
// A cursor sound at most this often; the arrows' repeats in between make none.
constexpr auto kCursorGap = std::chrono::milliseconds(55);
// No layer starts faster: a sharper start is heard as a click.
constexpr float kMinAttackMs = 0.5f;
// A released voice is gone after this.
constexpr float kReleaseMs = 12.0f;
// The bus: its low-pass, and how much of the room is heard.
constexpr float kLowPassHz = 5000.0f;
constexpr float kWet = 0.14f;
// The room: four lines a side (samples, primes, 7 to 17 ms), their echoes falling 60 dB in 0.2 s.
constexpr std::array<std::array<int, 4>, 2> kLines{{{347, 431, 563, 797}, {373, 467, 599, 829}}};
constexpr float kRoomSeconds = 0.2f;
// Once the voices are over, the room rings on this long before the bus rests.
constexpr int kTailSamples = kRate * 3 / 10;

// One side's room: a feedback delay network (a Householder mix of four lines).
struct Room {
    std::array<std::vector<float>, 4> lines;
    std::array<float, 4> feedback{};
    std::array<int, 4> at{};
    float scale = 1.0f;  // brings the room's impulse response to unit energy

    explicit Room(const std::array<int, 4>& lengths) {
        // Size each line to its length in samples.
        for (std::size_t i = 0; i < 4; ++i) {
            lines[i].assign(static_cast<std::size_t>(lengths[i]), 0.0f);
            // Each line's own loss, so that every echo falls at the same rate in time.
            feedback[i] =
                std::pow(10.0f, -3.0f * static_cast<float>(lengths[i]) / (kRoomSeconds * kRate));
        }

        float energy = 0.0f;

        // Run an impulse through the room for half a second and sum its energy, to scale it to 1.
        for (int n = 0; n < kRate / 2; ++n) {
            const float y = step(n == 0 ? 1.0f : 0.0f);

            energy += y * y;
        }

        scale = 1.0f / std::sqrt(std::max(energy, 1e-9f));
        clear();
    }

    float step(float x) {
        std::array<float, 4> out{};
        float sum = 0.0f;

        // Read each line's oldest sample; their sum is what the room gives out.
        for (std::size_t i = 0; i < 4; ++i) {
            out[i] = lines[i][static_cast<std::size_t>(at[i])];
            sum += out[i];
        }

        // Write each line's new sample and move its head on, wrapping at its end.
        for (std::size_t i = 0; i < 4; ++i) {
            // Householder: each line takes the others' and gives back its own, inverted.
            const float mixed = out[i] - 0.5f * sum;

            lines[i][static_cast<std::size_t>(at[i])] = x + feedback[i] * mixed;
            at[i] = (at[i] + 1) % static_cast<int>(lines[i].size());
        }

        return 0.5f * sum * scale;
    }

    void clear() {
        // Silence every line, so the room no longer rings.
        for (auto& line : lines) {
            std::fill(line.begin(), line.end(), 0.0f);
        }

        at = {};
    }
};

struct State {
    std::mutex lock;
    std::array<Voice, kVoices> voices{};
    std::uint32_t started = 0;
    Clock::time_point cursor_at{};
    bool cursor_played = false;
    std::vector<float> bus;  // a block's dry sum
    std::array<std::vector<float>, 2> infobot_audio;
    std::map<int, std::vector<float>> pickup_audio;
    int pickup_clip = -1;
    std::size_t pickup_at = 0;
    std::vector<float> pickup_bus;
    int infobot_clip = -1;
    std::size_t infobot_at = 0;
    float low_pass = 0.0f;
    Room left{kLines[0]}, right{kLines[1]};
    int quiet = kTailSamples;  // samples since the last voice ended
};

State& state() {
    static State s;

    return s;
}

float ms_to_samples(float ms) {
    return ms * static_cast<float>(kRate) / 1000.0f;
}

// White noise, -1..1.
float white(std::uint32_t& x) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return static_cast<float>(static_cast<std::int32_t>(x)) / 2147483648.0f;
}

// A layer's times in samples, from its delay, length, attack, decay and glide in milliseconds.
struct LayerTimes {
    int delay;
    int length;  // from the sound's start to the layer's end
    float attack;
    float decay;
    float glide;
};

LayerTimes times_of(const Layer& l) {
    const int delay = static_cast<int>(ms_to_samples(l.delay_ms));

    return {
        delay,
        delay + static_cast<int>(ms_to_samples(l.length_ms)),
        std::max(ms_to_samples(kMinAttackMs), ms_to_samples(l.attack_ms)),
        std::max(1.0f, ms_to_samples(l.decay_ms)),
        ms_to_samples(l.glide_ms),
    };
}

// The layer's pitch `n` samples after its delay: from_hz to to_hz over the glide, easing out, by
// ratio as the ear hears it.
float layer_hz(const Layer& l, float n, float glide) {
    const float k = glide > 0.0f ? std::min(n / glide, 1.0f) : 1.0f;
    const float ease = 1.0f - (1.0f - k) * (1.0f - k);

    return l.from_hz * std::pow(l.to_hz / l.from_hz, ease);
}

// The voice's next raw sample at `hz`: a body is a sine, air is noise through a band-pass.
float oscillate(Voice& v, float hz) {
    constexpr double kTau = 2.0 * std::numbers::pi;
    constexpr float kPi = std::numbers::pi_v<float>;

    // A body is a sine at `hz`; air is noise through a band-pass at `hz`.
    if (v.layer.kind == Kind::Body) {
        v.phase += kTau * hz / kRate;

        // Keep the phase within one turn, so it does not lose precision.
        if (v.phase > kTau) {
            v.phase -= kTau;
        }

        return static_cast<float>(std::sin(v.phase));
    }

    // A state-variable band-pass at `hz`, brought back to about a sine's level.
    const float g = 2.0f * std::sin(kPi * std::min(hz, 12000.0f) / kRate);
    const float damp = 1.0f / v.layer.q;
    const float high = white(v.noise) - v.low - damp * v.band;

    v.band += g * high;
    v.low += g * v.band;

    return v.band * damp * 2.5f;
}

// The level `n` samples after the delay: a raised-cosine start, then the fall.
float envelope_at(float n, float attack, float decay) {
    constexpr float kPi = std::numbers::pi_v<float>;

    // The raised cosine until the attack is over, the exponential fall after.
    if (n < attack) {
        return 0.5f - 0.5f * std::cos(kPi * n / attack);
    }

    return std::exp(-(n - attack) / decay);
}

// Adds one voice's samples to `bus`.
void render(Voice& v, std::span<float> bus) {
    const float release_step = 1.0f / ms_to_samples(kReleaseMs);
    const LayerTimes t = times_of(v.layer);
    const float tail_len = ms_to_samples(10.0f);

    // One sample at a time until the block is full or the voice ends and frees itself.
    for (float& out : bus) {
        // The layer has run its length, or its release fade is over: the voice is free again.
        if (v.at >= t.length || v.fade <= 0.0f) {
            v.sound = -1;
            return;
        }

        // The layer's delay has not run out yet, so this sample stays silent.
        if (v.at < t.delay) {
            // A voice let go before its delay ran out never starts.
            if (v.released) {
                v.sound = -1;  // released before it began: it never sounds
                return;
            }

            ++v.at;
            continue;
        }

        const float n = static_cast<float>(v.at - t.delay);
        const float x = oscillate(v, layer_hz(v.layer, n, t.glide));
        const float env = envelope_at(n, t.attack, t.decay);
        // The last 10 ms brought to 0.
        const float tail = std::min(1.0f, static_cast<float>(t.length - v.at) / tail_len);

        // A released voice fades to silence over kReleaseMs.
        if (v.released) {
            v.fade -= release_step;
        }

        out += x * env * tail * std::max(v.fade, 0.0f) * v.layer.gain;
        ++v.at;
    }
}

// `mono` 16-bit samples at `rate`, resampled to kRate by linear interpolation, as -1..1.
std::vector<float> resample(std::span<const std::int16_t> mono, unsigned rate) {
    std::vector<float> clip(std::size_t(double(mono.size()) * kRate / rate));

    // Each output sample from the two input samples around it.
    for (std::size_t i = 0; i < clip.size(); ++i) {
        const double at = double(i) * rate / kRate;
        const auto a = std::min(std::size_t(at), mono.size() - 1);
        const auto b = std::min(a + 1, mono.size() - 1);

        clip[i] = float((mono[a] + (mono[b] - mono[a]) * (at - double(a))) / 32768.0);
    }

    return clip;
}

// Starts the Infobot's recorded clip for its open or close cue; false when no clip is loaded.
bool play_infobot_clip(State& s, Sound sound) {
    const int clip = sound == Sound::InfobotOpen ? 0 : 1;

    // Without a clip the made sound plays instead.
    if (s.infobot_audio[clip].empty()) {
        return false;
    }

    s.infobot_clip = clip;
    s.infobot_at = 0;
    s.quiet = 0;

    return true;
}

// Whether a cursor sound now is a held arrow's repeat, too soon after the last; else notes it.
bool cursor_repeat(State& s, Clock::time_point now) {
    // Too soon after the last cursor sound: this one is dropped.
    if (s.cursor_played && now - s.cursor_at < kCursorGap) {
        return true;
    }

    s.cursor_at = now;
    s.cursor_played = true;

    return false;
}

// A free voice, or else the oldest.
Voice& take_voice(State& s) {
    Voice* slot = &s.voices[0];

    // The first free voice is taken; failing one, the oldest seen so far.
    for (Voice& v : s.voices) {
        // A free voice ends the search.
        if (v.sound < 0) {
            return v;
        }

        // Otherwise keep the oldest voice so far.
        if (v.age < slot->age) {
            slot = &v;
        }
    }

    return *slot;
}

// Copies as much of the receiving clip as fits into the dry bus.
void mix_pickup(State& s, std::size_t frames) {
    const auto& clip = s.pickup_audio[s.pickup_clip];

    // Copy as much of the clip as fits in this block.
    for (std::size_t i = 0; i < frames && s.pickup_at < clip.size(); ++i) {
        s.pickup_bus[i] = clip[s.pickup_at++];
    }

    // The clip is over once its last sample is out.
    if (s.pickup_at >= clip.size()) {
        s.pickup_clip = -1;
    }
}

// Adds as much of the Infobot's clip as fits to the bus.
void mix_infobot(State& s, std::size_t frames) {
    const auto& clip = s.infobot_audio[s.infobot_clip];

    // Add as much of the clip as fits in this block.
    for (std::size_t i = 0; i < frames && s.infobot_at < clip.size(); ++i) {
        s.bus[i] += clip[s.infobot_at++];
    }

    // The clip is over once its last sample is out.
    if (s.infobot_at >= clip.size()) {
        s.infobot_clip = -1;
    }
}

// Low-passes the bus, gives each side its room, and adds that and the dry clip to `interleaved`.
void mix_out(State& s, std::span<float> interleaved, std::size_t frames) {
    const float a = std::exp(-2.0f * std::numbers::pi_v<float> * kLowPassHz / kRate);

    // Frame by frame through the filter and the two rooms.
    for (std::size_t f = 0; f < frames; ++f) {
        s.low_pass = (1.0f - a) * s.bus[f] + a * s.low_pass;
        const float dry = s.low_pass;
        const float sides[2] = {dry + kWet * s.left.step(dry), dry + kWet * s.right.step(dry)};

        // Left then right, each with its own room and the same receiving clip.
        for (std::size_t c = 0; c < 2; ++c) {
            interleaved[f * 2 + c] += sides[c] + s.pickup_bus[f];
        }
    }
}

// Counts the quiet after the last sound; once the room's tail is over, sets the bus at rest.
void count_quiet(State& s, std::size_t frames) {
    const bool still =
        std::any_of(s.voices.begin(), s.voices.end(), [](const Voice& v) { return v.sound >= 0; });

    s.quiet = (still || s.infobot_clip >= 0 || s.pickup_clip >= 0)
                  ? 0
                  : s.quiet + static_cast<int>(frames);

    // The tail is over: the room and the filter start the next sound from silence.
    if (s.quiet >= kTailSamples) {
        s.left.clear();
        s.right.clear();
        s.low_pass = 0.0f;
    }
}

}  // namespace

void set_pickup_audio(int item, std::span<const std::int16_t> mono, unsigned rate) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    // The clip playing is about to be replaced, so it stops first.
    if (s.pickup_clip == item) {
        s.pickup_clip = -1;
        s.pickup_at = 0;
    }

    auto& clip = s.pickup_audio[item];

    clip.clear();

    // No rate or no samples leaves the item's clip empty, which play_pickup_audio() refuses.
    if (!rate || mono.empty()) {
        return;
    }

    clip = resample(mono, rate);
}

bool play_pickup_audio(int item) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    s.pickup_clip = -1;
    s.pickup_at = 0;

    // A negative item only stops the clip that plays.
    if (item < 0) {
        return true;
    }

    const auto clip = s.pickup_audio.find(item);

    // No clip was stored for this item: nothing plays and the caller learns it.
    if (clip == s.pickup_audio.end() || clip->second.empty()) {
        return false;
    }

    s.pickup_clip = item;
    s.quiet = 0;

    return true;
}

void set_infobot_audio(std::span<const std::int16_t> mono, unsigned rate) {
    State& s = state();
    const std::lock_guard guard(s.lock);

    s.infobot_audio = {};
    s.infobot_clip = -1;
    s.infobot_at = 0;

    // No rate or no samples leaves both clips empty, so play() falls back to the made sounds.
    if (!rate || mono.empty()) {
        return;
    }

    s.infobot_audio[0] = resample(mono, rate);
    s.infobot_audio[1].assign(s.infobot_audio[0].rbegin(), s.infobot_audio[0].rend());
}

void play(Sound sound) {
    State& s = state();
    const Shape shape = shape_of(sound);
    const int id = static_cast<int>(sound);
    const Clock::time_point now = Clock::now();
    const std::lock_guard guard(s.lock);

    // The Infobot's cues: the recorded clip, forward to open and reversed to close, in place of the
    // made sound when one is loaded.
    if ((sound == Sound::InfobotOpen || sound == Sound::InfobotClose)
        && play_infobot_clip(s, sound)) {
        return;
    }

    // A held arrow repeats faster than kCursorGap; the repeats in between make no sound.
    if (sound == Sound::Cursor && cursor_repeat(s, now)) {
        return;
    }

    // The same sound again: the one before it fades out under it, so they never stack.
    for (Voice& v : s.voices) {
        // Mark the voices of this sound released.
        if (v.sound == id) {
            v.released = true;
        }
    }

    // One voice for each layer of the sound.
    for (int i = 0; i < shape.count; ++i) {
        Voice& slot = take_voice(s);

        slot = Voice{shape.layers[static_cast<std::size_t>(i)], id, ++s.started};
        slot.noise += s.started * 0x6D2B'79F5u;  // each burst its own grain
    }

    s.quiet = 0;
}

void mix(std::span<float> interleaved) {
    State& s = state();
    const std::lock_guard guard(s.lock);
    const std::size_t frames = interleaved.size() / 2;

    // Nothing has sounded for the room's whole tail: the block is left as it is.
    if (s.quiet >= kTailSamples) {
        return;  // nothing sounding, the room at rest
    }

    s.bus.assign(frames, 0.0f);
    s.pickup_bus.assign(frames, 0.0f);

    // A receiving clip plays dry, off the bus, so the low-pass and the room leave it as recorded.
    if (s.pickup_clip >= 0) {
        mix_pickup(s, frames);
    }

    // The Infobot's clip goes on the bus, so the low-pass and the room shape it like the pops.
    if (s.infobot_clip >= 0) {
        mix_infobot(s, frames);
    }

    // Add each sounding voice to the bus.
    for (Voice& v : s.voices) {
        // A free voice has nothing to add.
        if (v.sound >= 0) {
            render(v, s.bus);
        }
    }

    mix_out(s, interleaved, frames);
    count_quiet(s, frames);
}

void mix(std::span<std::int16_t> interleaved) {
    std::vector<float> mixed(interleaved.size());

    // The 16-bit samples to float, the menu's tones over them, and back, clamped.
    for (std::size_t i = 0; i < interleaved.size(); ++i) {
        mixed[i] = static_cast<float>(interleaved[i]) / 32767.0f;
    }

    mix(std::span<float>(mixed));

    // Back to 16 bits.
    for (std::size_t i = 0; i < interleaved.size(); ++i) {
        interleaved[i] = static_cast<std::int16_t>(
            std::clamp(std::lround(mixed[i] * 32767.0f), -32768L, 32767L)
        );
    }
}

bool sounding() {
    State& s = state();
    const std::lock_guard guard(s.lock);

    return s.quiet < kTailSamples;
}

void reset() {
    State& s = state();
    const std::lock_guard guard(s.lock);

    s.voices = {};
    s.pickup_clip = -1;
    s.pickup_at = 0;
    s.infobot_clip = -1;
    s.infobot_at = 0;
    s.cursor_played = false;
    s.left.clear();
    s.right.clear();
    s.low_pass = 0.0f;
    s.quiet = kTailSamples;
}

}  // namespace openrac::audio::ui_sounds
