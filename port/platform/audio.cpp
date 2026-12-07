// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The sound output that audio.h declares: the SDL stream, the mixer thread and its frames ahead,
// the watch that opens a silent device again, and the health counts.

#include "platform/audio.h"

#include <algorithm>
#include <format>
#include <utility>

#include <SDL3/SDL.h>

namespace openrac::platform {
namespace {

// The bytes of one frame: a 16-bit sample for each channel.
constexpr int kFrameBytes = kAudioChannels * static_cast<int>(sizeof(std::int16_t));
// The most frames the mixer keeps ready (100 ms at 48 kHz): room for a device that asks for more
// at a time after it was opened again (Android after the app comes back can).
constexpr int kMostAhead = 4800;

// Keeps the larger of `slot` and `value`.
void keep_worst(std::atomic<std::uint64_t>& slot, std::uint64_t value) {
    std::uint64_t seen = slot.load(std::memory_order_relaxed);

    // compare_exchange_weak reloads `seen` when it fails; the loop ends once `slot` holds the
    // larger.
    while (value > seen && !slot.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
    }
}

// Returns `ns` in milliseconds, for the health's report.
double milliseconds(std::uint64_t ns) {
    return static_cast<double>(ns) / 1e6;
}

}  // namespace

std::unique_ptr<AudioOutput> AudioOutput::open(
    std::string& error, Callback callback, int ahead_frames
) {
    std::unique_ptr<AudioOutput> out(new AudioOutput());

    out->m_callback = std::move(callback);
    out->m_ahead = out->m_callback ? std::max(ahead_frames, 0) : 0;

    // The device could not be opened; `error` says why.
    if (!out->start(error)) {
        return nullptr;
    }

    return out;
}

void AudioOutput::start_mixer(int device_frames) {
    // The frames kept ready: those asked for, but never fewer than one request of the device (in
    // the game's 48 kHz, which SDL converts from) and a chunk, in whole chunks, as the mixer
    // renders nothing smaller. A device that waits for the mixer longer than they last gets
    // silence.
    const int request = static_cast<int>(
        static_cast<std::int64_t>(device_frames) * kAudioRate / std::max(m_device_rate, 1)
    );
    const int wanted = std::max(m_ahead, request + kChunkFrames);
    const int target = (wanted + kChunkFrames - 1) / kChunkFrames * kChunkFrames;

    m_target = target;
    // A chunk of room more, for a request that comes out a frame or two bigger after conversion;
    // and room for the target to grow to kMostAhead (fit_request).
    m_ring = std::make_unique<AudioRing>(std::max(target, kMostAhead) + kChunkFrames);
    m_mixer = JoiningThread([this] { mix(); });
    // The device's first request finds the frames ahead ready, rather than a gap. A mixer that
    // has not filled them in a tenth of a second (a machine still busy starting the game) leaves
    // the first requests short, which the health counts.
    const std::uint64_t until = SDL_GetTicks() + 100;

    // Polled in 1 ms steps: the mixer has no signal for "ready".
    while (m_ring->ready() < static_cast<std::size_t>(m_target) && SDL_GetTicks() < until) {
        SDL_Delay(1);
    }
}

void AudioOutput::stop_mixer() {
    // Without frames ahead there is no mixer to stop.
    if (!m_ring) {
        return;
    }

    {
        const std::lock_guard lock(m_mixer_mutex);
        m_mixer_stop = true;
    }
    m_mixer_wake.notify_one();
    m_mixer.join();
}

void AudioOutput::mix() {
    // As SDL's own audio thread: before the game's threads and the graphics driver's, which are
    // the ones it would otherwise wait for.
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_TIME_CRITICAL);
    std::vector<std::int16_t> chunk(static_cast<std::size_t>(kChunkFrames * kAudioChannels));

    // The mixer runs until stop_mixer() sets m_mixer_stop; it renders a chunk each time there is
    // room.
    for (;;) {
        {
            std::unique_lock lock(m_mixer_mutex);
            // Until a whole chunk fits in the frames ahead, or the output closes.
            m_mixer_wake.wait(lock, [&] {
                return m_mixer_stop
                       || m_ring->ready() + kChunkFrames <= static_cast<std::size_t>(m_target);
            });

            // The output is closing: no more chunks.
            if (m_mixer_stop) {
                return;
            }
        }
        m_reserved.fetch_add(kChunkFrames, std::memory_order_relaxed);
        std::fill(chunk.begin(), chunk.end(), std::int16_t{0});
        const std::uint64_t began = SDL_GetTicksNS();

        m_callback(chunk);
        keep_worst(m_worst_render_ns, SDL_GetTicksNS() - began);
        m_ring->write(chunk);
    }
}

void AudioOutput::fit_request(std::size_t frames) {
    const int wanted = static_cast<int>(std::min<std::size_t>(frames, kMostAhead)) + kChunkFrames;

    const int target = std::min(
        (wanted + kChunkFrames - 1) / kChunkFrames * kChunkFrames,
        static_cast<int>(m_ring->capacity()) - kChunkFrames
    );

    // The target only grows: a smaller request keeps the room a bigger one asked for.
    if (target > m_target.load(std::memory_order_relaxed)) {
        m_target.store(target, std::memory_order_relaxed);
    }
}

void AudioOutput::take_ahead(std::span<std::int16_t> out) {
    const std::size_t frames = out.size() / kAudioChannels;

    // A device that asks for more than is kept ready (one opened again, or moved to another
    // output by the system) would get part silence on every request: keep more ready.
    fit_request(frames);

    // The mixer was behind: silence for the rest, and the frames it renders next follow it.
    if (const std::size_t had = m_ring->read(out); had < frames) {
        m_short_frames
            .fetch_add(static_cast<std::uint32_t>(frames - had), std::memory_order_relaxed);
    }

    // Taken under the mutex, so the mixer is either before its test (and sees the room) or
    // waiting (and is woken); it holds the mutex only for that test.
    {
        const std::lock_guard lock(m_mixer_mutex);
    }
    m_mixer_wake.notify_one();
}

std::size_t AudioOutput::unheard_frames() const {
    // Without a mixer nothing is rendered ahead.
    if (!m_ring) {
        return 0;
    }

    return static_cast<std::size_t>(
        m_reserved.load(std::memory_order_relaxed) - m_ring->read_count()
    );
}

AudioOutput::Health AudioOutput::take_health() {
    Health h;

    h.requests = m_requests.exchange(0, std::memory_order_relaxed);
    h.reopens = m_reopens.exchange(0, std::memory_order_relaxed);
    h.short_frames = m_short_frames.exchange(0, std::memory_order_relaxed);
    h.worst_gap_ms = milliseconds(m_worst_gap_ns.exchange(0, std::memory_order_relaxed));
    h.worst_render_ms = milliseconds(m_worst_render_ns.exchange(0, std::memory_order_relaxed));

    return h;
}

SDL_AudioStream* AudioOutput::open_stream(std::string& error) {
    const SDL_AudioSpec spec{SDL_AUDIO_S16, kAudioChannels, kAudioRate};

    // SDL converts to whatever the device really runs at; the game always
    // sees 48 kHz stereo.
    // NOLINTNEXTLINE(misc-const-correctness): returned non-const; the caller changes the stream
    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
        &spec,
        m_callback ? &AudioOutput::feed : nullptr,
        m_callback ? this : nullptr
    );

    // The caller passes the reason on; no stream is installed.
    if (stream == nullptr) {
        error = std::format("could not open the audio device: {}", SDL_GetError());
    }

    return stream;
}

void AudioOutput::install(SDL_AudioStream* stream, std::string error) {
    const std::lock_guard lock(m_stream_mutex);

    m_stream = stream;
    m_open_error = std::move(error);

    // A failed open leaves the output silent until the next one; there is nothing to set up.
    if (stream == nullptr) {
        return;
    }

    SDL_SetAudioStreamGain(stream, m_gain);

    // Opened paused; start it unless the game paused it.
    if (!m_paused) {
        SDL_ResumeAudioStreamDevice(stream);
    }
}

bool AudioOutput::start(std::string& error) {
    m_started_ms.store(SDL_GetTicks(), std::memory_order_relaxed);
    m_last_request_ns.store(0, std::memory_order_relaxed);
    SDL_AudioStream* stream = open_stream(error);

    // No device: the output is not made.
    if (stream == nullptr) {
        return false;
    }

    // The mixer starts with the first device, sized for its requests; a device opened again later
    // keeps it, and the frames ahead play on it.
    if (m_ahead > 0 && !m_ring) {
        SDL_AudioSpec device{};
        int device_frames = 0;

        // When SDL cannot tell the device's format, SDL's default size at 48 kHz is taken.
        if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream), &device, &device_frames)
            || device_frames <= 0) {
            device_frames = 1024;  // SDL's own default at 48 kHz
            device.freq = kAudioRate;
        }

        m_device_rate = device.freq;
        start_mixer(device_frames);
    }

    install(stream, {});

    return true;
}

void AudioOutput::reopen() {
    SDL_AudioStream* old = nullptr;

    {
        const std::lock_guard lock(m_stream_mutex);
        old = std::exchange(m_stream, nullptr);
    }

    // reopen() may run after a failed open, with no stream to close.
    if (old != nullptr) {
        SDL_DestroyAudioStream(old);
    }

    m_last_request_ns.store(0, std::memory_order_relaxed);
    std::string error;
    SDL_AudioStream* stream = open_stream(error);

    install(stream, std::move(error));
    // Counted from here: the device has the whole wait to ask for sound.
    m_started_ms.store(SDL_GetTicks(), std::memory_order_relaxed);
    m_reopens.fetch_add(1, std::memory_order_relaxed);
    m_reopening.store(false, std::memory_order_release);
}

void AudioOutput::reopen_soon() {
    // One reopen runs at a time.
    if (m_reopening.exchange(true, std::memory_order_acq_rel)) {
        return;  // being opened again already
    }

    m_reopener = JoiningThread([this] { reopen(); });
}

bool AudioOutput::watch(std::string& error) {
    const std::uint64_t now = SDL_GetTicks();
    const bool steady = m_watched_ms != 0 && now - m_watched_ms < kStallMs;

    m_watched_ms = now;

    // Being opened again: there is nothing to judge until that is done.
    if (m_reopening.load(std::memory_order_acquire)) {
        return true;
    }

    // A watch more than kStallMs after the last one means the game stood still between them.
    if (!steady) {
        // The game stood still (in the background, or loading): the device may well have too.
        // Count from now.
        m_started_ms.store(now, std::memory_order_relaxed);
        return true;
    }

    bool open = false;

    {
        const std::lock_guard lock(m_stream_mutex);

        // The push model and a paused stream get no requests to watch for.
        if (!m_callback || m_paused) {
            return true;
        }

        open = m_stream != nullptr;

        // A device that is not open reports why while it stays shut.
        if (!open) {
            error = m_open_error;
        }
    }
    const std::uint64_t fed = m_fed_ms.load(std::memory_order_relaxed);
    const std::uint64_t started = m_started_ms.load(std::memory_order_relaxed);

    // A device that asks well after it was opened plays: the next silence waits kStallMs again.
    // (One that will not play still asks once or twice as it opens.)
    if (fed >= started + kStallMs / 2) {
        m_stall_ms = kStallMs;
    }

    // Asked for sound within the wait: the device plays.
    if (now - std::max(fed, started) < m_stall_ms) {
        return open;
    }

    m_stall_ms = std::min(m_stall_ms * 2, kStallMaxMs);
    m_reopening.store(true, std::memory_order_release);
    // The last reopen() has ended (m_reopening was false): taking its thread's place does not wait.
    m_reopener = JoiningThread([this] { reopen(); });

    return open;
}

AudioOutput::~AudioOutput() {
    m_reopener.join();  // the stream is this thread's alone from here

    // After SDL_Quit (or SDL_QuitSubSystem) the stream is already gone with the audio
    // subsystem: destroying it again touches SDL's freed state and faults. That is what an exit
    // handler or static owner outliving the Platform sees, so leave the stream alone then.
    if (m_stream != nullptr && (SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) != 0) {
        SDL_DestroyAudioStream(m_stream);
    }

    // After the stream: SDL's thread no longer reads the frames ahead.
    stop_mixer();
}

void AudioOutput::feed(void* self, SDL_AudioStream* stream, int additional, int /*total*/) {
    auto* out = static_cast<AudioOutput*>(self);

    out->m_fed_ms.store(SDL_GetTicks(), std::memory_order_relaxed);
    const std::uint64_t now = SDL_GetTicksNS();

    out->m_requests.fetch_add(1, std::memory_order_relaxed);

    // The first request after a start or a pause has no gap to measure.
    if (const std::uint64_t last = out->m_last_request_ns.exchange(now, std::memory_order_relaxed);
        last != 0) {
        keep_worst(out->m_worst_gap_ns, now - last);
    }

    // A request for no bytes has nothing to fill.
    if (additional <= 0) {
        return;
    }

    const int frames = (additional + kFrameBytes - 1) / kFrameBytes;

    out->m_scratch
        .assign(static_cast<std::size_t>(frames) * static_cast<std::size_t>(kAudioChannels), 0);

    // With frames ahead SDL's thread only copies them; without, the callback renders here.
    if (out->m_ring) {
        out->take_ahead(out->m_scratch);
    } else {
        out->m_callback(out->m_scratch);
        keep_worst(out->m_worst_render_ns, SDL_GetTicksNS() - now);
    }

    SDL_PutAudioStreamData(stream, out->m_scratch.data(), frames * kFrameBytes);
}

bool AudioOutput::queue(std::span<const std::int16_t> samples) {
    const std::lock_guard lock(m_stream_mutex);

    // Nothing to add, or no device to add it to; that is not a failure.
    if (samples.empty() || m_stream == nullptr) {
        return true;
    }

    return SDL_PutAudioStreamData(m_stream, samples.data(), static_cast<int>(samples.size_bytes()));
}

int AudioOutput::queued_frames() const {
    const std::lock_guard lock(m_stream_mutex);

    // No device: nothing is queued.
    if (m_stream == nullptr) {
        return 0;
    }

    const int bytes = SDL_GetAudioStreamQueued(m_stream);

    return bytes > 0 ? bytes / kFrameBytes : 0;
}

void AudioOutput::pause(bool paused) {
    const std::lock_guard lock(m_stream_mutex);

    m_paused = paused;
    // A pause is not a late request.
    m_last_request_ns.store(0, std::memory_order_relaxed);

    // No device yet: the pause is applied when one is installed.
    if (m_stream == nullptr) {
        return;
    }

    // The device stops and starts with the game's pause.
    if (paused) {
        SDL_PauseAudioStreamDevice(m_stream);
    } else {
        SDL_ResumeAudioStreamDevice(m_stream);
    }
}

void AudioOutput::set_gain(float gain) {
    const std::lock_guard lock(m_stream_mutex);

    m_gain = gain;

    // No device yet: the gain is applied when one is installed.
    if (m_stream == nullptr) {
        return;
    }

    SDL_SetAudioStreamGain(m_stream, gain);
}

}  // namespace openrac::platform
