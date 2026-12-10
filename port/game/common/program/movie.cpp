// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game's movies in the window (program::play_movie, openrac_game_play_movie's body in
// program/game_host.cpp): a PSS movie read by sector from the disc's files, its picture shown and
// its sound played, blocking as the game's own player does. Without a window or without the movie
// support (OPENRAC_MOVIES) there is none, and the game goes on as if it had played.
// The player follows ReRAC's movie mode (ISC License): the comment above play_movie credits it.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/breadcrumbs.h"
#include "common/log.h"
#include "common/precise_wait.h"
#include "openrac/game_host.h"
#include "program/program.h"

#if defined(OPENRAC_FRONTEND) && defined(OPENRAC_MOVIES)
#include "frontend.h"
#include "game/common/frontend/touch_controls.h"
#include "media/movie.h"
#include "platform/audio.h"
#include "settings.h"
#endif

namespace openrac::program {

/*
 * The movie player, after ReRAC's movie mode (crates/rc-game/src/movie_player.rs,
 * crates/rc-engine/src/movie_render.rs; ISC License, Copyright (c) 2026 ReRAC contributors):
 * the audio is the clock. Each vertical blank hands the device one blank's worth of the movie's
 * 48 kHz audio, and the picture shown is the one whose time holds the sample being heard (what has
 * been handed over less what the device still holds), so picture and sound cannot drift apart.
 * When the video ends (or is skipped) the last picture stays up for the console's FadeToBlack(4).
 */
int play_movie(
    uint32_t lsn,
    uint32_t bytes,
    int channel,
    int start_skips,
    void (*overlay)(const std::uint8_t* rgba, int width, int height)
) {
    // A custom map that asks for no movies goes on as if this one had been skipped.
    if (openrac_game_map != nullptr && openrac_game_map->skip_movies) {
        log::info("map {}: disc movie at sector {} omitted", openrac_game_map->name, lsn);
        return 1;
    }

    // A development run with --skip-movies plays none.
    if (g_options.skip_movies) {
        log::info("movie at sector {}: skipped by --skip-movies (development probe)", lsn);
        return 1;  // the same result as the movie player's Start-skip path
    }
#if defined(OPENRAC_FRONTEND) && defined(OPENRAC_MOVIES)
    // With no window, no disc files or an empty movie there is nothing to show: the game goes on.
    if (!g_window || !openrac_disc_available() || bytes == 0) {
        return 0;
    }

    // The PSS file, by sector from the disc's files (its lump, through the sector map).
    std::vector<std::uint8_t> file(bytes);

    // A movie that runs past the end of the disc's files (2048-byte sectors) is not played.
    if (!openrac_disc_read(static_cast<std::uint64_t>(lsn) * 2048, file.data(), file.size())) {
        log::warn("movie at sector {}: the disc's files end before it does", lsn);
        return 0;
    }

    std::optional<media::MoviePlayer> player;

    // A file the movie reader cannot open is warned about and not played.
    try {
        player.emplace(media::Movie::open(file, static_cast<std::uint8_t>(channel)));
    } catch (const std::exception& e) {
        log::warn("movie at sector {}: {}", lsn, e.what());
        return 0;
    }

    const media::VideoSequence& sequence = player->movie().sequence();

    log::info(
        "movie at sector {}: {}x{}, {}/{} fps, audio channel {}",
        lsn,
        sequence.width,
        sequence.height,
        sequence.fps_num,
        sequence.fps_den,
        player->movie().audio_channel() ? int(*player->movie().audio_channel()) : -1
    );
    std::string error;
    auto output = platform::AudioOutput::open(error);

    // With no sound device the movie still plays, silent.
    if (!output) {
        log::warn("movie: no sound ({})", error);
    }

    // One blank's worth of the movie's sound, two channels a frame.
    const int rate = tick_rate();
    const std::size_t per_blank = static_cast<std::size_t>(platform::kAudioRate / rate);
    std::vector<std::int16_t> samples(per_blank * 2);
    std::vector<std::uint8_t> rgba;
    std::shared_ptr<const media::VideoFrame> shown;
    std::uint16_t previous = 0xFFFF;  // no button held; the pad's bits are 0 when pressed
    int skipped = 0;

    // Waits for the next blank at the game's tick rate; the loop below calls it on the main thread.
    auto pace = [&] {
        using namespace std::chrono;
        const auto now = steady_clock::now();

        // On the first blank, or more than 100 ms behind, the clock starts again from now.
        if (g_next_frame.time_since_epoch().count() == 0
            || now > g_next_frame + milliseconds(100)) {
            g_next_frame = now;
        }

        // One blank: a second (1000000 microseconds) over the tick rate.
        g_next_frame += microseconds(1000000 / rate);
        precise_wait::until(g_next_frame);
        g_frame++;
    };

    // The touch pad shows its skip button while Start skips the movie.
    struct TouchSkip {
        explicit TouchSkip(bool on) { frontend::touch_controls::set_movie(on); }

        ~TouchSkip() { frontend::touch_controls::set_movie(false); }
    } touch_skip(start_skips != 0);

    // A movie the game draws itself fills the window (frontend::set_movie_playing).
    struct MoviePlaying {
        explicit MoviePlaying(bool on) : on(on) { frontend::set_movie_playing(on); }

        ~MoviePlaying() {
            // Only a movie this set to playing is set back.
            if (on) {
                frontend::set_movie_playing(false);
            }
        }

        bool on;  // True when the game draws the movie over its own picture.
    } movie_playing(overlay != nullptr);

    // One pass a vertical blank; it ends when the video ends or Start skips it.
    for (std::uint64_t blank = 0;; ++blank) {
        // The device gets this blank's sound, at the volume the player set.
        if (output) {
            output->set_gain(settings::output_gain());
            const std::size_t got = player->read_audio(samples);

            // The audio stream can end before the video does.
            if (got > 0) {
                output->queue(std::span<const std::int16_t>(samples.data(), got * 2));
            }
        }

        // The time heard is what was handed over less what the device still holds.
        const std::uint64_t handed = (blank + 1) * per_blank;
        const std::uint64_t held = output ? static_cast<std::uint64_t>(output->queued_frames()) : 0;

        const double heard =
            static_cast<double>(handed > held ? handed - held : 0) / platform::kAudioRate;
        auto frame = player->frame_at(heard);

        // No new picture yet keeps the last one up.
        if (frame) {
            shown = frame;
        }

        // The last picture has been shown: the fade below follows.
        if (player->video_finished()) {
            break;
        }

        // Nothing is drawn before the first picture is decoded.
        if (shown) {
            media::frame_to_rgba(*shown, rgba);

            // The game draws the picture itself, or the window shows it; a closed window leaves.
            if (overlay != nullptr) {
                overlay(rgba.data(), int(shown->width), int(shown->height));
            } else if (!frontend::show_picture(
                           rgba.data(), int(shown->width), int(shown->height), 0.0f
                       )) {
                leave();
            }
        }

        // The list the game's player sends each blank (the picture and what it draws over it), as
        // a tick of the game: end_game_tick draws it, reads the window and paces the blank.
        if (overlay != nullptr && shown) {
            end_game_tick();
        } else if (overlay != nullptr) {
            // With no picture yet there is no tick to draw, so the blank is only paced.
            pace();
        }

        // Start skips when pressed during the movie: what is held as it starts is not a press.
        std::uint16_t buttons = 0xFFFF;  // no button held until the pad is read
        std::uint8_t analog[4];

        openrac_game_pad_through_mods(0, &buttons, analog);  // a mod's key bound to Start skips too

        // What is held on the first blank counts as held before, so it does not skip.
        if (blank == 0) {
            previous = buttons;
        }

        // Start is bit 0x0008 of the pad, 0 while pressed (documented).
        const bool start_now = (buttons & 0x0008) == 0;
        const bool start_before = (previous & 0x0008) == 0;

        previous = buttons;

        // Only a movie the game lets Start skip ends on a fresh press.
        if (start_skips && start_now && !start_before) {
            crash::breadcrumb(crash::BreadcrumbThread::Main, "movie skip requested");
            log::info("movie at sector {}: Start pressed (pad {:#06x})", lsn, buttons);
            skipped = 1;
            break;
        }

        // A movie the window shows itself is paced here, once a blank.
        if (overlay == nullptr) {
            pace();  // The overlay path already paced the blank above.
        }
    }

    // FadeToBlack(4) over the last picture, then its closing black blank. A game that draws the
    // picture itself is left on its last frame, which the game's own transition then follows.
    if (shown) {
        crash::breadcrumb(crash::BreadcrumbThread::Main, "movie fade-out started");
    }

    // Four fade steps and the black blank, only for a movie the window showed itself.
    for (int step = 0; step <= 4 && shown && overlay == nullptr; ++step) {
        frontend::show_picture(
            rgba.data(),
            int(shown->width),
            int(shown->height),
            step >= 4 ? 1.0f : float(step + 1) / 4.0f
        );
        pace();
    }

    // The device stops playing what is left of the movie's sound.
    if (output) {
        output->pause(true);
    }

    crash::breadcrumb(crash::BreadcrumbThread::Main, "movie returning to game");
    log::info("movie at sector {}: {}", lsn, skipped ? "skipped" : "played");
    return skipped;
#else
    (void)lsn;
    (void)bytes;
    (void)channel;
    (void)start_skips;
    (void)overlay;
    return 0;
#endif
}

}  // namespace openrac::program
