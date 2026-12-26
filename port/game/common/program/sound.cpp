// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game's sounds on the player's device (program.h): the output opened at the start, watched
// each frame and opened again when it stalls or was missing, closed before the program's globals
// go. With OPENRAC_AUDIO_TICKED there is no device, and each tick renders its own samples.
//
// On a desktop the output mixes 20 ms ahead of the device on a thread of its own
// (OPENRAC_AUDIO_BUFFER_MS, platform/audio.h): Windows' device asks every 10 ms, and a mix that
// waited for the game's lock or for the processor longer than that was a gap in the sound. The
// sound engine is told which frames are not heard yet, so what the game reads back from it is what
// is heard, as before. Each frame the output's health goes to the performance capture, and gaps to
// the log.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/env.h"
#include "common/log.h"
#include "common/stats.h"
#include "openrac/sound_engine.h"
#include "program/program.h"

#ifdef OPENRAC_FRONTEND
#include <SDL3/SDL_timer.h>

#include "audio/limiter.h"
#include "audio/ui_sounds.h"
#ifdef OPENRAC_VOICE
#include "debug/voice.h"
#endif
#include "platform/audio.h"
#include "settings.h"
#endif

namespace openrac::program {

#ifdef OPENRAC_FRONTEND
namespace {

// The output's health over a stretch of play, said in the log once the stretch is over if the
// device got silence: at most one line every kHealthSeconds.
constexpr std::uint64_t kHealthSeconds = 10;

// The output's health added up over one stretch of play.
struct HealthWindow {
    std::uint64_t since_ms = 0;      // When the stretch began, in SDL ticks; 0 before the first.
    std::uint64_t short_frames = 0;  // Frames the device got silence for.
    double worst_gap_ms = 0.0;       // The longest wait between the device's requests.
    double worst_render_ms = 0.0;    // The longest mix.
};

// The program's sound: the output, the dump of what it plays and its health.
struct SoundState {
    // The game's sounds (openrac/sound_engine.h), rendered on the output's thread.
    std::unique_ptr<platform::AudioOutput> output;
    // The frame from which watch_sound next tries to open a device that could not be opened.
    long retry_frame = 0;

    // OPENRAC_AUDIO_DUMP=FILE: the game and UI mix without chat, as a WAV file. The header's sizes
    // are written when the output closes; a run killed before that leaves them 0, with the samples
    // there.
    std::FILE* dump = nullptr;
    // The sample bytes written to the dump so far; written by the output's thread, read at close.
    std::uint64_t dump_bytes = 0;

    // The stretch being added up; only the main thread touches it.
    HealthWindow health;
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): program.h's sound functions, which carry no state; the output's thread reaches the dump through it
SoundState g_sound;

// The canonical 44-byte header of 16-bit PCM at the output's rate, little-endian.
std::array<std::uint8_t, 44> wav_header(std::uint32_t data_bytes) {
    std::array<std::uint8_t, 44> h{};

    // Writes `value` at `at` as `bytes` little-endian bytes.
    const auto put = [&h](std::size_t at, std::uint32_t value, int bytes) {
        // One byte a pass, the lowest first; a byte is 8 bits.
        for (int i = 0; i < bytes; ++i) {
            h[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(value >> (i * 8));
        }
    };
    // Writes a chunk's four-letter name at `at`.
    const auto tag = [&h](std::size_t at, const char* text) {
        std::copy_n(text, 4, h.begin() + static_cast<std::ptrdiff_t>(at));
    };
    const std::uint32_t frame = platform::kAudioChannels * sizeof(std::int16_t);

    // The RIFF header's fields at their offsets: the sizes after the first 8 bytes, the 16-byte fmt
    // chunk (format 1 is PCM, 16 bits a sample), then the data chunk (documented).
    tag(0, "RIFF");
    put(4, data_bytes + 36, 4);
    tag(8, "WAVE");
    tag(12, "fmt ");
    put(16, 16, 4);
    put(20, 1, 2);
    put(22, platform::kAudioChannels, 2);
    put(24, platform::kAudioRate, 4);
    put(28, platform::kAudioRate * frame, 4);
    put(32, frame, 2);
    put(34, 16, 2);
    tag(36, "data");
    put(40, data_bytes, 4);

    return h;
}

// Opens the OPENRAC_AUDIO_DUMP file and writes a header with sizes of 0, once a run.
void open_dump() {
    const std::optional<std::string_view> path = env::value(env::Var::AudioDump);

    // No dump was asked for, or it is already open.
    if (!path || g_sound.dump != nullptr) {
        return;
    }

    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): close_dump closes it, after the output's thread is gone
    g_sound.dump = std::fopen(std::string(*path).c_str(), "wb");

    // A path that cannot be written leaves the run without a dump.
    if (g_sound.dump == nullptr) {
        log::warn("OPENRAC_AUDIO_DUMP: {} cannot be written", *path);
        return;
    }

    const auto header = wav_header(0);

    std::fwrite(header.data(), 1, header.size(), g_sound.dump);
}

// Adds `samples` to the dump when one is open. Called by the output's thread, or each tick.
void write_dump(std::span<const std::int16_t> samples) {
    // Without a dump the samples go only to the device.
    if (g_sound.dump != nullptr) {
        g_sound.dump_bytes +=
            std::fwrite(samples.data(), sizeof(std::int16_t), samples.size(), g_sound.dump)
            * sizeof(std::int16_t);
    }
}

// After the output has closed: no thread is writing.
void close_dump() {
    // There is no dump to finish.
    if (g_sound.dump == nullptr) {
        return;
    }

    const auto header = wav_header(static_cast<std::uint32_t>(g_sound.dump_bytes));

    std::fseek(g_sound.dump, 0, SEEK_SET);
    std::fwrite(header.data(), 1, header.size(), g_sound.dump);
    std::fclose(g_sound.dump);  // NOLINT(cppcoreguidelines-owning-memory): opened by open_dump
    g_sound.dump = nullptr;
}

// The frames mixed ahead of the device: OPENRAC_AUDIO_BUFFER_MS, by default 20 ms on a desktop.
// Android's devices take bigger blocks and have never had gaps, so it mixes on request as before.
int ahead_frames() {
#if defined(__ANDROID__)
    constexpr std::int64_t kDefaultMs = 0;
#else
    constexpr std::int64_t kDefaultMs = 20;
#endif
    // The setting is held between 0 and 200 ms; more would be heard as lag.
    const std::int64_t ms =
        std::clamp<std::int64_t>(env::integer(env::Var::AudioBufferMs, kDefaultMs), 0, 200);

    return static_cast<int>(ms * platform::kAudioRate / 1000);  // 1000 ms a second
}

// Returns the frames `output` (a platform::AudioOutput) has mixed and the device not yet played.
// The sound engine calls it through openrac_sound_set_unheard.
std::size_t unheard(void* output) {
    return static_cast<platform::AudioOutput*>(output)->unheard_frames();
}

// Hands the output's health to the performance capture, and says in the log, once a stretch, how
// much silence the device got. Needs an open output.
void report_health() {
    const platform::AudioOutput::Health h = g_sound.output->take_health();

    // The capture takes this frame's numbers only when one is running.
    if (stats::enabled()) {
        stats::gauge("audio short frames", h.short_frames);
        stats::gauge("audio request gap ms", h.worst_gap_ms);
        stats::gauge("audio mix ms", h.worst_render_ms);
    }

    g_sound.health.short_frames += h.short_frames;
    g_sound.health.worst_gap_ms = std::max(g_sound.health.worst_gap_ms, h.worst_gap_ms);
    g_sound.health.worst_render_ms = std::max(g_sound.health.worst_render_ms, h.worst_render_ms);
    const std::uint64_t now = SDL_GetTicks();

    // The first frame starts the first stretch.
    if (g_sound.health.since_ms == 0) {
        g_sound.health.since_ms = now;
    }

    // The stretch is not over yet; 1000 ms a second.
    if (now - g_sound.health.since_ms < kHealthSeconds * 1000) {
        return;
    }

    // A stretch with no silence says nothing.
    if (g_sound.health.short_frames > 0) {
        log::warn(
            "audio: {:.1f} ms of silence in the last {} s, the mixer fell behind (longest mix "
            "{:.2f} ms, longest wait between the device's requests {:.1f} ms)",
            static_cast<double>(g_sound.health.short_frames) * 1000.0 / platform::kAudioRate,
            kHealthSeconds,
            g_sound.health.worst_render_ms,
            g_sound.health.worst_gap_ms
        );
    }

    g_sound.health = {now, 0, 0.0, 0.0};
}

}  // namespace
#endif

bool audio_ticked() {
    return env::flag(env::Var::AudioTicked);
}

void audio_tick() {
#ifdef OPENRAC_FRONTEND
    // Only a ticked run with a window renders its sound here; a device pulls it otherwise.
    if (!audio_ticked() || !g_window) {
        return;
    }

    // One tick's frames, two samples a frame.
    static std::vector<std::int16_t> samples;
    static std::int64_t tick = 0;

    samples.resize(
        static_cast<std::size_t>(field_rate().samples(tick++, platform::kAudioRate)) * 2
    );
    openrac_sound_render(samples.data(), samples.size() / 2);
    // OPENRAC_AUDIO_DUMP works here too: the tick's samples, as a device would have had them.
    open_dump();
    write_dump(samples);
#endif
}

#ifdef OPENRAC_FRONTEND
void close_sound() {
    // The engine stops asking the output before the output goes.
    openrac_sound_set_unheard(nullptr, nullptr);
    g_sound.output.reset();
    close_dump();
}

void open_sound(bool report) {
    std::string why;
    const int ahead = ahead_frames();

    open_dump();
    g_sound.output = platform::AudioOutput::open(
        why,
        [](std::span<std::int16_t> samples) {
            // The game's sound and the menu's tones in float, the player's volume (settings.h: at
            // 0 the output is silence itself), the one limiter, then the device's 16 bits.
            // The output's thread is the only caller, so the buffers can be kept between calls.
            static std::vector<float> mix;
            static audio::Limiter limiter;
            mix.resize(samples.size());
            openrac_sound_render_float(mix.data(), mix.size() / 2);
            audio::ui_sounds::mix(std::span<float>(mix));

            // The player's volume, before the limiter so that a quieter output is never limited.
            if (const float gain = settings::output_gain(); gain < 1.0f) {
                // The volume scales both channels alike.
                for (float& sample : mix) {
                    sample *= gain;
                }
            }

#ifdef OPENRAC_VOICE
            // Dumps get their own limiter history. Even its gain envelope must not carry
            // microphone or remote voice into a recording.
            if (g_sound.dump) {
                static audio::Limiter dump_limiter;
                static std::vector<float> clean;
                clean = mix;
                dump_limiter.process(clean);
                audio::to_int16(clean, samples);
                write_dump(samples);
            }
            frontend::debug_overlay::mix_voice(mix, settings::output_gain());
#endif
            limiter.process(mix);
            audio::to_int16(mix, samples);
            const audio::Limiter::Taken taken = limiter.take();
            openrac_sound_limited(taken.limited, taken.lowest);
#ifndef OPENRAC_VOICE
            write_dump(samples);
#endif
        },
        ahead
    );

    // No device: the run goes on silent, and watch_sound tries again later.
    if (!g_sound.output) {
        // A retry stays quiet, so the log has one line for a missing device.
        if (report) {
            log::warn("no sound: {}", why);
        }

        return;
    }

    // Mixing ahead means the engine must count what is mixed but not heard yet.
    if (ahead > 0) {
        openrac_sound_set_unheard(&unheard, g_sound.output.get());
        log::verbose("sound: mixed {} ms ahead of the device", ahead * 1000 / platform::kAudioRate);
    }
}

void reopen_sound() {
    // A run whose sound follows the game's ticks has no device to open again.
    if (g_sound.output && !audio_ticked()) {
        log::info("sound: opened again after the background");
        g_sound.output->reopen_soon();
    }
}

void watch_sound() {
    // Without a window, or in a ticked run, there is no device to watch.
    if (!g_window || audio_ticked()) {
        return;
    }

    // No device yet: try to open one again every 300 frames (5 or 6 s at the game's tick rate).
    if (!g_sound.output) {
        // The time for the next try has come.
        if (g_frame >= g_sound.retry_frame) {
            g_sound.retry_frame = g_frame + 300;
            open_sound(false);

            // This try found a device.
            if (g_sound.output) {
                log::info("sound is back");
            }
        }

        return;
    }

    report_health();

    std::string why;
    static bool reported = false;

    // A stalled device that cannot be opened again is said once, and its return once.
    if (!g_sound.output->watch(why)) {
        // The stop was already said.
        if (!reported) {
            log::warn("sound stopped and the device could not be opened again: {}", why);
            reported = true;
        }
    } else if (reported) {
        // The device works again after a stop the log has said.
        log::info("sound is back");
        reported = false;
    }
}
#endif

}  // namespace openrac::program

extern "C" void openrac_game_infobot_sound(int opening) {
#ifdef OPENRAC_FRONTEND
    using namespace openrac::audio::ui_sounds;
    play(opening ? Sound::InfobotOpen : Sound::InfobotClose);
#else
    (void)opening;
#endif
}

extern "C" void openrac_game_special_sound(int item) {
#ifdef OPENRAC_FRONTEND
    // An item with no pickup sound of its own is said in the log.
    if (!openrac::audio::ui_sounds::play_pickup_audio(item)) {
        openrac::log::warn("Receiving audio unavailable for item {}", item);
    }
#else
    (void)item;
#endif
}

#ifndef OPENRAC_FRONTEND
extern "C" int openrac_game_special_available(int item) {
    (void)item;
    return 0;
}
#endif
