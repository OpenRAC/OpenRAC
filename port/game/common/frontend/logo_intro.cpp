// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// frontend::play_intro (frontend.h): OpenRAC's logo on black at the start of a play the launcher
// started. The logo is docs/assets/openrac-logo-dark.svg, embedded by cmake/Games.cmake. The
// frames go through show_picture, as a boot still does, so the game's own frames are untouched.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>

#include "common/log.h"
#include "frontend.h"
#include "game/common/frontend/state.h"
#include "game/common/intro.h"
#include "platform/launcher_session.h"
#include "platform/window.h"

// The logo's bytes (cmake/Games.cmake, openrac_intro_logo).
// NOLINTBEGIN(readability-identifier-naming): CMake-generated symbols, frozen names (Games.cmake)
extern const unsigned char openrac_intro_logo_svg[];
extern const unsigned int openrac_intro_logo_svg_size;

// NOLINTEND(readability-identifier-naming)

namespace openrac::frontend {
namespace {

// One intro frame each 60th of a second, whatever the swap waits for.
constexpr std::chrono::microseconds kFrameTime{16'667};

// Set by the event watch when the player presses something; read by the intro's loop.
std::atomic_bool g_skipped = false;

// SDL's event watch while the intro plays, on the thread that queues the event: a press ends it.
bool SDLCALL skip_on_press(void* /*user*/, SDL_Event* event) {
    // Any key, pad button, mouse button or finger counts; motion does not.
    switch (event->type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_FINGER_DOWN:
            g_skipped = true;
            break;
        default:  // everything else leaves the intro playing
            break;
    }

    return true;
}

// The intro's picture, or nothing when the logo cannot be drawn.
std::vector<std::uint8_t> logo_picture() {
    std::string why;

    std::vector<std::uint8_t> picture = intro::picture(
        std::string(
            reinterpret_cast<const char*>(openrac_intro_logo_svg), openrac_intro_logo_svg_size
        ),
        why
    );

    // A logo that cannot be drawn leaves the start as it was before the intro.
    if (picture.empty()) {
        log::warn("intro: cannot draw the logo ({}); no intro", why);
    }

    return picture;
}

// The seconds of black before the fade in: intro::kOpenGlLead on Windows' desktop OpenGL, where
// the screen can stay dark while the driver takes it over; none elsewhere.
double lead() {
#if defined(_WIN32)
    // Windows' desktop OpenGL waits for the screen; Vulkan's frames reach it at once.
    if (g->window->gl_api() == platform::GlApi::Desktop) {
        return intro::kOpenGlLead;
    }
#endif

    return 0.0;
}

}  // namespace

void play_intro() {
    // Only a play the launcher started has an intro.
    if (!platform::launcher_session::active()) {
        return;
    }

    const std::vector<std::uint8_t> picture = logo_picture();

    // Nothing to show, or no window to show it in: the game starts as it did.
    if (picture.empty() || !g) {
        return;
    }

    const double fade_out_at = intro::kFadeIn + intro::kHold;
    const double length = fade_out_at + intro::kFadeOut;
    const auto now = std::chrono::steady_clock::now();

    // The intro's time starts after the lead's black: before it, the picture is black.
    auto started = now
                   + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                       std::chrono::duration<double>(lead())
                   );
    auto next = now;
    bool closed = false;
    bool skipping = false;

    g_skipped = false;
    g->intro_playing = true;
    SDL_AddEventWatch(skip_on_press, nullptr);

    // One picture a 60th of a second until the intro's time is up or the window closes.
    for (;;) {
        double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

        // A press goes straight to the fade out, from as bright as the picture is now (during the
        // lead's black, to the intro's end).
        if (g_skipped && !skipping && seconds < fade_out_at) {
            const double into_fade = intro::fade_out_time(intro::black_at(seconds));

            skipping = true;
            started -= std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::duration<double>(fade_out_at + into_fade - seconds)
            );
            seconds = fade_out_at + into_fade;
        }

        // Past the fade out the picture is black, and the game's own start follows.
        if (seconds >= length) {
            break;
        }

        // A closed window ends the intro; the quit is pushed again for the game's loop below.
        if (!show_picture(
                picture.data(), intro::kWidth, intro::kHeight, intro::black_at(seconds)
            )) {
            closed = true;
            break;
        }

        next += kFrameTime;
        std::this_thread::sleep_until(next);
    }

    SDL_RemoveEventWatch(skip_on_press, nullptr);

    // The last picture is all black: it stays while the game loads, and the game starts from it.
    if (!closed && !show_picture(picture.data(), intro::kWidth, intro::kHeight, 1.0f)) {
        closed = true;
    }

    g->intro_playing = false;

    // The window was closed during the intro: the game's own loop reads the quit and ends.
    if (closed) {
        SDL_Event quit;

        SDL_zero(quit);
        quit.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&quit);
    }
}

}  // namespace openrac::frontend
