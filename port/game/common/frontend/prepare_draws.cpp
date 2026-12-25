// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The driver's work on shaders, done before the player sees a level (docs/port/RENDER_PERF.md).
//
// With Enhanced graphics everything is made first, whole, behind a screen in the game's style. A
// first run makes the programs of the whole game (polaris/enhanced/renderer/programs_ahead.h). Each level
// then makes what its load linked (prepare_draws), and what its first picture draws with, by
// drawing it unseen (prepare_picture), which is little or nothing by then. Later runs read what the
// first one made, behind the picture of the level's load: the screen comes back only for a wait too
// long for that, as after new settings. Without Enhanced a load waits for the few parts its draws
// are linked from, and nothing is shown.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stb_image.h>
#include <string>

#include <SDL3/SDL.h>

#include "common/log.h"
#include "common/stats.h"
#include "frontend.h"
#include "game/common/debug_overlay.h"
#include "game/common/frontend/scene_frame_internal.h"
#include "game/common/frontend/state.h"
#include "platform/pump.h"
#include "platform/window.h"
#include "polaris/enhanced/renderer/programs_ahead.h"
#include "polaris/gpu/submit.h"
#include "settings.h"

// The game's art, a JPEG (cmake/Games.cmake, openrac_compile_art).
// NOLINTBEGIN(readability-identifier-naming): CMake-generated symbols, frozen names (Games.cmake)
extern const unsigned char openrac_compile_art_jpg[];
extern const unsigned int openrac_compile_art_jpg_size;

// NOLINTEND(readability-identifier-naming)

namespace openrac::frontend {
namespace {

using Clock = std::chrono::steady_clock;

// How long a wait keeps the window from answering, in seconds: a frame of the screen.
constexpr double kStep = 1.0 / 60.0;
// How long the picture before may stand still until the screen takes its place, in seconds.
constexpr double kStill = 3.0;
// The times the first picture is drawn unseen: the later ones have the last one's history to read,
// which some passes draw with.
constexpr int kUnseenPictures = 3;

// Returns the seconds since `start`.
double since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

// Returns whether the player's next picture is drawn with Enhanced graphics.
bool enhanced() {
    return enhanced_graphics_available() && settings::get().enhanced_graphics;
}

// The screen over the window while the work goes on: a bar that never goes back, out of black at
// first and into it at the end.
class CompileScreen {
public:
    CompileScreen() { load_art(); }

    // Shows one frame of it, the bar on its way to the share `done`. False once the window is
    // closed.
    bool show(float done) {
        constexpr float kLightTime = 0.25f;  // Seconds out of black.

        m_target = std::max(m_target, done);
        m_screen.light = std::min(1.0f, m_screen.light + frame_time() / kLightTime);

        return draw();
    }

    // Whether it is all out of black.
    [[nodiscard]] bool lit() const { return m_screen.light >= 1.0f; }

    // Fills the bar and lets the screen go dark. False once the window is closed.
    bool finish() {
        constexpr float kDarkTime = 0.25f;  // Seconds into black.

        // The bar's last way.
        while (m_screen.done < 1.0f) {
            // Closed.
            if (!show(1.0f)) {
                return false;
            }
        }

        // The fade.
        while (m_screen.light > 0.0f) {
            m_screen.light = std::max(0.0f, m_screen.light - frame_time() / kDarkTime);

            // Closed.
            if (!draw()) {
                return false;
            }
        }

        return true;
    }

private:
    // Puts the game's art into the frontend's picture, unless it does not decode.
    void load_art() {
        int channels = 0;

        // stb is asked for 4 channels, RGBA.
        unsigned char* rgba = stbi_load_from_memory(
            openrac_compile_art_jpg,
            static_cast<int>(openrac_compile_art_jpg_size),
            &m_screen.art_width,
            &m_screen.art_height,
            &channels,
            4
        );

        m_screen.game = g->render.game;
        m_screen.light = 0.0f;

        // No art: a plain page.
        if (rgba == nullptr) {
            return;
        }

        const auto bytes = static_cast<std::size_t>(m_screen.art_width) * m_screen.art_height * 4;

        run_graphics([&] {
            std::string error;

            // A picture that cannot be made leaves the plain page.
            if (g->picture.create(m_screen.art_width, m_screen.art_height, error)) {
                g->picture.write(std::span<const std::uint8_t>(rgba, bytes));
                m_screen.art = g->picture.colour_texture();
            }
        });
        stbi_image_free(rgba);
    }

    // Returns the seconds since the last frame, a stop between two counted as a short frame.
    float frame_time() {
        constexpr double kLongest = 0.05;
        const double seconds = std::min(since(m_last), kLongest);

        m_last = Clock::now();
        // The bar covers a tenth of its way each 60th of a second, and its last bit at once.
        const float way = m_target - m_screen.done;

        m_screen.done =
            way < 0.002f ? m_target
                         : m_screen.done + way * std::min(1.0f, static_cast<float>(seconds) * 6.0f);

        return static_cast<float>(seconds);
    }

    // Draws the screen as it is now and shows it. False once the window is closed.
    bool draw() const {
        // A closed window, or a renderer that failed.
        if (!finish_render() || !picture_events()) {
            return false;
        }

        debug_overlay::Shown shown{};

        shown.window = g->window->sdl();
        g->window->drawable_size(shown.window_width, shown.window_height);
        debug_overlay::draw_compile_screen(shown, m_screen);
        swap_rendered_frame(static_cast<std::int64_t>(g->index));

        return true;
    }

    debug_overlay::CompileScreen m_screen;
    float m_target = 0.0f;                    // The share the bar is on its way to.
    Clock::time_point m_last = Clock::now();  // When the last frame was begun.
};

// One wait for the driver's work, with the screen over it if it is a long one.
class Wait {
public:
    // Asks for the programs of the whole game, if this machine never made them, which takes the
    // wait to the share `to`.
    void link_programs(float to) {
        // Enhanced only; and later runs have them.
        if (!enhanced() || !renderer::gpu::wants_programs()) {
            return;
        }

        // Out of black first, as the first piece of work may hold it still.
        while (covers() && (!m_screen || !m_screen->lit())) {
            step(0.0f);
        }

        run_graphics([this] { m_programs.emplace(); });

        // Each step, until all are linked or the window is closed.
        for (float done = 0.0f; done < 1.0f && !m_closed;) {
            step(to * done);
            run_graphics([&] { done = m_programs->link(kStep); });
        }
    }

    // Waits for the work asked of the driver, which takes the wait from the share `from` to `to`.
    void finish_draws(float from, float to) {
        const auto wanted =
            enhanced() ? renderer::gpu::Prepare::Everything : renderer::gpu::Prepare::Drawable;

        // Each step, until all is made or the window is closed.
        while (!m_closed) {
            float done = 1.0f;

            run_graphics([&] { done = renderer::gpu::prepare_draws(kStep, wanted); });

            // All made.
            if (done >= 1.0f) {
                break;
            }

            step(from + (to - from) * done);
        }
    }

    // Ends it, the screen going dark.
    void finish() {
        // The levels take them from here.
        if (m_programs) {
            run_graphics([this] { m_programs->release(!m_closed); });
        }

        // No screen: nothing to end.
        if (!m_screen) {
            return;
        }

        m_closed = m_closed || !m_screen->finish();

        // The game's own loop reads the quit and ends the run.
        if (m_closed) {
            SDL_Event quit;

            SDL_zero(quit);
            quit.type = SDL_EVENT_QUIT;
            SDL_PushEvent(&quit);
        }

        log::info("shaders made in {:.1f} s behind their screen", since(m_started));
    }

private:
    // Shows the wait's state, the share `done` made; the caller works on in between.
    void step(float done) {
        const bool shown = m_screen || m_programs || renderer::gpu::wants_programs();

        // Classic, a run without a window, one that ends, or a short wait, which keeps the picture
        // the player sees: only the events are read.
        if (!covers() || (!shown && since(m_started) <= kStill)) {
            // Only the main thread may ask for them.
            if (SDL_IsMainThread()) {
                platform::pump_events();
            }

            return;
        }

        // The first frame of the screen.
        if (!m_screen) {
            m_screen.emplace();
        }

        m_closed = !m_screen->show(done);
    }

    // Whether the wait may have the screen over it.
    [[nodiscard]] bool covers() const { return enhanced() && g->window && !m_closed; }

    Clock::time_point m_started = Clock::now();
    std::optional<CompileScreen> m_screen;
    std::optional<enhanced::ProgramsAhead> m_programs;  // The whole game's, on a first run.
    bool m_closed = false;                              // The window was closed meanwhile.
};

}  // namespace

void prepare_programs() {
    run_graphics([on = enhanced()] { renderer::gpu::prepare_enhanced(on); });
}

void prepare_draws() {
    constexpr float kLinked = 0.05f;  // The share of the wait that linking takes.

    Wait wait;

    wait.link_programs(kLinked);
    wait.finish_draws(kLinked, 1.0f);
    wait.finish();
    g->pictures_ready.reset();
}

void prepare_picture() {
    // Classic: its draws are ready since the load. Enhanced turned on later has its work to do.
    if (!settings::get().enhanced_graphics) {
        // Turned off just now.
        if (g->pictures_ready) {
            prepare_programs();
        }

        g->pictures_ready.reset();
        return;
    }

    // 0x1F is the world layers (kWorldLayers).
    const bool world = enhanced() && g->kept->has_camera && (g->kept->draws & 0x1Fu) != 0;

    // Done for this level, no world to draw yet, or a mod whose views want each frame drawn once.
    if (g->pictures_ready == g->loaded || !world || views_wanted()) {
        return;
    }

    const stats::Scope scope("unseen pictures");
    Wait wait;

    prepare_programs();

    // The most of the work: the programs that Enhanced turned on in play has only now.
    constexpr float kLinked = 0.05f;
    constexpr float kPrograms = 0.7f;

    wait.link_programs(kLinked);
    wait.finish_draws(kLinked, kPrograms);

    // Each picture makes the programs and pipelines it is the first to use.
    for (int i = 0; i < kUnseenPictures; ++i) {
        const auto share = [](int pictures) {
            return std::lerp(
                kPrograms, 1.0f, static_cast<float>(pictures) / static_cast<float>(kUnseenPictures)
            );
        };

        draw_unseen();
        wait.finish_draws(share(i), share(i + 1));
    }

    wait.finish();
    g->pictures_ready = g->loaded;
}

}  // namespace openrac::frontend
