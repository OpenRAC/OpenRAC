// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frames drawn between the game's ticks, a slice of frontend/state.h: the kept tick drawn with
// its camera, mobys, poses and shadow part way from the last tick's to its own (draw_kept); when a
// frame is due and whether one is drawn before the next tick (set_tick, interpolating,
// wants_between, between, frame_due); the swap and what it tells the pacing of the display
// (swapped); the paused game drawn again (hold); and the frame's cost switches (OPENRAC_FRAME_COST,
// OPENRAC_SLOW_FRAME). The pacing's pure arithmetic is frontend/pacing.h's; frame() in
// frontend.cpp reads each tick from the game and keeps it (Kept) for what is drawn here.
//
// Pacing and input stay on the window thread. On threaded Vulkan the worker records an owned
// world snapshot and can present it in the same job, including queued debug draw lists.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <SDL3/SDL.h>

#include "common/breadcrumbs.h"
#include "common/crash.h"
#include "common/env.h"
#include "common/log.h"
#include "common/precise_wait.h"
#include "common/sampler.h"
#include "common/slow_cpu.h"
#include "common/stats.h"
#include "debug_menu.h"
#include "debug_overlay.h"
#include "frame_pacing.h"
#include "frontend.h"
#include "game/common/frontend/camera_latch.h"
#include "game/common/frontend/effect_attachment.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/input_latency.h"
#include "game/common/frontend/pacing.h"
#include "game/common/frontend/photo_pose.h"
#include "game/common/frontend/scene_frame_internal.h"
#include "game/common/frontend/state.h"
#include "game/common/frontend/step_glide.h"
#include "mod_menu.h"
#include "mod_overlay.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/sound_engine.h"
#include "platform/launcher_session.h"
#include "platform/performance_hint.h"
#include "platform/pump.h"
#include "platform/window.h"
#include "renderer/direct/direct.h"
#include "renderer/effects/shadows.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"
#include "renderer/ui/fps_counter.h"
#include "scene/level_renderer.h"
#include "scene/screenshot.h"
#include "settings.h"
#include "ui_colors.h"

namespace openrac::frontend {

namespace {

// OPENRAC_FRAME_COST=N: every N frames drawn (default 200), in the log, what a frame cost on
// average and where: `scene` (the tick's mobys and poses moved between ticks and sent to their
// buffers, on the CPU), `submit` (the renderers' OpenGL calls, on the CPU), `gpu` (the wait for the
// graphics card to finish them: this switch calls glFinish after each frame, so that the card's
// time is not counted into a later call; it lowers the frame rate a little) and `show` (the
// frame scaled to the window, and the swap). With the draw calls and triangles of the last frame.
// g_frame_cost is the one; only the window thread accumulates the completed job measurements.
struct FrameCost {
    bool on = false;  // OPENRAC_FRAME_COST is set
    int every = 200;  // frames a log line covers
    int frames = 0;   // frames added since the last line
    // The seconds each part took over those frames.
    double scene = 0.0, submit = 0.0, gpu = 0.0, show = 0.0;
    // When the last part's lap ended.
    std::chrono::steady_clock::time_point mark{};

    // Reads OPENRAC_FRAME_COST once, when the program starts.
    FrameCost() {
        // The switch is on when set; a count of 1 or less keeps the default of 200.
        if (env::value(env::Var::FrameCost)) {
            on = true;
            // Read as std::atoi read it, held to int's range, where atoi's answer was undefined.
            const std::int64_t asked = std::min<std::int64_t>(
                env::integer(env::Var::FrameCost, 0), std::numeric_limits<int>::max()
            );
            every = asked > 1 ? static_cast<int>(asked) : 200;
        }
    }

    // The seconds since the last call, added to `part`.
    void lap(double& part) {
        const auto now = std::chrono::steady_clock::now();

        part += std::chrono::duration<double>(now - mark).count();
        mark = now;
    }
} g_frame_cost;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): the frame loop's free functions carry no state pointer (11.4)

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the frame loop's free functions carry no state pointer (11.4)

// [debug tools] The picture being drawn is a paused game's (hold). Only the thread that opened the
// window touches it.
bool g_held = false;

// A step's glide (step_glide.h): when it began, how long it lasts and how it moves. None while
// `glide_seconds` is 0. `glide_pending`: asked for, it begins with the step tick's own frame.
std::chrono::steady_clock::time_point g_glide_start{};
double g_glide_seconds = 0.0;
step_glide::Ease g_glide_ease = step_glide::Ease::Smooth;
bool g_glide_pending = false;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The glide's share at `now`, while one runs.
std::optional<float> glide_alpha(std::chrono::steady_clock::time_point now) {
    // No glide, or it has ended.
    if (g_glide_seconds <= 0.0) {
        return std::nullopt;
    }

    const double since = std::chrono::duration<double>(now - g_glide_start).count();

    // Past its end: the new tick as it is, and the glide is over.
    if (since >= g_glide_seconds) {
        g_glide_seconds = 0.0;
        return std::nullopt;
    }

    return step_glide::alpha(since, g_glide_seconds, g_glide_ease);
}

// What between() slept for the low-latency frames before the frame it draws, for draw_kept to
// pass on as the frame begins (Window::latency_begin); 0 for the others.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the frame loop's free functions carry no state pointer (11.4)
double g_latency_slept = 0.0;

// Whether the player asked for a render thread and no mod needs Vulkan on the game's thread.
bool separate_vulkan_thread() {
    static const bool requested = env::flag(env::Var::RenderThread);

    return requested && !mods::vulkan_needs_game_thread();
}

// Whether frames are recorded on the render thread: Vulkan with a separate thread.
bool threaded_rendering() {
    return gl::is_vulkan() && separate_vulkan_thread();
}

// Returns the player's own cap in frames a second, held to the settings' range: 0 unless the
// frame rate is capped.
double requested_cap(const settings::Settings& s) {
    return s.frame_rate == settings::FrameRate::Capped
               ? static_cast<double>(
                     std::clamp(s.frame_cap, settings::kFrameCapMin, settings::kFrameCapMax)
                 )
               : 0.0;
}

// Returns the frames a second the frames between ticks are held to (the player's cap, or the
// display's rate), 0 for no limit and with one frame a tick.
//
// The cap and refresh share one deadline schedule. A quick presentation return
// is not proof of a missed VSync: Vulkan queues presentation asynchronously.
double frame_cap() {
    // With one frame a tick, the tick itself paces the frames.
    if (!interpolating()) {
        return 0.0;
    }

    const settings::Settings& s = settings::get();

    return frame_pacing::limit(
        requested_cap(s),
        s.frame_rate == settings::FrameRate::Display,
        g->swap != platform::SwapInterval::Immediate,
        pacing.interval
    );
}

// Which edge of a frame the cap holds to its time (pacing.h): its showing, the evenest frame times,
// when nothing else paces the frames shown (no swap waits for a refresh, no render thread's jobs
// shown after the next tick starts, a swap shown at once rather than at the next refresh), the
// player has not asked for low-latency frames, which begin each frame as late as they can, and
// the cap draws more frames than the game ticks; else its start.
CapEdge cap_edge() {
    // 1.001: more than one frame a tick, with room for rounding.
    return g->swap == platform::SwapInterval::Immediate && g->window->swap_shows_at_once()
                   && !threaded_rendering() && !settings::get().low_latency_frames
                   && frame_cap() * pacing.period.count() > 1.001
               ? CapEdge::Present
               : CapEdge::Start;
}

// When the frame cap lets the next frame start: the clock's epoch when it holds none back.
std::chrono::steady_clock::time_point cap_start_time() {
    const double cap = frame_cap();
    // A cap of N frames a second is a frame every 1 / N seconds.
    const double step = cap > 0.0 ? 1.0 / cap : 0.0;

    return cap_start(cap_edge(), pacing.due, present_lead(pacing.cost, pacing.cost_spread, step));
}

// The refresh a frame started now is shown at: the first after the frame is drawn, and no sooner
// than its time when the cap holds it to its showing.
std::chrono::steady_clock::time_point next_display(std::chrono::steady_clock::time_point now) {
    const auto shown = shown_at(now, pacing.cost, pacing.interval, pacing.last_swap);

    // A frame held to its showing is shown no sooner than its time.
    if (cap_edge() == CapEdge::Present && pacing.due.time_since_epoch().count() != 0) {
        return std::max(shown, pacing.due);
    }

    return shown;
}

// How far behind the kept tick the scene runs, as the alpha counts it: none, for every path. The
// scene is shown one tick behind the simulation, the alpha running from 0 at the kept tick to 1 a
// tick later. A lag of half a tick (the old synchronous path: OpenGL, or Vulkan without the render
// thread) would need frames drawn up to half a tick past the next tick, but synchronous rendering
// cannot overlap the simulation: its last frame stopped at the tick with the alpha at about 0.47
// and the first one after it started again at 0, a half-tick jump back every tick. The render
// thread's jobs stop when the next tick is due as well (between()), so they never needed it.
double lag_ticks() {
    return kLowLatencyLagTicks;
}

// How long after the next tick is due a frame held by its showing may still be shown (pacing.h,
// tick_slip): none for a frame held by its start.
std::chrono::steady_clock::duration slip() {
    const double cap = frame_cap();

    // Only a frame held by its showing may slip past the tick, and only under a cap.
    if (cap_edge() != CapEdge::Present || cap <= 0.0) {
        return {};
    }

    return std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double>(
            tick_slip(1.0 / cap, pacing.period.count(), lag_ticks(), pacing.tick_work)
        )
    );
}

// How far the scene is from the last tick's to the kept one's at that refresh.
float alpha_at(std::chrono::steady_clock::time_point display) {
    return tick_alpha(display, pacing.tick, pacing.period, lag_ticks());
}

// Swaps the window's buffers on the graphics thread, drawing `overlay` (the debug overlay's lists,
// or none) first.
void swap_with_overlay(std::int64_t frame, const ImDrawData* overlay) {
    int width = 0;
    int height = 0;

    g->window->drawable_size(width, height);
#if defined(OPENRAC_IOS)
    // iOS takes back the Vulkan surface on this thread before the worker draws to it.
    if (width > 0 && height > 0 && threaded_rendering()) {
        g->window->restore_vulkan_surface();
    }
#endif
    // run_graphics runs this on the graphics thread, once; it copies what it needs.
    run_graphics(
        [=] {
            // A debug overlay to show goes over the frame before the swap.
            if (overlay) {
                debug_overlay::draw_prepared(overlay);
            }
            g->window->swap(width, height);
        },
        frame
    );
    // The launcher hides once the window shows frames.
    platform::launcher_session::frame_shown(g->window->sdl());
}

// Counts the frame's work from `started` to `before` (the swap) into the pacing's cost and its
// spread.
void measure_frame_work(
    std::chrono::steady_clock::time_point started, std::chrono::steady_clock::time_point before
) {
    platform::frame_work_done();
    const double cost = std::chrono::duration<double>(before - started).count();

    // Each frame moves the averages a fifth (0.2) of the way to this frame's.
    pacing.cost_spread = 0.8 * pacing.cost_spread + 0.2 * std::abs(cost - pacing.cost);
    pacing.cost = 0.8 * pacing.cost + 0.2 * cost;
}

// Holds a frame drawn in the background to the game's tick: sleeps until the frame's time on a
// clock that moves one tick a frame. Returns when the swap counts as finished: `after`, or the end
// of the sleep.
std::chrono::steady_clock::time_point hold_in_background(
    std::chrono::steady_clock::time_point after
) {
    using namespace std::chrono;

    // In the background (another window has the focus, or the game is minimised), Windows'
    // compositor stops pacing the swap: it returns at once, the frames run unbounded and take the
    // whole machine's GPU and CPU with them. There the frames are held to the game's tick by a real
    // sleep (never a spin), so the game keeps its speed and the rest of the system its frames.
    // The frames keep to a clock of their own that moves a tick a frame, not to a tick after the
    // last frame's sleep ended: a sleep ends up to a millisecond late, and counted from its end
    // that lateness added up to a game about 8% slow in the background (55 ticks a second for 60),
    // which left a movie's sound, handed to the device a tick at a time, short: a crackle.
    static steady_clock::time_point background_due;
    // OPENRAC_FOCUSED_PACING: not for a hidden run measuring the frame rate a player gets.
    static const bool focused_pacing = env::flag(env::Var::FocusedPacing);

    // Unfocused, the frames are held to one a tick, unless a test asked for focused pacing.
    if (!focused_pacing && !g->window->focused() && pacing.period.count() > 0.0) {
        const auto now = steady_clock::now();
        // A lateness up to what the sound plays on is caught up, as the tick clock catches it up
        // (program/vsync.cpp, set_next_tick).
        const nanoseconds catch_up(openrac_sound_stall_ns());

        // The first background frame, or one further behind than that, starts the clock from now.
        if (now > background_due + catch_up) {
            background_due = now;
        }

        // A frame earlier than its time waits for it.
        if (background_due > now) {
            std::this_thread::sleep_until(background_due);
            after = steady_clock::now();
        }

        background_due += duration_cast<steady_clock::duration>(pacing.period);
    } else {
        // Focused again, the next background frame starts the clock afresh.
        background_due = {};
    }

    return after;
}

// Keeps the swap that ended at `after` (begun at `before`) as the refresh the next frames count
// from, when it can have waited for one.
void note_swap_phase(
    std::chrono::steady_clock::time_point before, std::chrono::steady_clock::time_point after
) {
    using namespace std::chrono;

    // A swap that cannot have waited for a refresh (immediate, Vulkan, or back in under half a
    // millisecond) gives no phase.
    if (g->swap == platform::SwapInterval::Immediate || gl::is_vulkan()
        || duration<double>(after - before).count() < 0.0005) {
        // Vulkan's return is not a vblank timestamp, and an immediate GL return
        // supplies no display phase either. The shared deadline paces both;
        // never add a second refresh-length sleep after drawing the tick.
        pacing.last_swap = {};
    } else {
        // A swap that waited marks the refresh the next frames count from.
        pacing.last_swap = after;
    }
}

// Ends a swap: holds a background window to the tick, counts the frame for the counters and the CPU
// clocks, and sets when the next frame is due.
void complete_swap(
    std::chrono::steady_clock::time_point started,
    std::chrono::steady_clock::time_point before,
    FramePresentation::SwapTimes swap,
    bool held_to_show
) {
    using namespace std::chrono;
    const auto after = hold_in_background(swap.finished);

    profiling::frame();

    renderer::ui::fps_counter::frame_drawn(
        after, duration<double>(after - swap.started).count(), settings::get().show_fps
    );

    // A refresh rate marked stale is read again; one of 20 Hz or less is taken as unknown.
    if (pacing.interval_stale) {
        const float rate = g->window->refresh_rate();

        pacing.interval = rate > 20.0f ? 1.0 / rate : 0.0;
        pacing.interval_stale = false;
    }

    // What a frame may take, for the system's CPU clocks (performance_hint.h), as the diagnostics
    // recording sets its target: with frames between ticks a refresh, or the player's frame cap
    // when it is lower; with a frame a tick (or a refresh not known), the game's tick.
    const double cap = frame_cap();
    // A cap slower than the refresh sets the frame time; otherwise the refresh does.
    const double display = cap > 0.0 ? std::max(1.0 / cap, pacing.interval) : pacing.interval;

    // With one frame a tick, or no refresh known, the tick is the target.
    platform::set_frame_target(interpolating() && display > 0.0 ? display : pacing.period.count());

    note_swap_phase(before, after);

    // A frame rate of the player's own (and the display's, when no swap waits): the next frame is
    // due that long after this one was, so a frame held up by the game's tick is made up for by the
    // next ones; one more than a frame late starts the count again. It holds beside the swap's
    // wait: 60 frames a second on a 120 Hz display are every other refresh. Nothing sleeps here:
    // the game's tick may be due before the next frame is (frame_due).
    // Held by its showing, the next frame's time counts from this one's swap.
    if (cap > 0.0) {
        const auto step = duration_cast<steady_clock::duration>(duration<double>(1.0 / cap));
        const auto now = steady_clock::now();

        pacing.due =
            frame_pacing::next_due(pacing.due, held_to_show ? swap.started : started, now, step);
    } else {
        // No cap: no frame is held back.
        pacing.due = {};
    }

    // The next frame's work counts from here: the swap, and any wait in it, is the display's.
    platform::work_resumed();
}

// Swaps the window's buffers for the frame begun at `started`, and keeps what the swap tells the
// pacing: what a frame costs, the display's refresh interval when it is to be read again, the
// last swap that waited for a refresh, and when the frame cap lets the next frame start.
void swapped(
    std::chrono::steady_clock::time_point started, std::int64_t frame, const ImDrawData* overlay
) {
    using namespace std::chrono;
    const auto before = steady_clock::now();

    measure_frame_work(started, before);
    // Held by its showing, the frame waits here for its time (never longer than the next tick may
    // wait for it, tick_slip): drawn early, it is shown on time all the same.
    const bool held_to_show = cap_edge() == CapEdge::Present;

    // A frame drawn before its time waits for it, but no longer than the next tick allows.
    if (held_to_show && pacing.due > before) {
        const stats::Scope wait("frame cap wait");

        const auto next_tick =
            pacing.tick + duration_cast<steady_clock::duration>(pacing.period) + slip();
        precise_wait::until(std::min(pacing.due, next_tick));
        platform::work_waited(duration<double>(steady_clock::now() - before).count());
    }

    const auto swap_started = steady_clock::now();

    swap_with_overlay(frame, overlay);
    complete_swap(started, before, {swap_started, steady_clock::now()}, held_to_show);
}

// OPENRAC_SLOW_FRAME=MS: every frame drawn takes that much longer, as on a graphics card too slow
// for the settings, for checking that the game's time does not slow with it.
void slow_frame() {
    static const double ms = env::number(env::Var::SlowFrame, 0.0);

    // Only with OPENRAC_SLOW_FRAME set does a frame sleep.
    if (ms > 0.0) {
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(ms));
    }
}

}  // namespace

// Whether the frame cap lets a frame start now (within a millisecond: a sleep wakes that coarsely).
bool frame_due(std::chrono::steady_clock::time_point now) {
    return frame_may_start(frame_cap(), cap_start_time(), now);
}

// ---- The kept tick ----

// Returns why the level's enhanced lighting did not load, or nothing when it did or no frontend is
// open.
std::string enhanced_graphics_error() {
    // No frontend or no level lighting has no error to give.
    const auto* lighting = g ? g->render.scene.level_lighting() : nullptr;

    return lighting ? std::string(lighting->load_error()) : std::string{};
}

// Returns whether the open frontend can draw enhanced graphics for its level.
bool enhanced_graphics_available() {
    return g && g->render.enhanced_graphics_available();
}

bool bounced_light_available() {
    return g && g->render.bounced_light_available();
}

namespace {

// The time spent writing shots, until take_shot_time asks (both on the window's thread).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the frame loop's free functions carry no state pointer (11.4)
std::chrono::steady_clock::duration g_shot_time{};

// Writes the frame `output` showed as a shot PNG (`between_index`: its number after the tick's
// first frame), and counts the time it took into the shots' time.
void write_shot(const FramePresentation& output, int between_index) {
    const bool first = output.first;
    const unsigned shown = output.shown;
    const int width = output.width;
    const int height = output.height;
    const auto writing = std::chrono::steady_clock::now();

    // A frame between ticks adds its number after the tick's; an enhanced frame says so.
    const std::string path = shots().prefix + std::to_string(output.tick)
                             + (first ? std::string() : "_b" + std::to_string(between_index))
                             + (output.enhanced_graphics ? "_enhanced" : "") + ".png";
    // As the screen shows it: the frame's alpha is what the GS blends wrote, not a picture's
    // coverage, and a viewer that shows it draws the sky full of the effects' blotches.
    std::vector<std::uint8_t> pixels;

    // run_graphics runs this on the graphics thread and returns after it; `pixels` outlives it.
    run_graphics([&] { pixels = renderer::read_rgba(shown, width, height); }, output.source_frame);

    // Every fourth byte, from byte 3, is a pixel's alpha, set opaque.
    for (std::size_t i = 3; i < pixels.size(); i += 4) {
        pixels[i] = 0xFF;
    }

    scene::write_png_later(
        path,
        width,
        height,
        std::move(pixels),
        std::format("frame {} written to {}", output.tick, path)
    );
    g_shot_time += std::chrono::steady_clock::now() - writing;
}

// Writes a requested capture only after the submitted frame is complete.
void capture_frame(const FramePresentation& output) {
    const bool first = output.first;

    // OPENRAC_SHOT=FRAME:FILE.png writes that frame (for checking without looking at the screen);
    // OPENRAC_SHOT_BETWEEN also writes the frames drawn between ticks (FILE<frame>_b<n>.png).
    static const bool& shot_between =
        stats::probe("OPENRAC_SHOT_BETWEEN", "OPENRAC_SHOT also writes the frames between ticks");
    static int between_index = 0;

    // The first frame of a tick is frame 0 of it; each later one counts up.
    between_index = first ? 0 : between_index + 1;
    // With one frame a tick (OPENRAC_UNCAPPED, OPENRAC_NO_BLEND, which scripted runs often set) no
    // frame is drawn between ticks, so there is none to write: said once, not left to guess.
    static bool told_none_between = false;

    // The warning comes once, the first time shots between ticks are asked for with none to write.
    if (shot_between && !told_none_between && one_frame_a_tick()) {
        told_none_between = true;
        log::warn(
            "OPENRAC_SHOT_BETWEEN: no frames between ticks to write while OPENRAC_UNCAPPED or "
            "OPENRAC_NO_BLEND is set (one frame a tick); run in real time with a frame rate above "
            "Original"
        );
    }

    // OPENRAC_SHOT_FROM=FRAME: no shots before that frame.
    static const std::uint64_t shot_from = env_frame(env::Var::ShotFrom).value_or(0);

    // A tick's first frame, or any frame when shots between ticks are on, from the first frame
    // wanted.
    if ((first || shot_between) && shots().due(output.tick) && output.tick >= shot_from) {
        write_shot(output, between_index);
    }
}

// Reports the diagnostic's blocking measurements after presentation.
void report_frame_cost(const FramePresentation& output) {
    const int width = output.width;
    const int height = output.height;

    // Only with OPENRAC_FRAME_COST set; the frame's show time ends here.
    if (g_frame_cost.on) {
        g_frame_cost.lap(g_frame_cost.show);

        // Every `every` frames, one log line of averages, in milliseconds (0.001 turns the count
        // into ms per second).
        if (++g_frame_cost.frames >= g_frame_cost.every) {
            const double n = g_frame_cost.frames * 0.001;

            const renderer::FrameStats stats =
                // Without a renderer there are no draw counts to show.
                g->render.renderer ? g->render.renderer->last_stats() : renderer::FrameStats{};
            log::info(
                "cost tick {}: {:.3f} ms a frame over {} frames (scene {:.3f}, submit {:.3f}, "
                "gpu {:.3f}, show {:.3f}); {} draw calls, {} triangles, frame {}x{} x{}",
                g->kept->frame,
                (g_frame_cost.scene + g_frame_cost.submit + g_frame_cost.gpu + g_frame_cost.show)
                    / n,
                g_frame_cost.frames,
                g_frame_cost.scene / n,
                g_frame_cost.submit / n,
                g_frame_cost.gpu / n,
                g_frame_cost.show / n,
                stats.draw_calls,
                stats.triangles,
                width,
                height,
                g->render.frame.samples()
            );
            g_frame_cost.frames = 0;
            g_frame_cost.scene = g_frame_cost.submit = g_frame_cost.gpu = g_frame_cost.show = 0.0;
        }
    }
}

// Why a move of `step` in a tick is drawn part way or where the tick left it (geometry.h kept_pace):
// "near" (within `limit`), "pace" (farther, but at the pace of the tick before), "off-pace" (farther,
// and `miss` units off that pace) or "no-pace" (farther, with no tick before to keep pace with).
const char* motion_reason(
    const renderer::Vec3& step, float limit_squared, const renderer::Vec3* pace, float& miss
) {
    miss = 0.0f;

    // A move within the limit is near enough to blend.
    if (renderer::dot(step, step) <= limit_squared) {
        return "near";
    }

    // Farther, with no move the tick before to compare with.
    if (pace == nullptr) {
        return "no-pace";
    }

    const renderer::Vec3 off{step[0] - (*pace)[0], step[1] - (*pace)[1], step[2] - (*pace)[2]};

    miss = std::sqrt(renderer::dot(off, off));

    // A move within the limit of the tick before's pace keeps that pace.
    return miss * miss <= limit_squared ? "pace" : "off-pace";
}

// OPENRAC_MOTION_LOG (log_motion, note_between).
bool motion_log_on() {
    static const bool& on = stats::probe(
        "OPENRAC_MOTION_LOG",
        "each frame drawn: tick, alpha, frame time, and whether the eye and the fastest moby were "
        "drawn part way or snapped (and why), in the log"
    );

    return on;
}

// Why between() last drew no frame (OPENRAC_MOTION_LOG, note_between).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the frame loop's free functions carry no state pointer (11.4)
std::string g_between_stop;

// Returns the motion log's words for the eye of `k` drawn `t` of the way between ticks: blended
// or snapped, and why.
std::string eye_motion(const Kept& k, float t) {
    std::string eye = "eye none";

    // A kept tick with a camera describes the eye; otherwise "eye none".
    if (k.has_state) {
        const auto& p1 = k.state.camera_position;

        // At the tick, or with no tick before, the eye is drawn where the tick has it.
        if (!k.has_prev_state || t >= 1.0f) {
            eye = std::format(
                "eye snap {} at ({:.2f} {:.2f} {:.2f})",
                // Which of the two the snap is.
                k.has_prev_state ? "tick" : "no-prev",
                p1[0],
                p1[1],
                p1[2]
            );
        } else {
            const auto& p0 = k.prev_state.camera_position;
            const renderer::Vec3 step{p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
            const renderer::Vec3* pace = camera_pace(k);
            float miss = 0.0f;
            // 64 is the camera's limit, 8 units squared, and 0.7 its turn's cosine limit
            // (geometry.h blend_pose).
            const char* why = motion_reason(step, 64.0f, pace, miss);
            const float turn = renderer::dot(k.prev_state.forward, k.state.forward);
            const bool cut = turn < 0.7f;

            // The eye blends when it did not cut and kept its place or pace.
            const bool blended =
                !cut && (std::string_view(why) == "near" || std::string_view(why) == "pace");
            const host::GameState drawn = blend_camera(k.prev_state, k.state, t, pace);

            eye = std::format(
                "eye {} {} step {:.2f} miss {:.2f} at ({:.2f} {:.2f} {:.2f})",
                // What the frame did with the eye, and why.
                blended ? "blend" : "snap",
                cut ? "cut" : why,
                std::sqrt(renderer::dot(step, step)),
                miss,
                drawn.camera_position[0],
                drawn.camera_position[1],
                drawn.camera_position[2]
            );
        }
    }

    return eye;
}

// The drawn moby of a tick that moved farthest into it: its index in the live list and its move,
// squared; none known when no drawn moby had a place last tick.
struct FarthestMoby {
    float farthest = -1.0f;  // The move, squared; -1 for none.
    std::size_t which = 0;   // Its index in the tick's live list.
    bool known = false;      // A moby with a place last tick was found.
};

// Returns the drawn moby of `k` that moved farthest into its tick.
FarthestMoby farthest_moby(const Kept& k) {
    // The moby that moved farthest into this tick.
    FarthestMoby found;

    // Each drawn moby with a place last tick.
    for (std::size_t i = 0; i < k.live.size() && i < k.addresses.size(); ++i) {
        const auto before = k.prev_matrices.find(k.addresses[i]);

        // A moby new this tick has no move to measure.
        if (before == k.prev_matrices.end()) {
            continue;
        }

        const auto& m0 = before->second;
        const auto& m1 = k.live[i].matrix;
        const renderer::Vec3 step{m1[12] - m0[12], m1[13] - m0[13], m1[14] - m0[14]};
        const float d = renderer::dot(step, step);

        // The farthest move so far, squared, wins.
        if (d > found.farthest) {
            found.farthest = d;
            found.which = i;
            found.known = true;
        }
    }

    return found;
}

// How many drawn mobys of a tick were drawn where the tick left them, and how many were new.
struct SnappedMobys {
    int snapped = 0;  // Moved off their pace, or with no pace.
    int fresh = 0;    // New this tick: no place last tick.
};

// Returns how many of the drawn mobys of `k` snapped and how many were new.
SnappedMobys count_snapped(const Kept& k) {
    // Every moby: how many were drawn where the tick left them (moved off their pace, or no pace).
    SnappedMobys counted;

    // Each drawn moby, counted as new or snapped.
    for (std::size_t i = 0; i < k.live.size() && i < k.addresses.size(); ++i) {
        const auto before = k.prev_matrices.find(k.addresses[i]);

        // A moby new this tick counts as fresh.
        if (before == k.prev_matrices.end()) {
            ++counted.fresh;
            continue;
        }

        const auto& m0 = before->second;
        const auto& m1 = k.live[i].matrix;
        const renderer::Vec3 step{m1[12] - m0[12], m1[13] - m0[13], m1[14] - m0[14]};
        float miss = 0.0f;
        // 16 is a moby's limit, 4 units squared (geometry.cpp kMobyStepSquared).
        const std::string_view why = motion_reason(step, 16.0f, moby_pace(k, k.addresses[i]), miss);

        // A move off its pace, or with none known, counts as snapped.
        counted.snapped += why != "near" && why != "pace" ? 1 : 0;
    }

    return counted;
}

// Returns the motion log's words for the mobys of `k` drawn `t` of the way between ticks: the one
// that moved farthest, blended or snapped, and how many snapped or were new.
std::string moby_motion(const Kept& k, float t) {
    const FarthestMoby far = farthest_moby(k);
    const SnappedMobys counted = count_snapped(k);

    // The farthest-moving moby gets a line of its own.
    if (far.known) {
        const std::uint32_t address = k.addresses[far.which];
        const auto& m0 = k.prev_matrices.at(address);
        const auto& m1 = k.live[far.which].matrix;
        const renderer::Vec3 step{m1[12] - m0[12], m1[13] - m0[13], m1[14] - m0[14]};
        const renderer::Vec3* pace = moby_pace(k, address);
        float miss = 0.0f;
        // 16 is a moby's limit, 4 units squared (geometry.cpp kMobyStepSquared).
        const char* why = motion_reason(step, 16.0f, pace, miss);

        // The moby blends between ticks when it kept its place or pace.
        const bool blended =
            t < 1.0f && (std::string_view(why) == "near" || std::string_view(why) == "pace");
        // Between ticks the moby is drawn part way; at the tick, where it is.
        const renderer::Mat4 drawn = t < 1.0f ? blend_matrix(m0, m1, t, pace) : m1;

        return std::format(
            "moby {:#x} of {} ({} snapped, {} new) {} {} step {:.2f} miss {:.2f} at ({:.2f} {:.2f} "
            "{:.2f})",
            address,
            k.live.size(),
            counted.snapped,
            counted.fresh,
            blended ? "blend" : "snap",
            t >= 1.0f ? "tick" : why,
            std::sqrt(far.farthest),
            miss,
            drawn[12],
            drawn[13],
            drawn[14]
        );
    }

    // Mobys drawn but none with a place last tick get a line saying so.
    if (!k.live.empty()) {
        return std::format("moby new ({} live, none with a last place)", k.live.size());
    }

    return "moby none";
}

// Returns the biggest effect quad of `k` by its diagonal, none without quads; `biggest` gets its
// diagonal, squared (-1 for none).
const renderer::EffectQuad* biggest_quad(const Kept& k, float& biggest) {
    biggest = -1.0f;
    const renderer::EffectQuad* q = nullptr;

    // Each quad's size is its diagonal from corner 0 to corner 3, squared.
    for (const renderer::EffectQuad& e : k.effects) {
        const float dx = e.corner[0][0] - e.corner[3][0];
        const float dy = e.corner[0][1] - e.corner[3][1];
        const float dz = e.corner[0][2] - e.corner[3][2];
        const float d = dx * dx + dy * dy + dz * dz;

        // The biggest so far wins.
        if (d > biggest) {
            biggest = d;
            q = &e;
        }
    }

    return q;
}

// Returns the motion log's words for the unowned puff of `k` (a trail's or a particle's) that
// moved farthest in the tick and is still drawn part way, drawn `t` of the way between ticks.
std::string puff_motion(const Kept& k, float t) {
    // A puff of a trail or a particle (an id of its own, no owner) that moved farthest in
    // the tick and is still drawn part way, drawn as set_effect_quads draws it (blend_effect_quad): where its middle is.
    std::string puff = "puff none";
    float farthest_puff = -1.0f;

    // Each unowned puff with an id and corners last tick is a candidate.
    for (const renderer::EffectQuad& e : k.effects) {
        // Only unowned quads with an id have last corners of their own.
        const auto last = e.id != 0 && e.parent == 0 && e.attachment == 0
                              ? k.prev_effect_corners.find(e.id)
                              : k.prev_effect_corners.end();

        // A puff with no last corners is drawn where it is.
        if (last == k.prev_effect_corners.end()) {
            continue;
        }

        float d = 0.0f;

        // The move of its middle (half of corners 0 plus 3) along each axis.
        for (int i = 0; i < 3; ++i) {
            const float m =
                (e.corner[0][i] + e.corner[3][i] - last->second[0][i] - last->second[3][i]) * 0.5f;
            d += m * m;
        }

        // A slot used again by a new puff is drawn whole (kMaximumEffectStep, 4 units).
        if (d > farthest_puff && d < 16.0f) {
            farthest_puff = d;
            renderer::EffectQuad drawn = e;

            // Between ticks the puff is drawn part way, as the frame draws it.
            if (t < 1.0f) {
                blend_effect_quad(drawn, last->second, t);
            }

            puff = std::format(
                "puff {:#x} step {:.2f} at ({:.2f} {:.2f} {:.2f})",
                e.id,
                std::sqrt(d),
                (drawn.corner[0][0] + drawn.corner[3][0]) * 0.5f,
                (drawn.corner[0][1] + drawn.corner[3][1]) * 0.5f,
                (drawn.corner[0][2] + drawn.corner[3][2]) * 0.5f
            );
        }
    }

    return puff;
}

// How many effect quads of a tick have an id, corners last tick, and an owner.
struct QuadCounts {
    int with_id = 0;    // Quads with an id.
    int with_prev = 0;  // Of those, quads with corners last tick.
    int owned = 0;      // Quads with a parent or an attachment.
};

// Returns how many effect quads of `k` have an id, corners last tick, and an owner.
QuadCounts count_quads(const Kept& k) {
    QuadCounts counts;

    // Count the quads with an id, with corners last tick, and with an owner.
    for (const renderer::EffectQuad& e : k.effects) {
        counts.with_id += e.id != 0 ? 1 : 0;
        counts.with_prev += e.id != 0 && k.prev_effect_corners.contains(e.id) ? 1 : 0;
        counts.owned += e.parent != 0 || e.attachment != 0 ? 1 : 0;
    }

    return counts;
}

// Returns the word for how the biggest quad is drawn: blended with last corners (`known`), else
// snapped, by whether it has an id (`id`).
const char* quad_blend_word(bool known, std::uint32_t id) {
    // A quad with last corners blends.
    if (known) {
        return "blend";
    }

    // One without, by whether it has an id.
    return id == 0 ? "snap no-id" : "snap new";
}

// Returns the motion log's words for the effect quads of `k` drawn `t` of the way between ticks:
// the farthest puff, the counts, and the largest quad (the flight's planet, its world quad): its
// id, owner, whether the last tick had it (drawn part way) and where its middle is drawn.
std::string quad_motion(const Kept& k, float t) {
    float biggest = -1.0f;
    const renderer::EffectQuad* q = biggest_quad(k, biggest);

    // A tick without effect quads has none to describe.
    if (q == nullptr) {
        return "quad none";
    }

    const auto before =
        // A quad with no id has no last corners to look up.
        q->id != 0 ? k.prev_effect_corners.find(q->id) : k.prev_effect_corners.end();
    const bool known = before != k.prev_effect_corners.end();
    float mid[3] = {0, 0, 0};
    float was[3] = {0, 0, 0};

    // Its middle, the average of its four corners, now and last tick.
    for (int c = 0; c < 4; ++c) {
        // Each of the three coordinates.
        for (int i = 0; i < 3; ++i) {
            mid[i] += q->corner[c][i] / 4.0f;
            was[i] += known ? before->second[c][i] / 4.0f : q->corner[c][i] / 4.0f;
        }
    }

    // The quad moves part way only between ticks, and only with corners from last tick.
    const float tt = known && t < 1.0f ? t : 1.0f;
    const QuadCounts counts = count_quads(k);
    const std::string puff = puff_motion(k, t);

    return std::format(
        "{}; quads {} ({} with an id, {} of them in the last tick, {} owned); biggest id "
        "{:#x} parent {:#x} {} size {:.1f} step {:.2f} at ({:.2f} {:.2f} "
        "{:.2f})",
        puff,
        k.effects.size(),
        counts.with_id,
        counts.with_prev,
        counts.owned,
        q->id,
        q->parent,
        quad_blend_word(known, q->id),
        std::sqrt(biggest),
        std::sqrt(
            (mid[0] - was[0]) * (mid[0] - was[0]) + (mid[1] - was[1]) * (mid[1] - was[1])
            + (mid[2] - was[2]) * (mid[2] - was[2])
        ),
        was[0] + (mid[0] - was[0]) * tt,
        was[1] + (mid[1] - was[1]) * tt,
        was[2] + (mid[2] - was[2]) * tt
    );
}

// Returns the motion log's words for the sky's shells of `k`: the most any turned in the tick
// (degrees, its X axis), and whether a frame `t` of the way between ticks turns them part way
// (blend_turning) or shows the tick's.
std::string sky_motion(const Kept& k, float t) {
    // A tick without sky shells has no turn to describe.
    if (k.sky_shell_mask == 0) {
        return "sky none";
    }

    float most = -1.0f;

    // Each shell drawn on both ticks.
    for (std::size_t i = 0; i < k.sky_shells.size(); ++i) {
        // Bit i of each mask says shell i is drawn on that tick.
        if ((k.sky_shell_mask & k.prev_sky_shell_mask & (1u << i)) == 0) {
            continue;
        }

        const auto& a = k.prev_sky_shells[i];
        const auto& b = k.sky_shells[i];
        const float la = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        const float lb = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);

        // A shell with a zero axis has no angle to measure.
        if (la > 0.0f && lb > 0.0f) {
            const float c = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb);

            // 57.29578 turns radians to degrees.
            most = std::max(most, std::acos(std::clamp(c, -1.0f, 1.0f)) * 57.29578f);
        }
    }

    // With no shell on both ticks there is no turn; else the turn, and whether this frame
    // blends it (45.57 degrees is acos 0.7).
    return most < 0.0f ? std::format("sky {:#x} snap no-prev", k.sky_shell_mask)
                       : std::format(
                             "sky {:#x} {} turn {:.3f} deg",
                             k.sky_shell_mask,
                             t < 1.0f && most < 45.57f ? "blend" : "snap",
                             most
                         );
}

// OPENRAC_MOTION_LOG: each frame drawn, the tick it is drawn from, how far between ticks, the time
// since the frame before and what it cost, then the eye and the fastest moby of the tick (the ship
// in a flight): each drawn part way ("blend") or where the tick left it ("snap") and why
// (motion_reason; "cut" a turn too far, "new" no last place), its move in the tick and where it is
// drawn. Frames whose drawn places repeat or jump show stepping; long frame times, real drops.
void log_motion(const FramePresentation& output) {
    // Only with OPENRAC_MOTION_LOG, and with a kept tick to describe.
    if (!motion_log_on() || !g || !g->kept) {
        return;
    }

    const Kept& k = *g->kept;
    static std::chrono::steady_clock::time_point last{};

    const double since =
        // The first frame logged has no frame before it.
        last.time_since_epoch().count() == 0
            ? 0.0
            : std::chrono::duration<double, std::milli>(output.started - last).count();
    last = output.started;
    const float t = output.alpha;

    const std::string eye = eye_motion(k, t);
    const std::string moby = moby_motion(k, t);
    const std::string quad = quad_motion(k, t);
    const std::string sky = sky_motion(k, t);

    log::info(
        "motion tick {} alpha {:.3f} {} dt {:.2f} ms cost {:.2f} ms period {:.2f} ms level {} | {} "
        "| "
        "{} | {} | {}",
        k.frame,
        t,
        output.first ? "tick" : "between",
        since,
        pacing.cost * 1000.0,
        pacing.period.count() * 1000.0,
        k.level,
        eye,
        moby,
        sky,
        quad
    );
}

// Logs the submitted interpolation fraction using window-thread pacing state.
void log_pacing(const FramePresentation& output) {
    // OPENRAC_PACING: each frame shown, when (ms), how far between ticks, the refresh interval.
    static const bool& pacing_log =
        stats::probe("OPENRAC_PACING", "each frame shown and when, in the log");

    // Only with OPENRAC_PACING set.
    if (pacing_log) {
        static const auto t0 = output.started;

        log::info(
            "pace {} {:.2f} ms alpha {:.3f} {} refresh {:.2f} ms cost {:.2f} ms",
            g->kept->frame,
            std::chrono::duration<double, std::milli>(output.started - t0).count(),
            output.alpha,
            output.first ? "tick" : "between",
            pacing.interval * 1000.0,
            pacing.cost * 1000.0
        );
    }
}

// Returns the render thread's worker, made on first use.
RenderWorker& graphics_worker() {
    // The first call makes the worker and says so in the log.
    if (!g->render_worker) {
        g->render_worker = std::make_unique<RenderWorker>();
        log::info(
            "Vulkan rendering and presentation on a dedicated thread; one snapshot in flight"
        );
    }

    return *g->render_worker;
}

// Waits for the render thread's job, pumping the window's events every 50 ms meanwhile.
void wait_for_graphics(RenderWorker& worker) {
    // The window stays responsive while the worker finishes; the wait ends when the job is done.
    while (!worker.ready_until(std::chrono::steady_clock::now() + std::chrono::milliseconds(50))) {
        platform::pump_events();
    }
}

// Returns what the debug overlay needs about the frame `output` shows, as it was presented.
debug_overlay::Shown overlay_shown(const FramePresentation& output) {
    const Box box = output.box;

    return {
        .window = g->window->sdl(),
        .window_width = output.window_width,
        .window_height = output.window_height,
        .box_x = box.x,
        .box_y = box.y,
        .box_width = box.width,
        .box_height = box.height,
        .renderer = g->render.renderer.get(),
        .camera = &output.camera,
        .frame_width = g->render.frame.width(),
        .frame_height = g->render.frame.height(),
        .last_world_width = g->render.last_world.width(),
        .last_world_height = g->render.last_world.height(),
        .vsync = g->swap != platform::SwapInterval::Immediate,
        .interpolating = interpolating(),
        .refresh_interval = pacing.interval,
        .cost = pacing.cost,
        .tick_period = pacing.period.count(),
        .picker = &g->picker,
        .picker_level = &g->render.level,
        .picker_live = output.picker_live,
        .picker_palette = output.picker_palette,
        .picker_level_number = output.picker_level,
        .picker_tick = output.tick,
        .picker_layers = output.picker_layers,
        .freecam = output.freecam,
        .camera_level = output.camera_level,
        .enhanced_graphics = output.enhanced_graphics,
        .default_light_directions = output.default_light_directions,
        .default_light_colours = output.default_light_colours,
    };
}

// Returns whether the render thread may present `output` itself, with no debug drawing that needs
// the game's thread.
bool can_present_on_worker(
    [[maybe_unused]] const FramePresentation& output, [[maybe_unused]] bool views_begun
) {
#if defined(OPENRAC_IOS)
    // Recovering an iOS Vulkan surface requires the window thread after the frame records.
    return false;
#else
    // Overlay callbacks run on the game thread after the rendered camera is known.
    return !views_begun && !g_held && !output.measure_cost && !g->movie_playing
           && output.window_width > 0 && output.window_height > 0
           && !mods::overlay_wanted(output.overlay_phase) && !debug_menu::is_open()
           && !mod_menu::is_open() && !g->input.touch_pad().visible()
           && !debug_overlay::drawer_available() && shots().every == 0
           && !env::flag(env::Var::ShotBetween)
           && !debug_overlay::needs_present(g->window->sdl(), output.debug_draw_data.get());
#endif
}

// Draws the frame counter over the frame `output` shows, at `place`, unless `mode` turns it off.
void draw_frame_counter(
    const FramePresentation& output, settings::FrameCounter mode, settings::FrameCounterPlace place
) {
    // The player can turn the counter off.
    if (mode != settings::FrameCounter::Off) {
        const ui_colors::Colors& colors = ui_colors::launcher();

        renderer::ui::fps_counter::draw(
            output.shown, output.width, output.height, colors.amber, colors.ink_deep, place
        );
    }
}

// Presents `output` on the render thread: the frame counter, the frame scaled to the window, the
// debug overlay's lists, and the swap.
void present_on_worker(
    FramePresentation& output,
    platform::Window& window,
    settings::FrameCounter frame_counter,
    settings::FrameCounterPlace frame_counter_place
) {
    const stats::Scope scope("worker presentation");

    draw_frame_counter(output, frame_counter, frame_counter_place);
    slow_frame();
    present(
        output.shown,
        output.width,
        output.height,
        {output.box, output.window_width, output.window_height, output.blurred_bars},
        false
    );

    // Debug lists prepared on the game's thread go over the frame before the swap.
    if (output.debug_draw_data) {
        debug_overlay::draw_prepared(output.debug_draw_data.get());
    }

    const auto started = std::chrono::steady_clock::now();

    window.swap(output.window_width, output.window_height);
    output.worker_swap = FramePresentation::SwapTimes{started, std::chrono::steady_clock::now()};
}

// One frame's job on the render thread: renders the captured scene and, when the worker may,
// presents it. Holds its own copies of what it needs and a shared hold on the scene.
struct FrameJob {
    SceneRenderState* owner;                    // The frontend's render state; outlives the job.
    platform::Window* window;                   // The game's window; outlives the job.
    std::shared_ptr<const Kept> scene;          // The captured scene the job draws.
    settings::Settings graphics;                // The settings when the frame was queued.
    std::shared_ptr<FramePresentation> output;  // What the frame drew, shared with its presenter.
    bool worker_presents = false;               // The worker presents the frame too.
    bool views_begun = false;                   // The caller already began a mod's views.

    // Runs the job on the render thread.
    void operator()() const {
        // The render thread's share of the frame, for the system's CPU clocks.
        const auto job_started = std::chrono::steady_clock::now();

        platform::add_this_thread();
        renderer::g_dump_draws = output->dump_draws;
        render_scene(*owner, *scene, graphics, *output, views_begun);
        sampler::note_thread("render");
        {
            const stats::Scope slow("simulated slow cpu");
            slow_cpu::pad();
        }

        // A frame the worker may present is presented in the same job.
        if (worker_presents) {
            present_on_worker(*output, *window, graphics.show_fps, graphics.fps_place);
        }

        // With the worker's swap, the job's work ended where the swap started.
        const auto work_finished =
            output->worker_swap ? output->worker_swap->started : std::chrono::steady_clock::now();
        platform::render_work_done(
            std::chrono::duration<double>(work_finished - job_started).count()
        );
    }
};

// Pins the immutable captured scene and transfers graphics ownership to its persistent worker.
void queue_frame(const std::shared_ptr<FramePresentation>& output, bool views_begun) {
    auto& worker = graphics_worker();

    // Without a mod's views, the debug overlay is prepared now, from the camera last presented.
    if (!views_begun) {
        auto overlay = overlay_shown(*output);

        // Only a free camera that was presented is passed on.
        overlay.camera = g->presented_free_camera ? &*g->presented_free_camera : nullptr;
        overlay.freecam = g->presented_free_camera.has_value();
        output->debug_draw_data = debug_overlay::prepare(overlay);
    }

    const bool worker_presents = can_present_on_worker(*output, views_begun);

    // A frame the worker presents does not pass through the window thread's touch pad drawing.
    if (worker_presents) {
        // Update the hidden pad's input and layout on the window thread. A visible pad uses
        // the presentation path that can draw it over the completed scene.
        draw_touch_pad(output->window_width, output->window_height);
    }

    const auto snapshot_started = std::chrono::steady_clock::now();

    // The worker runs this on the render thread, once; it holds its own copies and a shared hold on
    // the scene.
    std::function<void()> job = FrameJob{
        &g->render,
        g->window.get(),
        std::shared_ptr<const Kept>(g->kept),
        settings::get(),
        output,
        worker_presents,
        views_begun
    };
    stats::gauge(
        "render snapshot ms",
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - snapshot_started
        )
            .count()
    );
    g->pending_frame = output;
    output->profile = stats::take_frame();
    std::string error;

    // A worker that refuses the job leaves the frame unsent and rendering failed.
    if (!worker.submit(
            std::move(job),
            error,
            output->source_frame,
            std::source_location::current(),
            &output->profile
        )) {
        stats::restore_frame(output->profile);
        g->pending_frame.reset();
        g->render_failed = true;
        log::error("render thread: {}", error);
    }
}

// Puts the draw logging switch back as it was when the frame is done.
struct RestoreDrawDump {
    // The switch as it was before this frame.
    bool previous = renderer::g_dump_draws;

    RestoreDrawDump() = default;
    RestoreDrawDump(const RestoreDrawDump&) = delete;
    RestoreDrawDump& operator=(const RestoreDrawDump&) = delete;

    ~RestoreDrawDump() { renderer::g_dump_draws = previous; }
};

// Draws the window thread's own parts of a frame over the frame `output` shows: the mods' overlay,
// the debug and mod menus and the frame counter.
void draw_window_ui(const FramePresentation& output) {
    const unsigned shown = output.shown;
    const int width = output.width;
    const int height = output.height;
    const float aspect = output.aspect;
    // The window thread's own parts of a frame, measured apart (performance captures).
    const stats::Scope menus("menus");

    mod_overlay::draw(
        output.camera,
        output.has_camera,
        output.world_under_menu,
        output.overlay_phase,
        shown,
        width,
        height,
        aspect
    );
    debug_menu::draw(shown, width, height);
    // Photo mode's picture has no frame counter over it.
    const settings::FrameCounter show_fps =
        debug_overlay::photo_mode_on() ? settings::FrameCounter::Off : settings::get().show_fps;
    run_graphics(
        [&] {
            mod_menu::draw(shown, width, height);
            draw_frame_counter(output, show_fps, settings::get().fps_place);
        },
        output.source_frame
    );
}

// Draws the debug overlay now when the frame has no prepared lists; with them, draws a pending
// screenshot of them. Returns the prepared lists the swap still draws, or none.
const ImDrawData* draw_debug_overlay(const FramePresentation& output) {
    const auto overlay_state = overlay_shown(output);
    const ImDrawData* overlay = output.debug_draw_data.get();

    // With no prepared lists, the debug overlay draws now; with them, a screenshot of them may be
    // due.
    if (!overlay) {
        debug_overlay::draw(overlay_state);
    } else {
        stats::lap("present");

        // A screenshot waiting for the prepared lists draws them now, so the swap does not draw
        // them again.
        if (debug_overlay::prepared_screenshot_pending()) {
            run_graphics([overlay] { debug_overlay::draw_prepared(overlay); }, output.source_frame);
            debug_overlay::finish_prepared_screenshot(overlay_state);
            overlay = nullptr;
        }
    }

    return overlay;
}

// Orders the window-thread UI and render-thread presentation for a completed world snapshot.
void present_frame(FramePresentation& output) {
    const crash::BreadcrumbScope breadcrumbs(output.source_frame);

    // A between-tick job keeps draw logging suppressed through its later presentation too.
    const RestoreDrawDump restore_dump;

    renderer::g_dump_draws = output.dump_draws;
    // What is shown: the frame with one sample a pixel (a multisampled one is resolved here, once),
    // with the port's own overlays over it.
    const unsigned shown = output.shown;
    const int width = output.width;
    const int height = output.height;
    const int window_width = output.window_width;
    const int window_height = output.window_height;
    const PicturePlace place{output.box, window_width, window_height, output.blurred_bars};
    const auto resumed = std::chrono::steady_clock::now();
    const auto started = output.started + (resumed - output.finished);

    g_frame_cost.scene += output.scene_seconds;
    g_frame_cost.submit += output.record_seconds;
    g_frame_cost.gpu += output.gpu_seconds;
    g_frame_cost.mark = resumed;
    draw_window_ui(output);
    {
        const stats::Scope capture("capture");
        capture_frame(output);
        slow_frame();
    }
    crash::breadcrumb(crash::BreadcrumbThread::Main, "presenting frame", output.source_frame);
    run_graphics([=] { present(shown, width, height, place, false); }, output.source_frame);

    // Photo mode's picture has no on-screen pad over it.
    if (!debug_overlay::photo_mode_on()) {
        const stats::Scope touch("touch pad");

        draw_touch_pad(window_width, window_height);
    }

    const ImDrawData* overlay = draw_debug_overlay(output);

    // A free camera that was shown is kept for the next queued frame's overlay.
    g->presented_free_camera = output.freecam ? std::optional(output.camera) : std::nullopt;
    const stats::Scope swap_scope("swap");

    swapped(started, output.source_frame, overlay);
    input_latency::shown(output.tick);  // [debug tools] OPENRAC_INPUT_LATENCY
    // A mod's views were submitted with the frame: the mod may hand them on (nothing without one).
    finish_views();
    report_frame_cost(output);
}

// Renders and presents the frame `output` on the window thread, as OpenGL contexts do.
void render_synchronously(FramePresentation& output) {
    crash::breadcrumb(
        crash::BreadcrumbThread::Main, "synchronous render started", output.source_frame
    );
    render_scene(g->render, *g->kept, settings::get(), output);
    crash::breadcrumb(
        crash::BreadcrumbThread::Main, "synchronous render finished", output.source_frame
    );
    present_frame(output);
}

// Pads the window thread's work since it last waited, as a simulated slow processor would.
void pad_slow_cpu() {
    // [debug tools] A simulated slow processor (common/slow_cpu.h): the window thread's work since
    // it last waited (the game's tick, the next frame's preparation, the frame it hands over),
    // padded before it waits for the render thread, as a slower processor would still be busy
    // while the render thread draws. Only charge this interval to the current frame when
    // there is no pending frame whose completion is about to be collected.
    std::optional<stats::Scope> slow;

    // With a frame pending, the padding belongs to that frame's wait, not this one.
    if (!render_pending()) {
        slow.emplace("simulated slow cpu");
    }

    slow_cpu::pad();
}

// Counts the swap of a finished frame the worker presented itself, or presents `output` here.
void present_finished(FramePresentation& output) {
    // A frame the worker presented itself only needs its swap counted; any other is presented here.
    if (output.worker_swap) {
        const auto& swap = *output.worker_swap;

        // A free camera that was shown is kept for the next queued frame's overlay.
        g->presented_free_camera = output.freecam ? std::optional(output.camera) : std::nullopt;
        measure_frame_work(output.started, swap.started);
        complete_swap(output.started, swap.started, swap, false);
        input_latency::shown(output.tick, swap.finished);
    } else {
        present_frame(output);
    }
}

// Sets how far between ticks the frame `output` is drawn when shown at `display`: a step's glide
// (begun on the step tick's `first` frame) decides it while one runs. Returns whether one runs.
bool set_frame_alpha(
    FramePresentation& output, bool first, std::chrono::steady_clock::time_point display
) {
    // With one frame a tick, the frame shows the tick itself.
    output.alpha = interpolating() ? alpha_at(display) : 1.0f;

    // The step tick's frame: its glide begins now, at the last tick's picture.
    if (first && g_glide_pending) {
        g_glide_pending = false;
        g_glide_start = output.started;
    }

    const std::optional<float> glide = glide_alpha(output.started);

    // A step's glide: the frames move from the last tick to the new one at its pace.
    if (glide) {
        output.alpha = *glide;
    }

    return glide.has_value();
}

// Sets the frame's camera turn, window and picture sizes, and the mods' drawing under the 2D,
// begins the debug overlay, and keeps the pacing's view of the frame shown at `display`
// (`first`: a tick's own frame; `glides`: a step's glide runs).
void set_frame_view(
    FramePresentation& output,
    bool first,
    std::chrono::steady_clock::time_point display,
    bool glides
) {
    // Not while the debug overlay holds the game or a step glides: no tick comes to correct the
    // guess.
    // A held game or a step's glide gets no camera turn.
    const CameraTurn turn =
        g_held || glides ? CameraTurn{} : latch_camera(*g->kept, output.alpha, display);
    output.latch_yaw = turn.yaw;
    output.latch_pivot = turn.pivot;
    output.latch_pitch = turn.pitch;
    g->window->drawable_size(output.window_width, output.window_height);
    output.aspect = picture_aspect(output.window_width, output.window_height);
    const PicturePlace place = picture_place(output.window_width, output.window_height);

    output.box = place.box;
    output.blurred_bars = place.blurred_bars;
    // The mods' drawing under the game's 2D (interface 1.41), here on the window thread where their
    // overlay callbacks run; the renderer draws it before the HUD (scene_frame.cpp).
    mod_overlay::record_under_hud(output.overlay_phase, output.aspect, output.under_hud);
    debug_overlay::begin(first, g_held, output.alpha, g->kept->frame);
    pacing.last_alpha = output.alpha;

    // A tick's own frame records when it is shown, for the pacing of the frames after it.
    if (first) {
        pacing.first_shown = std::clamp(
            std::chrono::duration<double>(display - pacing.tick).count(), 0.0, pacing.period.count()
        );
    }
}

// Begins the frame of the kept tick: when it starts, how far between ticks, the camera's turn and
// the window's size (`first`: the tick's own frame; `held`: a picture left standing over a load).
std::shared_ptr<FramePresentation> begin_frame(bool first, bool held) {
    auto output = std::make_shared<FramePresentation>();

    output->source_frame = static_cast<std::int64_t>(g->kept->frame);
    output->started = std::chrono::steady_clock::now();
    output->first = first;
    // The phase of the tick the frame is drawn from, not the game's now (a queued frame of play is
    // shown after the game opened a menu); none for a picture left standing over a load.
    output->overlay_phase = held ? 0u : g->kept->overlay_phase;
    output->camera_debug = debug_overlay::camera_debug_frame();

    // Photo mode's pose for Ratchet, over the kept scene's (only what is drawn).
    if (g->kept) {
        const auto& photo = output->camera_debug.photo;

        pose_hero(*g->kept, photo ? photo->pose : std::nullopt, output->camera_debug.seconds);
    }

    output->dump_draws = renderer::g_dump_draws;
    const auto display = next_display(output->started);
    const bool glides = set_frame_alpha(*output, first, display);

    set_frame_view(*output, first, display, glides);
    g_frame_cost.mark = output->started;
    output->measure_cost = g_frame_cost.on;
    log_pacing(*output);
    log_motion(*output);

    return output;
}

}  // namespace

void run_graphics(
    std::function<void()> job, std::int64_t frame, std::source_location submitted_at
) {
    // Vulkan's graphics work may belong to the render thread; OpenGL's runs here.
    if (gl::is_vulkan()) {
        run_vulkan_graphics(std::move(job), frame, submitted_at);
    } else {
        job();
    }
}

void run_vulkan_graphics(
    std::function<void()> job, std::int64_t frame, std::source_location submitted_at
) {
    // Without a separate render thread the job runs here.
    if (!separate_vulkan_thread()) {
        job();
        return;
    }

    auto& worker = graphics_worker();
    std::string error;
    auto profile = stats::take_frame();

    // A job the worker took is waited for, pumping events; a refused one leaves the profile as it
    // was.
    if (worker.submit(std::move(job), error, frame, submitted_at, &profile)) {
        wait_for_graphics(worker);
        const bool finished = worker.finish(error);

        stats::restore_frame(profile);
        stats::collect_gpu_results();

        // A job that finished leaves nothing to report.
        if (finished) {
            return;
        }
    } else {
        stats::restore_frame(profile);
    }

    // Movie and image callbacks can catch this before finish_render sees it.
    g->render_failed = true;
    throw std::runtime_error(error);
}

void swap_rendered_frame(std::int64_t frame) {
    swap_with_overlay(frame, nullptr);
}

#if defined(OPENRAC_IOS)
void drain_graphics_for_background() try {
    // No frontend, a failed renderer or no GL loaded leaves nothing to drain.
    if (!g || g->render_failed || gl::glFinish == nullptr) {
        return;
    }

    // Without a render thread, the work finishes on this thread.
    if (!gl::is_vulkan() || !separate_vulkan_thread()) {
        gl::glFinish();
        return;
    }

    // Keep this synchronous inside the UIKit notification. The worker finishes any outstanding
    // job first. Surface recovery on iOS runs on the game thread, so this wait needs no SDL pump.
    auto& worker = graphics_worker();
    std::string error;

    // A job the worker refuses or fails marks rendering failed.
    if (!worker.submit([] { gl::glFinish(); }, error) || !worker.finish(error)) {
        g->render_failed = true;
        log::error("cannot drain graphics for iOS backgrounding: {}", error);
    }
} catch (const std::exception& failure) {
    g->render_failed = true;
    log::error("cannot drain graphics for iOS backgrounding: {}", failure.what());
} catch (...) {
    g->render_failed = true;
    log::error("cannot drain graphics for iOS backgrounding: unknown exception");
}
#endif

bool render_pending() {
    return g && static_cast<bool>(g->pending_frame);
}

bool finish_render() try {
    pad_slow_cpu();

    // Synchronous frames and initialisation have no handoff to drain.
    if (!render_pending()) {
        return !g || !g->render_failed;
    }

    const auto started = std::chrono::steady_clock::now();
    wait_for_graphics(*g->render_worker);
    std::string error;
    const bool complete = g->render_worker->finish(error);
    auto output = std::move(g->pending_frame);
    stats::FrameBinding profile(output->profile);
    stats::collect_gpu_results();

    // A worker failure has already relinquished all graphics resources.
    if (!complete) {
        log::error("render thread: {}", error);
        g->render_failed = true;
        profile.complete();
        return false;
    }

    const std::chrono::duration<double> waited = std::chrono::steady_clock::now() - started;
    stats::gauge("render thread wait ms", waited.count() * 1000.0);
    platform::work_waited(waited.count());  // the render thread's work, reported as its own

    present_finished(*output);

    profile.complete();
    return true;
} catch (const std::exception& failure) {
    g->render_failed = true;
    log::error("cannot finish render: {}", failure.what());
    crash::report(failure.what(), crash::Kind::Exception);
    return false;
} catch (...) {
    g->render_failed = true;
    log::error("cannot finish render: unknown exception");
    crash::report("cannot finish render: unknown exception", crash::Kind::Exception);
    return false;
}

void draw_kept(bool first, bool held) try {
    // OPENRAC_NO_RENDER: the game ticks, but no frame is built, drawn or presented.
    static const bool no_render = env::flag(env::Var::NoRender);

    // With OPENRAC_NO_RENDER set, nothing is drawn.
    if (no_render) {
        return;
    }

    sampler::note_thread("window");  // [debug tools] sampled while a capture runs

    // One in-flight snapshot bounds both latency and ownership of the current scene (and the
    // simulated slow processor's share of the window thread is spent there).
    if (!finish_render()) {
        return;
    }

    // The frame's beginning, for the low-latency frames' sleep: a tick's frame, drawn as soon as
    // the tick's time and input are read, is not slept (between() sleeps the others). With the
    // render thread too: the window thread holds the graphics here (finish_render), and the job it
    // hands over is queued by its present_frame, after the next finish_render.
    if (settings::get().low_latency_frames) {
        g->window->latency_begin(std::exchange(g_latency_slept, 0.0));
    }

    const auto output = begin_frame(first, held);

    // OpenGL contexts retain the original window-thread path.
    if (!threaded_rendering()) {
        render_synchronously(*output);
        return;
    }

    const bool mod_views = views_wanted();

    // A mod's views begin before the frame is queued.
    if (mod_views) {
        begin_views();
    }

    queue_frame(output, mod_views);

    // A mod's views must finish before the next tick.
    if (mod_views) {
        // Complete the view callbacks before the next game tick can run mod code.
        [[maybe_unused]] const bool presented = finish_render();
    }

} catch (const std::exception& failure) {
    g->pending_frame.reset();
    g->render_failed = true;
    log::error("cannot prepare render snapshot: {}", failure.what());
    crash::report(failure.what(), crash::Kind::Exception);
} catch (...) {
    g->pending_frame.reset();
    g->render_failed = true;
    log::error("cannot prepare render snapshot: unknown exception");
    crash::report("cannot prepare render snapshot: unknown exception", crash::Kind::Exception);
}

// ---- Between ticks ----

void set_tick(
    std::chrono::steady_clock::time_point tick,
    std::chrono::duration<double> period,
    std::chrono::duration<double> late,
    std::chrono::duration<double> work
) {
    pacing.tick = tick;
    pacing.period = period;
    pacing.late = late;
    // The tick's work, held from falling faster than a tenth a tick (0.9 of the last).
    pacing.tick_work = std::max(work.count(), 0.9 * pacing.tick_work);
}

bool interpolating() {
    const settings::Settings& s = settings::get();

    // Off at the Original frame rate, for the development switches and without a window.
    if (one_frame_a_tick() || s.frame_rate == settings::FrameRate::Original || !g || !g->window) {
        return false;
    }

    // The player's vsync, not the swap's: the swap itself follows this answer (wanted_swap).
    const double rate = frame_pacing::limit(
        requested_cap(s),
        s.frame_rate == settings::FrameRate::Display,
        s.vsync != settings::VSync::Off,
        pacing.interval
    );

    return frame_pacing::frames_between_ticks(
        rate, pacing.period.count() > 0.0 ? 1.0 / pacing.period.count() : 0.0
    );
}

std::chrono::steady_clock::duration take_shot_time() {
    return std::exchange(g_shot_time, std::chrono::steady_clock::duration{});
}

bool wants_between() {
    // A skipped capture keeps the last complete picture for pause, but cannot interpolate a new tick.
    // Without a camera, only for a game whose menus are 2D alone (profile.h): there is nothing to
    // move between the ticks, and the frames are the tick's picture shown at the player's rate.
    return interpolating() && g->kept->frame + 1 == g->index && g->kept->has_state
           && (g->kept->has_camera || g->render.profile->frames_between_without_camera());
}

namespace {

// With the motion log on, says why between() drew no frame for the refresh at `display`: it is
// past `limit`; the times in milliseconds from the kept tick (`now`, `next_tick`, the last swap).
void note_past_limit(
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point display,
    std::chrono::steady_clock::time_point next_tick,
    std::chrono::steady_clock::time_point limit
) {
    // The motion log says where the frame stopped, in milliseconds from the tick.
    if (motion_log_on()) {
        const auto ms = [](std::chrono::steady_clock::duration d) {
            return std::chrono::duration<double, std::milli>(d).count();
        };
        g_between_stop = std::format(
            "display past the limit (from the tick: now {:.2f} ms, display {:.2f} ms, next "
            "tick "
            "{:.2f} ms, limit {:.2f} ms, last swap {:.2f} ms, interval {:.2f} ms)",
            ms(now - pacing.tick),
            ms(display - pacing.tick),
            ms(next_tick - pacing.tick),
            ms(limit - pacing.tick),
            ms(pacing.last_swap - pacing.tick),
            pacing.interval * 1000.0
        );
    }
}

// Waits for the frame cap's time when it is after `now` (then moved to the end of the wait).
// Returns false when the frame is not due before `next_tick`.
bool wait_for_cap(
    std::chrono::steady_clock::time_point next_tick, std::chrono::steady_clock::time_point& now
) {
    // The frame cap: a frame not due before the next tick is left to after it; one due sooner is
    // waited for here, to its time.
    if (const auto start = cap_start_time(); now < start) {
        // A frame due no sooner than the tick is left to after it.
        if (start >= next_tick) {
            g_between_stop = "frame cap past the tick";
            return false;
        }

        precise_wait::until(start);
        platform::work_resumed();
        now = std::chrono::steady_clock::now();
    }

    return true;
}

// Sleeps for the low-latency frames, never past `next_tick`, and moves `now` to the end of the
// sleep. Returns the time slept, in seconds; nothing without them.
double sleep_for_latency(
    std::chrono::steady_clock::time_point next_tick, std::chrono::steady_clock::time_point& now
) {
    // Low-latency frames: the frame begins as late as lets it be queued as soon as the graphics card
    // is free for it, so that what it draws for and the input it reads are as fresh as they can
    // be, and never after the next tick is due (Window::latency_sleep). With the render thread as
    // well: the job before it is finished (above), and the window thread reads the time and the
    // input for the next one below. The sleep is a wait, not work, for the system's CPU clocks.
    double slept = 0.0;

    // Only the player's low-latency frames sleep here.
    if (settings::get().low_latency_frames) {
        slept = g->window->latency_sleep(next_tick);
        platform::work_waited(slept);
        now = std::chrono::steady_clock::now();
    }

    return slept;
}

// Presents the completed job while waiting for the tick; an unfinished one may cross its
// boundary. Returns 1 to go on, 0 when a job runs past `next_tick`, -1 when a render failed.
int finish_pending(std::chrono::steady_clock::time_point next_tick) {
    // Present completed work while waiting for the tick; unfinished jobs may cross its boundary.
    if (render_pending()) {
        // A job still running at the tick is left for after it.
        if (!g->render_worker->ready_until(next_tick)) {
            g_between_stop = "render pending past the tick";
            return 0;
        }

        // A failed render stops the frames, as a closed window does.
        if (!finish_render()) {
            return -1;
        }
    }

    return 1;
}

// Whether the refresh at `display` is at or past the last one the kept tick may be shown at
// before `next_tick` (between_limit); the motion log says so when it is.
bool past_limit(
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point display,
    std::chrono::steady_clock::time_point next_tick
) {
    const auto limit = between_limit(
        next_tick,
        pacing.period,
        lag_ticks(),
        pacing.cost,
        pacing.interval,
        pacing.last_swap,
        pacing.first_shown
    );

    // A refresh at or past the limit shows the next tick.
    if (display >= limit) {
        note_past_limit(now, display, next_tick, limit);

        return true;
    }

    return false;
}

// Draws one frame between ticks, with draw logging off, after a low-latency sleep of `slept`.
void draw_between(double slept) {
    const bool dump = renderer::g_dump_draws;

    renderer::g_dump_draws = false;
    const bool first = pacing.first_pending;

    pacing.first_pending = false;
    {
        const profiling::Zone trace("Queue interpolated frame");
        g_latency_slept = slept;
        draw_kept(first);
    }
    renderer::g_dump_draws = dump;
}

// Whether a frame begun `now` for the refresh at `display` would be shown too late: a
// synchronous one (`asynchronous` false) that would finish past `next_tick` and its allowed slip.
bool would_be_late(
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point display,
    std::chrono::steady_clock::time_point next_tick,
    bool asynchronous
) {
    // Synchronous rendering must finish before the tick (without a swap that waits, or with the
    // low-latency frames, whose next tick starts on time); a frame held by its showing must be
    // shown before it, or no later than it may wait for one (tick_slip). Owned Vulkan jobs may
    // overlap its simulation.
    // Held by its showing, the frame is ready at its refresh; else after a frame's cost from now.
    const auto ready = cap_edge() == CapEdge::Present
                           ? display
                           : now
                                 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                     std::chrono::duration<double>(pacing.cost)
                                 );

    return !asynchronous
           && (g->swap == platform::SwapInterval::Immediate || lag_ticks() == kLowLatencyLagTicks)
           && ready >= next_tick + slip();
}

// Hands each waiting window event to the window, the overlays, the menu or the game's input, and
// applies the mouse capture. Returns false when the window was closed.
bool pump_events() {
    const stats::Scope events("events");

    return route_window_events();
}

}  // namespace

int between(std::chrono::steady_clock::time_point next_tick) {
    // With no frontend open, no frame is drawn between ticks.
    if (!g) {
        g_between_stop = "no frontend";
        return 0;
    }

    const bool asynchronous = threaded_rendering();

    // A job still running at the tick, or a failed render, stops the frames here.
    if (const int drained = finish_pending(next_tick); drained <= 0) {
        return drained;
    }

    auto now = std::chrono::steady_clock::now();

    // A frame the cap holds past the tick is left to after it.
    if (!wait_for_cap(next_tick, now)) {
        return 0;
    }

    const double slept = sleep_for_latency(next_tick, now);

    // Do not queue another interpolation job once simulation is due to resume.
    if (asynchronous && now >= next_tick) {
        g_between_stop = "render thread past the tick";
        return 0;
    }

    // A frame only for a refresh the kept tick is still shown at (the next tick's, with the lag;
    // without it, any before the next tick's own frame).
    const auto display = next_display(now);

    // A refresh at or past the limit shows the next tick, so no frame is drawn for it.
    if (past_limit(now, display, next_tick)) {
        return 0;
    }

    // A synchronous frame that would finish past the tick (and its allowed slip) is not drawn.
    if (would_be_late(now, display, next_tick, asynchronous)) {
        g_between_stop = "would be late";
        return 0;
    }

    // The scene has arrived at the kept tick's: another frame would be the same picture again.
    if (!pacing.first_pending && pacing.last_alpha >= 1.0f && alpha_at(display) >= 1.0f) {
        g_between_stop = "already at the tick";
        return 0;
    }

    // A closed window ends the frames.
    if (!pump_events()) {
        return -1;
    }

    draw_between(slept);

    // The caller can wait up to the tick deadline on its next iteration, then resume simulation.
    // A failed render stops the frames; otherwise one frame was drawn.
    return g->render_failed ? -1 : 1;
}

namespace {

// Returns why between() drew no frames for the motion log: nothing when it drew `frames`, else
// where it stopped, or "not wanted" (`wanted`: frames between ticks were wanted).
std::string_view stop_reason(int frames, bool wanted) {
    // Frames were drawn: no reason to give.
    if (frames != 0) {
        return "";
    }

    return wanted ? std::string_view(g_between_stop) : std::string_view("not wanted");
}

}  // namespace

// OPENRAC_MOTION_LOG: each tick, the game's work for it (`work`, seconds: from the end of the last
// wait to its vertical blank) and the frames drawn between it and the next; none, why: not wanted
// (wants_between's conditions) or where between() stopped (g_between_stop).
void note_between(int frames, double work, double entered_late, double set_late) {
    // Only with OPENRAC_MOTION_LOG, and with a kept tick to describe.
    if (!motion_log_on() || !g || !g->kept) {
        return;
    }

    const bool wanted = wants_between();

    log::info(
        "motion tick {} work {:.2f} ms, late {:.2f} ms at the blank, {:.2f} ms at the tick's time, "
        "{} "
        "frames between{}{} (period {:.2f} ms, cost {:.2f} ms)",
        g->kept->frame,
        work * 1000.0,
        entered_late * 1000.0,
        set_late * 1000.0,
        frames,
        frames != 0 ? "" : ", stopped: ",
        stop_reason(frames, wanted),
        pacing.period.count() * 1000.0,
        pacing.cost * 1000.0
    );
}

namespace {

// Hands each waiting window event of a held game to the window, the overlay or the game's input.
// Returns false when the window was closed.
bool pump_held_events() {
    SDL_Event event;

    // Each waiting window event, until none is left.
    while (platform::poll_event(event)) {
        // A closed window ends the hold.
        if (event.type == SDL_EVENT_QUIT) {
            return false;
        }

        const bool consumed = window_key(event) || debug_overlay::event(event);

        debug_overlay::camera_debug_event(event);

        // An event the window or the overlay took goes no further.
        if (consumed) {
            continue;
        }

        g->input.handle_event(event);
    }

    return true;
}

// Draws the held game's last tick again and waits out the rest of 0.9 of a display interval.
// Returns false when the render failed.
bool draw_held() {
    const auto started = std::chrono::steady_clock::now();
    const bool dump = renderer::g_dump_draws;

    renderer::g_dump_draws = false;
    g_held = true;
    draw_kept(false);
    const bool displayed = finish_render();

    // A failed render ends the hold.
    if (!displayed) {
        return false;
    }

    g_held = false;
    renderer::g_dump_draws = dump;
    // No faster than the display shows them (a 120 Hz screen's drawer moves at 120), and no
    // faster than 60 a second where its rate is not known.
    // Each held picture waits 0.9 of an interval, so the next one is ready by the refresh.
    const double interval = pacing.interval > 0.0 ? pacing.interval : 1.0 / 60.0;

    std::this_thread::sleep_until(
        started
        + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(interval * 0.9)
        )
    );

    return true;
}

}  // namespace

// [debug tools] While the overlay holds the game (pause): the last tick drawn again, the window's
// events read, until it lets a tick through. False once the window was closed.
bool hold() {
    // Not held: the tick runs. One answer a call, so a step it lets through runs exactly one tick.
    if (!debug_overlay::holding()) {
        return true;
    }

    // Pausing requires a complete presented frame before the debug UI reads it.
    if (!finish_render()) {
        return false;
    }

    // The game's sound waits with it, so it stays in step (the menu's own sounds still play).
    struct SoundHeld {
        bool held = false;

        SoundHeld() = default;
        SoundHeld(const SoundHeld&) = delete;
        SoundHeld& operator=(const SoundHeld&) = delete;

        ~SoundHeld() {
            // Only the hold this loop took is let go.
            if (held) {
                openrac_sound_hold(0);
            }
        }
    } sound_held;

    // Each held picture, until the window closes or the overlay lets go (see the loop's end).
    while (g && g->window) {
        // The game's sound is held once, on the first held picture.
        if (!sound_held.held) {
            sound_held.held = true;
            openrac_sound_hold(1);
        }

        // A closed window ends the hold.
        if (!pump_held_events()) {
            return false;
        }

        apply_mouse_capture();  // the pointer as the menu, now open or shut, wants it

        // Settings changed in the drawer take effect at once.
        if (debug_overlay::take_settings_changed()) {
            apply_settings();  // the drawer is open over the paused game
        }

        // A failed render ends the hold.
        if (!draw_held()) {
            return false;
        }

        // Let go (resumed, or a step): the next tick runs.
        if (!debug_overlay::holding()) {
            break;
        }
    }

    return true;
}

void start_step_glide(double seconds, bool even) {
    g_glide_pending = true;
    g_glide_start = std::chrono::steady_clock::now();
    g_glide_seconds = seconds;
    // `even` asks for a glide at an even pace; otherwise it eases in and out.
    g_glide_ease = even ? step_glide::Ease::Even : step_glide::Ease::Smooth;
}

void stop_step_glide() {
    g_glide_pending = false;
    g_glide_seconds = 0.0;
}

bool step_gliding() {
    return g_glide_pending
           || (g_glide_seconds > 0.0
               && std::chrono::steady_clock::now() - g_glide_start
                      < std::chrono::duration<double>(g_glide_seconds));
}

}  // namespace openrac::frontend
