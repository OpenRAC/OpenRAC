// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The sound output: one SDL3 audio stream, 48 kHz, stereo, signed 16-bit,
// which is what the console's sound processor mixes to. The replacement of
// the game's sound library (989snd, at its API) mixes into it in one of two
// ways:
//
//   - pull: a callback that SDL's audio thread calls whenever the device
//     needs more, with a buffer to fill (the way the console's mixer runs);
//   - push: queue() from the game's thread, with queued_frames() to keep the
//     queue about one frame deep.
//
// A callback, when given, runs on SDL's audio thread: it must not touch the
// game's state without a lock of its own.
//
// Pulled with frames ahead (open's `ahead_frames`), the callback runs on a mixer thread of the
// output's own instead, which keeps that many frames rendered before the device asks for them (at
// least one request of the device and a chunk); SDL's thread only copies them out. The device's
// request comes every few milliseconds (WASAPI's period is 10 ms) and must be answered in time or
// the device plays a gap: a callback that waits for the game's lock, or for the processor while
// the graphics driver compiles, makes one. The frames ahead are the time such a wait may take;
// they are heard that much later.

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "common/joining_thread.h"
#include "platform/audio_ring.h"

struct SDL_AudioStream;

namespace openrac::platform {

// The game's sound format: 48 kHz stereo, what the console's sound processor mixes to.
inline constexpr int kAudioRate = 48000;
inline constexpr int kAudioChannels = 2;

// One playback device, fed by a callback (pull) or by queue() (push).
//
// Not copyable; open() returns it owned. The game's thread calls its public functions; the
// callback runs on SDL's audio thread or the mixer thread. The stream and the game's settings are
// under m_stream_mutex; the rest that threads share is atomic or under m_mixer_mutex.
class AudioOutput {
public:
    // Fill `samples` (interleaved left, right; samples.size() / 2 frames).
    using Callback = std::function<void(std::span<std::int16_t> samples)>;

    // Opens the default playback device and starts it. Without a callback,
    // the output plays what queue() hands it, and silence when it runs dry. With a callback and
    // `ahead_frames` > 0, the callback runs on a mixer thread that many frames ahead of the device.
    static std::unique_ptr<AudioOutput> open(
        std::string& error, Callback callback = {}, int ahead_frames = 0
    );

    // Waits for a reopen in progress, closes the stream (unless SDL's audio is already shut) and
    // stops the mixer.
    ~AudioOutput();
    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    // Push model: append interleaved stereo samples.
    bool queue(std::span<const std::int16_t> samples);

    // Frames queued and not played yet.
    int queued_frames() const;

    // Pauses the device while `paused`, and resumes it after.
    void pause(bool paused);

    // Output gain, 0 (silent) to 1 (as mixed).
    void set_gain(float gain);

    // Call once a frame from the game's thread. When the callback has not run for kStallMs while
    // playing (the system took the device and never gave it back, as Android does after a call or
    // another app's sound), the stream is opened again on the default device. That is done on a
    // thread of its own and never holds the game up: closing and opening a device can take most
    // of a second. A device that still does not ask is tried again after twice the wait each
    // time, up to kStallMaxMs. Returns false, with `error`, while the device could not be opened.
    bool watch(std::string& error);

    // Opens the device again now, on a thread of its own, as watch() does for a stalled one: for an
    // app back from the background, whose old stream may play silence or at the wrong pace.
    void reopen_soon();

    // How long a playing device may go without asking before watch() opens it again, and the
    // longest that wait grows to for a device that stays silent.
    static constexpr std::uint64_t kStallMs = 1500;
    static constexpr std::uint64_t kStallMaxMs = 30000;

    // Frames the callback has rendered that the device has not taken yet (the mixer's frames
    // ahead, with the chunk it is rendering); 0 without a mixer. Any thread.
    std::size_t unheard_frames() const;

    // How the device was served since the last take (any thread; the game's thread takes it once a
    // frame, for the log and the performance capture).
    struct Health {
        std::uint32_t requests = 0;      // The device's requests for sound.
        std::uint32_t reopens = 0;       // Times watch() opened a silent device again.
        std::uint32_t short_frames = 0;  // Frames of silence it got because the mixer was behind.
        double worst_gap_ms = 0.0;       // The longest time between two requests.
        double worst_render_ms = 0.0;    // The longest run of the callback.
    };

    // Returns the health since the last call, and starts the counts afresh. Any thread.
    Health take_health();

    // The mixer's rendering: a chunk at a time, so the frames ahead are refilled soon after each
    // request. 240 frames are 5 ms.
    static constexpr int kChunkFrames = 240;

private:
    AudioOutput() = default;

    // Opens the device and, for a callback with frames ahead, starts the mixer. False with
    // `error` when the device cannot be opened.
    bool start(std::string& error);
    // Opens a stream on the default device, still paused; nullptr with `error` when it cannot.
    SDL_AudioStream* open_stream(std::string& error);
    // Makes `stream` the output's, with the game's gain and pause.
    void install(SDL_AudioStream* stream, std::string error);
    // watch()'s thread: closes the stream and opens the device again.
    void reopen();
    // Starts the mixer for a device that asks for `device_frames` at a time.
    void start_mixer(int device_frames);
    // Stops the mixer thread and waits for it; nothing without one.
    void stop_mixer();
    // The mixer thread: renders a chunk whenever one fits in the frames ahead, until stopped.
    void mix();
    // Keeps at least `frames` (one request of the device) and a chunk ready, up to the ring's room.
    void fit_request(std::size_t frames);
    // Fills `out` from the frames ahead; silence where there are none.
    void take_ahead(std::span<std::int16_t> out);

    // SDL's callback for a pulled stream, on SDL's audio thread: counts the request and fills
    // `additional` bytes, from the frames ahead or from the callback.
    static void feed(void* self, SDL_AudioStream* stream, int additional, int total);

    // The stream, what the game set on it and why it could not be opened, under m_stream_mutex:
    // the game's thread uses them, and reopen() changes the stream.
    mutable std::mutex m_stream_mutex;
    SDL_AudioStream* m_stream = nullptr;
    float m_gain = 1.0f;
    bool m_paused = false;
    std::string m_open_error;

    // The game's callback; empty for the push model.
    Callback m_callback;
    // The buffer feed() fills; SDL's audio thread only.
    std::vector<std::int16_t> m_scratch;
    // SDL_GetTicks() of the callback's last run (written on the audio thread), of the stream's
    // start, and of the last watch() (a longer gap means the game itself stood still).
    std::atomic<std::uint64_t> m_fed_ms{0};
    std::atomic<std::uint64_t> m_started_ms{0};
    std::uint64_t m_watched_ms = 0;
    // How long the device may stay silent before watch() opens it again, and whether that is
    // being done now.
    std::uint64_t m_stall_ms = kStallMs;
    std::atomic<bool> m_reopening{false};
    // Reopens since the last take_health(). Atomic.
    std::atomic<std::uint32_t> m_reopens{0};

    // The frames ahead, and the count of frames whose render has begun: a chunk counts from before
    // its render, so that unheard_frames() never misses the frames the callback is rendering.
    int m_ahead = 0;                           // Asked for.
    std::atomic<int> m_target{0};              // Kept ready; grows with the device's requests.
    int m_device_rate = kAudioRate;            // The first device's rate, for its request size.
    std::unique_ptr<AudioRing> m_ring;         // The frames ahead; null without a mixer.
    std::atomic<std::uint64_t> m_reserved{0};  // Frames whose render has begun.
    std::mutex m_mixer_mutex;                  // Guards m_mixer_stop and the mixer's wait.
    std::condition_variable m_mixer_wake;      // Wakes the mixer when room is freed or it stops.
    bool m_mixer_stop = false;                 // True once the mixer is to end.
    JoiningThread m_mixer;                     // The mixer thread.

    // Health, in nanoseconds; the worsts are kept by compare and swap.
    std::atomic<std::uint32_t> m_requests{0};
    std::atomic<std::uint32_t> m_short_frames{0};
    std::atomic<std::uint64_t> m_worst_gap_ns{0};
    std::atomic<std::uint64_t> m_worst_render_ns{0};
    // SDL_GetTicksNS() of the device's last request; 0 for none since the start or a pause.
    std::atomic<std::uint64_t> m_last_request_ns{0};

    // reopen()'s thread. Last, so it has ended before the rest goes.
    JoiningThread m_reopener;
};

}  // namespace openrac::platform
