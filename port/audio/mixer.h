// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The voices the sound player keys its tones onto, mixed natively in float: nothing of the
// console's sound processor is modelled. A tone's sample is decoded once, when its bank is loaded,
// from the bank's ADPCM to float (assets/sound/adpcm.h), with the loop the sample's frame flags
// describe; a voice plays it at a speed (1 = the console's 48 kHz) through a cubic Hermite
// resampler, shaped by an envelope of rates and levels, at a left and right gain, and optionally
// sends it to the reverb. The voices and the reverb are summed in float; the one limiter is the
// output's (limiter.h).
//
// The envelope is the tone's ADSR fields (the four phases a bank describes: attack, decay to a
// sustain level, sustain, release) read once into rates and levels (envelope_shape), so that the
// voice runs a few float operations a sample. The rates are the ones the fields mean on the
// console (psx-spx "SPU ADSR"; PCSX2 and OpenGOAL's game/sound/common/envelope.cpp time them the
// same), so a tone fades in and out as long as it did there: linear phases step a level per
// second, exponential ones fall by a factor per second (and an exponential attack slows to a
// quarter above three quarters of full, as the fields ask).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "audio/reverb.h"

namespace openrac::audio {

// The mix's rate in frames a second: the output's, and the rate a speed of 1 plays a sample at.
inline constexpr int kOutputRate = 48000;

// A tone's sample, decoded: mono, at the console's rate, -1..1. Playing reaches the end and stops,
// or goes back to `loop_start` when it loops.
struct PcmSample {
    std::vector<float> frames;   // The samples, -1..1.
    std::size_t loop_start = 0;  // The frame a loop goes back to.
    bool looped = false;         // True when the sample loops.
};

// A decoded sample, shared by the tones that play it; null for none.
using PcmData = std::shared_ptr<const PcmSample>;

// The sample at byte `offset` of a run of ADPCM (a bank's sample chunk) up to its end frame, with
// its loop; null when there is none there (a misaligned offset, data that ends first).
PcmData decode_sample(std::span<const std::uint8_t> adpcm, std::size_t offset);

// One phase's motion: a linear one moves the level by `rate` (of full scale) a second; an
// exponential fall multiplies it by exp(-rate) a second, and an exponential rise moves like a linear
// one, at a quarter of `rate` above three quarters of full.
struct EnvelopeSegment {
    bool exponential = false;  // True for an exponential motion, false for a linear one.
    float rate = 0.0f;         // The motion's rate, as above.
};

// The envelope a tone's two ADSR fields describe.
struct EnvelopeShape {
    EnvelopeSegment attack;      // from 0 up to full
    EnvelopeSegment decay;       // down to the sustain level
    float sustain_level = 1.0f;  // the level the decay ends at, 0..1
    EnvelopeSegment sustain;     // until the key off: up or down, never past full or 0
    bool sustain_rises = false;  // the sustain moves up rather than down
    EnvelopeSegment release;     // down to silence, which ends the voice
};

// Reads the envelope from a tone's two ADSR fields into rates and levels, once at bank load.
EnvelopeShape envelope_shape(std::uint16_t adsr1, std::uint16_t adsr2);

// Where an envelope is: a phase of the tone, or stopped and silent.
enum class EnvelopePhase : std::uint8_t {
    Attack,
    Decay,
    Sustain,
    Release,
    Stopped,
};

// A voice's envelope: its phase and level, moved one output frame at a time.
class Envelope {
public:
    // Key on: the attack from silence.
    void attack(const EnvelopeShape& shape);
    // Key off: the release from the level now.
    void release();
    // Silent at once.
    void stop();
    // One output frame.
    void run();

    // Returns the phase the envelope is in.
    EnvelopePhase phase() const { return m_phase; }

    // Returns the level now, 0..1.
    float level() const { return m_level; }

private:
    // Starts `phase`: its segment's step or factor a frame, and its direction.
    void enter(EnvelopePhase phase);

    EnvelopeShape m_shape;                           // The shape the last key on gave.
    EnvelopePhase m_phase = EnvelopePhase::Stopped;  // The phase now.
    float m_level = 0.0f;                            // The level now, 0..1.
    float m_step = 0.0f;                             // a linear phase's step a frame (signed)
    float m_factor = 1.0f;                           // an exponential fall's factor a frame
    bool m_slows = false;  // an exponential rise: a quarter of the step above the knee
};

// One of the mixer's voices: a sample played at a speed, through its envelope, at a left and
// right gain, with or without the reverb's send.
class Voice {
public:
    // Starts `sample` from its first frame at `speed`, with the envelope's attack.
    void key_on(PcmData sample, float speed, const EnvelopeShape& shape);

    // Key off: the envelope's release from the level now.
    void key_off() { m_envelope.release(); }

    // Silent at once (a voice taken for another tone, a sound cut).
    void stop() { m_envelope.stop(); }

    // True until the envelope stops.
    bool active() const { return m_envelope.phase() != EnvelopePhase::Stopped; }

    // The sample's frames a frame of output: 1 at the console's rate, at most kMaxSpeed; 0 holds
    // the position and envelope, outputting silence (a paused sound).
    void set_speed(float speed);

    // Returns the speed set_speed() gave.
    float speed() const { return m_speed; }

    // Left and right gain, 0..1.
    void set_gain(std::array<float, 2> gain) { m_gain = gain; }

    // Returns the left and right gain.
    std::array<float, 2> gain() const { return m_gain; }

    // True when the voice feeds the reverb's send.
    bool reverb() const { return m_reverb; }

    // Sends the voice to the reverb, or not.
    void set_reverb(bool reverb) { m_reverb = reverb; }

    // Bumped at every key on, so an owner can tell a reused voice from its own.
    std::uint32_t generation() const { return m_generation; }

    // Returns the voice's envelope.
    const Envelope& envelope() const { return m_envelope; }

    // One frame of output: (left, right).
    std::array<float, 2> run();

    // The fastest a voice plays its sample: four times, as the tones were made for.
    static constexpr float kMaxSpeed = 4.0f;

private:
    // Returns frame `i` of the sample as the voice plays it: frames before the first are silence,
    // frames past the end are the loop's again, or silence.
    float at(std::ptrdiff_t i) const;

    PcmData m_sample;                // The sample playing; shared with the bank.
    Envelope m_envelope;             // The envelope its level follows.
    double m_position = 0.0;         // The position in the sample, in frames.
    float m_speed = 1.0f;            // The sample's frames a frame of output.
    std::array<float, 2> m_gain{};   // Left and right gain, 0..1.
    bool m_reverb = false;           // True when the voice feeds the reverb's send.
    std::uint32_t m_generation = 0;  // The count of key ons.
};

// The voices and the reverb their sends go through, summed in float.
class Mixer {
public:
    // Makes `voices` silent voices.
    explicit Mixer(std::size_t voices);

    // Returns every voice.
    std::span<Voice> voices() { return m_voices; }

    // Returns every voice, read only.
    std::span<const Voice> voices() const { return m_voices; }

    // Returns voice `i`; `i` is below the count the mixer was made with.
    Voice& voice(std::size_t i) { return m_voices[i]; }

    // Returns the reverb the voices' sends go through.
    ReverbEffect& reverb() { return m_reverb; }

    // One stereo frame of the voices and the reverb (-1..1 each at full scale, unlimited).
    std::array<float, 2> mix();

    // Returns how many voices are sounding.
    std::size_t active_voices() const;

private:
    std::vector<Voice> m_voices;  // The voices, a fixed count.
    ReverbEffect m_reverb;        // The reverb the sends go through.
};

}  // namespace openrac::audio
