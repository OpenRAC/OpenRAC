// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's performance capture (debug/overlay.h, common/perf_capture.h): started from
// the drawer, the Developer menu, Ctrl+F3 or OPENRAC_PERF_CAPTURE, shown in the status badge while
// it runs, and once it is finished zipped with the frames it measured and copied to the
// clipboard, ready to paste. docs/port/PERFORMANCE_CAPTURE.md describes it.

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <imgui.h>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include "common/build_info.h"
#include "common/env.h"
#include "common/log.h"
#include "common/perf_capture.h"
#include "common/sampler.h"
#include "common/slow_cpu.h"
#include "common/stats.h"
#include "common/system_info.h"
#include "common/zip_writer.h"
#include "debug/overlay.h"
#include "enhanced/fsr3/fsr3.h"
#include "game/common/frontend.h"
#include "game/common/frontend/effects_dump.h"
#include "openrac/game_host.h"
#include "options_menu.h"
#include "platform/performance_hint.h"
#include "program/file_places.h"
#include "program/options.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/gl_stats.h"
#include "renderer/settings/render_opt.h"
#include "scene/stb_extra.h"
#include "settings.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::frontend::debug_overlay {

namespace {

// The clock of the countdown before a capture starts.
using Clock = std::chrono::steady_clock;

// One frame in this many has its passes split out to time them on a tile-based GPU.
constexpr int kPassSampling = 10;
// The capture lengths the drawer and the menu offer, in seconds; 0 runs until stopped.
constexpr double kLengths[] = {15.0, 30.0, 60.0, 120.0, 0.0};
// The simulated slow processor's factors they offer (common/slow_cpu.h); 1 is off.
constexpr int kSlowFactors[] = {1, 2, 4, 6};

// What the capture keeps between frames.
struct Capture {
    bool configured = false;                    // OPENRAC_PERF_CAPTURE has been read
    std::optional<Clock::time_point> start_at;  // a start asked for, after a countdown
    bool wait_for_drawer = false;               // and once the drawer is out of the picture
    std::string path;                           // the report's file; empty: one of its own
    bool hid_panel = false;                     // the panel was hidden for the capture
    bool opened_dump = false;                   // the frame dump beside it is the capture's own
    // OPENRAC_PERF_CAPTURE=FRAME:SECONDS[:FILE]: a capture by script ("sweep" as the seconds:
    // the settings sweep).
    std::uint64_t script_frame = 0;  // the tick it starts at
    double script_seconds = 0.0;     // its length; 0 for a sweep
    std::string script_path;         // its report's file; empty: one of its own
    bool script_sweep = false;       // the settings sweep in place of a plain capture
    bool scripted = false;           // a scripted capture waits for its tick
    // What the device said when the capture started, said again at its end.
    std::string clocks_at_start, thermal_at_start;
    int level_at_start = -1;          // the level the capture started in
    std::uint64_t tick_at_start = 0;  // the game's tick it started at
    int pass_sampling = 0;            // one frame in this many split to time its passes; 0 none
};

// The capture's state. Only the window thread, which draws the overlay, touches it.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the overlay's free functions
// carry no state pointer (11.4).
Capture g_capture;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The settings sweep: one recording that changes the graphics settings every few seconds, with
// VSync off so that each step's frame time is the device's own, not a multiple of the refresh.
// Frames split to time their passes (pass sampling) are left out of a step's GPU time.
struct SweepStep {
    const char* name;                    // the step's name in the report
    void (*apply)(settings::Settings&);  // changes the player's settings for the step
    // A drawing optimisation (renderer/render_opt.h) switched off for the step alone, to measure
    // what it saves; registry-selftest, which draws nothing, when the step switches none.
    renderer::render_opt::Opt opt_off = renderer::render_opt::Opt::RegistrySelftest;
};

// Switches off every Enhanced graphics effect a step can measure, and the temporal upscaler.
void effects_off(settings::Settings& g) {
    g.temporal_quality = renderer::TemporalQuality::Off;
    g.motion_blur = false;
    g.agx_preview = false;
    g.gtao = false;
    g.enhanced_shadows = false;
    g.sweep_rim_light_off = true;
    g.probe_gi_multiplier = 0.0f;
    g.texture_filter = renderer::TextureFilter::Normal;
}

// Half and a quarter of the render scale, steps of both sweeps.
void render_scale_half(settings::Settings& g) {
    g.render_scale = 50;
}

void render_scale_quarter(settings::Settings& g) {
    g.render_scale = 25;
}

// The steps measure Enhanced graphics as the player set it, one part at a time. The pairs at full
// and half render scale tell a cost that follows the pixels (shading, bandwidth) from one that does
// not (vertices, binning, fixed passes): on an Adreno 830 most of the probe lighting's cost did not.
constexpr SweepStep kSweep[] = {
    {"as set", [](settings::Settings&) {}},
    {"enhanced graphics off", [](settings::Settings& g) { g.enhanced_graphics = false; }},
    {"enhanced off, render scale 50%",
     [](settings::Settings& g) {
         g.enhanced_graphics = false;
         g.render_scale = 50;
     }},
    {"as set, render scale 50%", render_scale_half},
    // A sixteenth of the pixels: nearly all that is left does not follow the pixels.
    {"as set, render scale 25%", render_scale_quarter},
    // The same draws with no triangles to speak of: what a draw costs by itself.
    {"as set, every world draw cut to one triangle",
     [](settings::Settings& g) { g.sweep_one_triangle = true; }},
    // The remaining cost is compared at fewer pixels and with probe lighting disabled.
    {"as set, one triangle a draw, render scale 25%",
     [](settings::Settings& g) {
         g.sweep_one_triangle = true;
         g.render_scale = 25;
     }},
    {"as set, one triangle a draw, probe lighting off",
     [](settings::Settings& g) {
         g.sweep_one_triangle = true;
         g.sweep_probe_lighting_off = true;
     }},
    // The prepass's draws with the general depth shader: whether a draw costs more with a larger
    // shader.
    {"as set, prepass with the general shader (prepass-rigid off)",
     [](settings::Settings&) {},
     renderer::render_opt::Opt::PrepassRigid},
    {"as set, probe lighting off",
     [](settings::Settings& g) { g.sweep_probe_lighting_off = true; }},
    {"as set, probe lighting off, render scale 50%",
     [](settings::Settings& g) {
         g.sweep_probe_lighting_off = true;
         g.render_scale = 50;
     }},
    {"as set, blended passes left out",
     [](settings::Settings& g) { g.sweep_translucent_off = true; }},
    {"as set, blended passes without probes",
     [](settings::Settings& g) { g.sweep_translucent_unlit = true; }},
    {"as set, mobys' glow, blended and metal passes left out",
     [](settings::Settings& g) { g.sweep_moby_blended_off = true; }},
    {"as set, draw distance original (fewer far triangles)",
     [](settings::Settings& g) { g.draw_distance = 100; }},
    {"as set, opaque depth EQUAL (opaque-depth-gequal off)",
     [](settings::Settings&) {},
     renderer::render_opt::Opt::OpaqueDepthGequal},
    {"as set, positions in the wide vertex (vertex-position-stream off)",
     [](settings::Settings&) {},
     renderer::render_opt::Opt::VertexPositionStream},
    {"as set, temporal off (native)",
     [](settings::Settings& g) { g.temporal_quality = renderer::TemporalQuality::Off; }},
    {"as set, temporal performance (2x)",
     [](settings::Settings& g) { g.temporal_quality = renderer::TemporalQuality::Performance; }},
    {"as set, motion blur off", [](settings::Settings& g) { g.motion_blur = false; }},
    {"as set, GTAO off", [](settings::Settings& g) { g.gtao = false; }},
    {"as set, modern shadows off", [](settings::Settings& g) { g.enhanced_shadows = false; }},
    {"as set, AgX off", [](settings::Settings& g) { g.agx_preview = false; }},
    {"as set, rim light off", [](settings::Settings& g) { g.sweep_rim_light_off = true; }},
    {"enhanced, every effect off", effects_off},
    // The same with the player's upscaler kept: at the render size of "as set", so the two differ
    // by the effects alone.
    {"enhanced, every effect off, upscaler as set",
     [](settings::Settings& g) {
         const renderer::TemporalQuality kept = g.temporal_quality;
         effects_off(g);
         g.temporal_quality = kept;
     }},
    {"as set, anisotropic filtering off", [](settings::Settings& g) { g.anisotropy = 1; }},
    {"as set, shadow filtering fast",
     [](settings::Settings& g) { g.shadow_filter = renderer::ShadowFilter::Fast; }},
    {"as set, occlusion quality low",
     [](settings::Settings& g) { g.gtao_settings.quality = renderer::GtaoQuality::Low; }},
    {"as set, far sun cascades every frame (shadow-far-alternate off)",
     [](settings::Settings&) {},
     renderer::render_opt::Opt::ShadowFarAlternate},
    {"as set, far sun cascades every other frame (shadow-far-quarter off)",
     [](settings::Settings&) {},
     renderer::render_opt::Opt::ShadowFarQuarter},
    {"as set, blended passes with probe light (blended-early-light off)",
     [](settings::Settings&) {},
     renderer::render_opt::Opt::BlendedEarlyLight},
    {"as set, motion blur flood at full size (motion-blur-half-flood off)",
     [](settings::Settings&) {},
     renderer::render_opt::Opt::MotionBlurHalfFlood},
    {"as set, effects detail high",
     [](settings::Settings& g) { g.effects_detail = renderer::render_opt::EffectsDetail::High; }},
    {"as set, effects detail low",
     [](settings::Settings& g) { g.effects_detail = renderer::render_opt::EffectsDetail::Low; }},
    {"preset cinematic",
     [](settings::Settings& g) { g.apply_enhanced_preset(settings::EnhancedPreset::Cinematic); }},
    {"preset balanced",
     [](settings::Settings& g) { g.apply_enhanced_preset(settings::EnhancedPreset::Balanced); }},
    {"preset classic",
     [](settings::Settings& g) { g.apply_enhanced_preset(settings::EnhancedPreset::Classic); }},
    {"as set (again)", [](settings::Settings&) {}},
};

// The steps with Enhanced graphics off or not running: the base game's own costly options.
constexpr SweepStep kBaseSweep[] = {
    {"as set", [](settings::Settings&) {}},
    {"anti-aliasing off", [](settings::Settings& g) { g.msaa = 1; }},
    {"anti-aliasing 4x", [](settings::Settings& g) { g.msaa = 4; }},
    {"render scale 50%", render_scale_half},
    {"render scale 25%", render_scale_quarter},
    {"anisotropic filtering off", [](settings::Settings& g) { g.anisotropy = 1; }},
    {"anisotropic filtering 16x", [](settings::Settings& g) { g.anisotropy = 16; }},
    {"draw distance original", [](settings::Settings& g) { g.draw_distance = 100; }},
    {"draw distance 400%", [](settings::Settings& g) { g.draw_distance = 400; }},
    {"as set (again)", [](settings::Settings&) {}},
};

// The steps a sweep started now runs: Enhanced graphics' parts only while they are drawn.
std::span<const SweepStep> sweep_steps() {
    return enhanced_graphics_on() ? std::span<const SweepStep>(kSweep)
                                  : std::span<const SweepStep>(kBaseSweep);
}

constexpr double kSweepStepS = 4.0;    // each step's length
constexpr double kSweepSettleS = 1.5;  // its first part not counted: targets and history renewed
// Nor the frames up to this long after the workers made a pipeline: drawn with a stand-in.
constexpr double kSweepCompiledS = 0.25;
// The most the steps wait for the workers in all: a step's time stands still while they make its
// pipelines, as in the first sweep of a build.
constexpr double kSweepHoldS = 90.0;

// The settings sweep's state: the steps it runs, the player's settings to give back, and the
// frames each step drew.
struct Sweep {
    bool asked = false;    // the next capture is a sweep
    bool running = false;  // settings changed and not yet given back
    // The running sweep's steps.
    std::span<const SweepStep> steps;
    settings::Settings saved;  // the player's settings, given back when the sweep ends
    int step = -1;             // the step applied now; -1 before the first

    // Where one step's frames begin.
    struct Boundary {
        std::uint64_t serial;  // the first frame's serial in stats' history
        double start_s;        // and its start, in stats' seconds
        int step;              // which of steps: a step a long frame ran over is left out
    };

    std::vector<Boundary> starts;  // where each step's frames begin
    // When the pre-warm workers last had a pipeline to make (stats' seconds): a step's frames
    // count only after it, drawn with their own pipelines (shader variants).
    double compiled_s = 0.0;
    double held_s = 0.0;            // how long the steps have waited for the workers (kSweepHoldS)
    double seen_s = 0.0;            // the capture's time at the frame before
    std::uint64_t done_serial = 0;  // the newest frame sweep_collect has looked at
    // Each step's pictures: when each began, and its GPU time where measured. A tick the game
    // runs without drawing is a frame of its own in stats' history, and not counted.
    std::vector<std::vector<double>> picture_s, gpu_ms;
    std::vector<std::string> results;  // the report's lines, once it ended
    // The optimisation the step switched off, and whether it was on before.
    renderer::render_opt::Opt opt_off = renderer::render_opt::Opt::RegistrySelftest;
    bool opt_was_on = false;
};

// The settings sweep. Only the window thread touches it.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the overlay's free functions
// carry no state pointer (11.4).
Sweep g_sweep;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Gives back the optimisation the last step switched off. The switch is an atomic the render
// thread reads per draw, so a frame may straddle the change; the step's settle time leaves it out.
void sweep_restore_opt() {
    // The registry self-test stands for "none switched off".
    if (g_sweep.opt_off != renderer::render_opt::Opt::RegistrySelftest) {
        renderer::render_opt::set(g_sweep.opt_off, g_sweep.opt_was_on);
        g_sweep.opt_off = renderer::render_opt::Opt::RegistrySelftest;
    }
}

// Applies step `step` on top of the player's settings, with VSync off and no frame cap, and marks
// where its frames begin.
void sweep_apply(int step) {
    settings::Settings next = g_sweep.saved;

    next.vsync = settings::VSync::Off;
    next.frame_rate = settings::FrameRate::Unlimited;
    g_sweep.steps[step].apply(next);
    settings::get() = next;
    sweep_restore_opt();
    const renderer::render_opt::Opt off = g_sweep.steps[step].opt_off;

    // A step that measures an optimisation switches it off and keeps whether it was on.
    if (off != renderer::render_opt::Opt::RegistrySelftest) {
        g_sweep.opt_was_on = renderer::render_opt::enabled(off);
        g_sweep.opt_off = off;
        renderer::render_opt::set(off, false);
    }

    s.settings_changed = true;
    g_sweep.step = step;
    const stats::Frame* last = stats::history(0);

    g_sweep.starts.push_back(
        last != nullptr
            ? Sweep::Boundary{last->serial + 1, last->start_s + last->interval_ms / 1000.0, step}
            : Sweep::Boundary{0, 0.0, step}
    );
}

// The frames closed since the last look, a few behind the newest so that their GPU times are in.
void sweep_collect() {
    const std::size_t size = stats::history_size();

    // The newest six frames may still wait for their GPU times; at most 96 back are read.
    for (std::size_t back = std::min<std::size_t>(size, 96); back-- > 6;) {
        const stats::Frame* f = stats::history(back);

        // A frame gone from the history, or one already counted, is skipped.
        if (f == nullptr || f->serial <= g_sweep.done_serial) {
            continue;
        }

        g_sweep.done_serial = f->serial;
        int step = -1;

        // The frame belongs to the last step that began at or before it.
        for (int i = 0; i < static_cast<int>(g_sweep.starts.size()); ++i) {
            // This step began at or before the frame.
            if (f->serial >= g_sweep.starts[i].serial) {
                step = i;
            }
        }

        const bool picture = f->gpu_frame_ms >= 0.0 || f->cpu_ms("render") > 0.0;

        // Not counted: frames before the first step or with no picture, in a settle time, or
        // near a new pipeline.
        if (step < 0 || !picture || f->start_s < g_sweep.starts[step].start_s + kSweepSettleS
            || f->start_s < g_sweep.compiled_s + kSweepCompiledS) {
            continue;
        }

        g_sweep.picture_s[step].push_back(f->start_s);

        // A frame split to time its passes is slower on the GPU: left out of the GPU figures.
        if (f->gpu_frame_ms >= 0.0 && !f->passes_split) {
            g_sweep.gpu_ms[step].push_back(f->gpu_frame_ms);
        }
    }
}

// Returns the value a fraction `p` (0 to 1) of the way up the sorted `v`; 0 when it is empty.
double percentile(std::vector<double> v, double p) {
    // No samples: 0 rather than a read past the end.
    if (v.empty()) {
        return 0.0;
    }

    std::sort(v.begin(), v.end());

    return v[std::min(v.size() - 1, static_cast<std::size_t>(p * static_cast<double>(v.size())))];
}

// The settings given back, and each step's picture times written down for the report.
void sweep_end() {
    // Only a running sweep has settings to give back.
    if (!g_sweep.running) {
        return;
    }

    g_sweep.running = false;
    settings::get() = g_sweep.saved;
    sweep_restore_opt();
    s.settings_changed = true;
    g_sweep.results.clear();

    // One line per step that ran.
    for (int i = 0; i < static_cast<int>(g_sweep.starts.size()); ++i) {
        const std::vector<double>& starts = g_sweep.picture_s[i];

        // Fewer than three pictures give fewer than two intervals: too few to say anything.
        if (starts.size() < 3) {
            continue;
        }

        std::vector<double> frames;

        // The intervals between pictures, in milliseconds.
        for (std::size_t n = 1; n < starts.size(); ++n) {
            frames.push_back((starts[n] - starts[n - 1]) * 1000.0);
        }

        const double mean =
            (starts.back() - starts.front()) * 1000.0 / static_cast<double>(starts.size() - 1);
        g_sweep.results.push_back(
            std::format(
                "{:2} {:<58} {:6.2f} ms a picture ({:5.1f} fps), median {:6.2f}, p90 {:6.2f}; gpu "
                "median {:6.2f}; {} pictures",
                g_sweep.starts[i].step,
                g_sweep.steps[g_sweep.starts[i].step].name,
                mean,
                mean > 0.0 ? 1000.0 / mean : 0.0,
                percentile(frames, 0.5),
                percentile(frames, 0.9),
                percentile(g_sweep.gpu_ms[i], 0.5),
                starts.size()
            )
        );
    }
}

// Reads OPENRAC_PERF_CAPTURE (FRAME:SECONDS|sweep[:FILE]) once, for a capture by script.
void configure_capture() {
    // The variable is read once a run.
    if (g_capture.configured) {
        return;
    }

    g_capture.configured = true;

    // A capture asked for by script: FRAME, then ":SECONDS" or ":sweep", then ":FILE".
    if (const std::optional<std::string_view> v = env::value(env::Var::PerfCapture)) {
        const std::string text(*v);
        // NOLINTNEXTLINE(misc-const-correctness): strtoull and strtod write it through a char**
        char* end = nullptr;

        g_capture.script_frame = std::strtoull(text.c_str(), &end, 10);

        // A colon after the frame starts the seconds or "sweep".
        if (end != nullptr && *end == ':') {
            // "sweep" in place of the seconds: the graphics settings sweep, as long as it takes.
            if (std::string_view(end + 1).starts_with("sweep")) {
                g_capture.script_sweep = true;
                end += 1 + std::string_view("sweep").size();
            } else {
                g_capture.script_seconds = std::strtod(end + 1, &end);
            }

            // A colon after them starts the report's file.
            if (end != nullptr && *end == ':') {
                g_capture.script_path = end + 1;
            }
        }

        g_capture.scripted = g_capture.script_sweep || g_capture.script_seconds > 0.0;

        // Neither a length nor a sweep: the value was not understood, and nothing is captured.
        if (!g_capture.scripted) {
            log::warn("OPENRAC_PERF_CAPTURE: expected FRAME:SECONDS|sweep[:FILE], got {}", text);
        }
    }
}

// The folder the captures go to (program::recordings_dir), absolute so the report says where.
std::filesystem::path capture_dir() {
    return program::recordings_dir();
}

// Returns a level's name and number for the report, or "the boot program" before a level.
std::string level_name(int level) {
    return openrac_game_has_level(level)
               ? std::format("{} (level {})", openrac_game_level_name(level), level)
               : std::string("the boot program");
}

// The frame time the run should keep: the game's tick, or the display's interval when frames are
// drawn between ticks.
double target_ms(const Shown& shown) {
    // Frames drawn between ticks follow the display's refresh.
    if (shown.interpolating && shown.refresh_interval > 0.0) {
        return shown.refresh_interval * 1000.0;
    }

    // With no tick known, 20 ms: a 50 Hz tick.
    return shown.tick_period > 0.0 ? shown.tick_period * 1000.0 : 20.0;
}

// Starts a capture of `seconds` (0: until stopped) that writes its report to `path` (empty: a zip
// of its own), with the sampler, the frame dump and the effects snapshots. Does nothing when
// perf_capture cannot start one.
void begin_capture(const Shown& shown, double seconds, std::string path) {
    // A capture already running, or one that cannot start, keeps the state as it is.
    if (!perf_capture::start(seconds, target_ms(shown))) {
        return;
    }

    g_capture.path = std::move(path);
    // On a tile-based GPU (a phone's) a pass's own GPU time needs its render pass ended around it,
    // which slows the frame: done in one frame of ten (stats::set_pass_sampling), the rest kept true.
    g_capture.pass_sampling = 0;
#if defined(OPENRAC_VULKAN)
    // Pass sampling only where passes are not already split each frame.
    if (gl::is_vulkan() && vkgl::tile_based() && !vkgl::split_pass_timing()) {
        g_capture.pass_sampling = kPassSampling;
    }
#endif
    stats::set_pass_sampling(g_capture.pass_sampling);
    effects_dump::arm(true);  // snapshots of effects and the game's notes (effects_dump.h)
    sampler::start();         // where the window and render threads' time goes (common/sampler.h)
    g_capture.clocks_at_start = system_info::cpu_clocks();
    g_capture.thermal_at_start = system_info::thermal();
    g_capture.level_at_start = s.level;
    g_capture.tick_at_start = s.tick;
    // The panel costs a frame time of its own: hidden while the capture runs (the badge stays).
    g_capture.hid_panel = s.visible;

    // The panel is shown again when the capture ends.
    if (s.visible) {
        set_visible(false);
    }

    // The frames themselves as well, beside the report, unless a dump is open already.
    g_capture.opened_dump = false;

    // A frame dump already open is left alone and not zipped.
    if (!stats::dumping()) {
        std::string error;
        std::filesystem::path frames = g_capture.path;

        frames.replace_extension(".jsonl");

        // With no report file asked for, the frames go to the captures' folder.
        if (g_capture.path.empty()) {
            frames = capture_dir() / "capture_frames.jsonl";  // zipped with the report
        }

        g_capture.opened_dump = stats::open_dump(frames.string(), error);

        // No frames beside the report; the capture still runs.
        if (!g_capture.opened_dump) {
            log::warn("performance capture: {}", error);
        }
    }

    log::info(
        "performance capture: started, {}",
        seconds > 0.0 ? std::format("{:.0f} s", seconds) : "until stopped"
    );
}

// Adds the line `name: value` to `ctx`; an empty value is a line the report leaves out.
void add_line(perf_capture::Context& ctx, const char* name, std::string value) {
    // An empty value is a line the report leaves out.
    if (!value.empty()) {
        ctx.lines.emplace_back(name, std::move(value));
    }
}

// Returns the report's title: the game, the level (and the one the capture started in, when it
// changed) and the ticks the capture ran.
std::string capture_title() {
    const int level = s.level;
    // The level the capture started in, named only when the player left it.
    std::string started;

    // The level changed during the capture.
    if (level != g_capture.level_at_start) {
        started = std::format(" (started in {})", level_name(g_capture.level_at_start));
    }

    return std::format(
        "{}, {}{}, ticks {} to {}",
        s.game.empty() ? "?" : s.game,
        level_name(level),
        started,
        g_capture.tick_at_start,
        s.tick
    );
}

// Adds the build's, the system's and the processor's lines to `ctx`.
void add_system_lines(perf_capture::Context& ctx) {
    add_line(
        ctx, "build", std::format("OpenRAC {} ({})", build_info::version(), build_info::commit())
    );
    add_line(ctx, "system", system_info::os());
    add_line(
        ctx, "processor", std::format("{}, {} memory", system_info::cpu(), system_info::memory())
    );
    const std::string clocks = system_info::cpu_clocks();

    // Not every system reports its processor's clocks.
    if (!clocks.empty()) {
        add_line(
            ctx, "cpu clocks", std::format("start {}; end {}", g_capture.clocks_at_start, clocks)
        );
    }

    const std::string thermal = system_info::thermal();

    // Not every system reports its temperatures.
    if (!thermal.empty()) {
        add_line(
            ctx, "thermal", std::format("start {}; end {}", g_capture.thermal_at_start, thermal)
        );
    }

    // Android: whether the system was told each frame's work (ADPF), so that a recording with
    // OPENRAC_ADPF_OFF reads as one.
    add_line(ctx, "performance hint", platform::hint_status());
}

// Returns the name of the graphics API the renderer draws with.
const char* graphics_api_name() {
    // Vulkan first; the GL renderer runs on OpenGL ES or on OpenGL.
    if (gl::is_vulkan()) {
        return "Vulkan";
    }

    return gl::is_es() ? "OpenGL ES" : "OpenGL";
}

// Adds the GPU's, the window's and the pacing's lines to `ctx`, and the frame buffer's pixels.
void add_picture_lines(perf_capture::Context& ctx, const Shown& shown) {
    const renderer::gl_stats::Info& gpu = renderer::gl_stats::info();
    const char* api = graphics_api_name();

    add_line(
        ctx,
        "graphics",
        std::format(
            "{} on {} ({}), {}{}",
            api,
            gpu.renderer,
            gpu.vendor,
            gpu.version,
            gpu.software ? ", SOFTWARE RASTERISER" : ""
        )
    );
    add_line(
        ctx,
        "gpu timers",
        gpu.timer_queries || stats::gpu_timers() ? "yes" : "no (GPU columns empty)"
    );
    add_line(
        ctx,
        "window",
        std::format(
            "{}x{}, the picture {}x{} in it, frame buffer {}x{}",
            shown.window_width,
            shown.window_height,
            shown.box_width,
            shown.box_height,
            shown.frame_width,
            shown.frame_height
        )
    );
    ctx.frame_pixels = static_cast<double>(shown.frame_width) * shown.frame_height;
    add_line(
        ctx,
        "pacing",
        std::format(
            "tick {:.2f} ms, vsync {}, frames between ticks {}, refresh {}",
            shown.tick_period * 1000.0,
            shown.vsync ? "on" : "off",
            shown.interpolating ? "on" : "off",
            shown.refresh_interval > 0.0 ? std::format("{:.2f} ms", shown.refresh_interval * 1000.0)
                                         : std::string("unknown")
        )
    );
}

// Adds the display settings' line to `ctx`, and the simulated slow processor's when one is set.
void add_settings_lines(perf_capture::Context& ctx) {
    std::string settings_line;

    using namespace options_menu;

    // The display settings, by their rows in the options menu.
    for (const int row :
         {kAspect,
          kRenderScale,
          kMsaa,
          kAnisotropy,
          kDrawDistance,
          kActiveDistance,
          kFrameRate,
          kFrameCap,
          kLowLatency,
          kVSync}) {
        settings_line +=
            std::format("{}{} {}", settings_line.empty() ? "" : ", ", label(row), value(row));
    }

    add_line(ctx, "settings", settings_line);

    // Times measured under a simulated slow processor are marked as such.
    if (slow_cpu::factor() > 1) {
        add_line(
            ctx,
            "simulated slow cpu",
            std::format(
                "{}x: the window and render threads' processor times here are {} times this "
                "device's (the GPU's are not)",
                slow_cpu::factor(),
                slow_cpu::factor()
            )
        );
    }
}

// Returns the report's name of a GTAO quality.
const char* gtao_quality_name(renderer::GtaoQuality quality) {
    // Quality and Low have their names; every other value reads as performance.
    if (quality == renderer::GtaoQuality::Quality) {
        return "quality";
    }

    return quality == renderer::GtaoQuality::Low ? "low" : "performance";
}

// Adds the Enhanced graphics line to `ctx`.
void add_enhanced_line(perf_capture::Context& ctx) {
    const auto& graphics = settings::get();

    // Only a build that can draw Enhanced graphics reports its parts.
    if (gl::enhanced_rendering_available()) {
        // What each costly part of it was set to, so that two recordings compare like for like.
        add_line(
            ctx,
            "enhanced",
            std::format(
                "{}{}{}, temporal {} (upscaler {}), shadows {}, GTAO {}, motion blur {}, AgX {}, "
                "rim {}",
                graphics.enhanced_graphics ? "on" : "off",
                graphics.enhanced_shadows ? ", modern shadows" : "",
                graphics.enhanced_graphics && graphics.bounced_light
                        && frontend::bounced_light_available()
                    ? ", probe lighting"
                    : "",
                renderer::kTemporalKeys[static_cast<int>(graphics.temporal_quality)],
                enhanced::Fsr3::active_upscaler(),
                renderer::kShadowQualityKeys[static_cast<int>(graphics.shadow_quality)],
                graphics.gtao ? std::format(
                                    "{} {}x{}{}",
                                    gtao_quality_name(graphics.gtao_settings.quality),
                                    graphics.gtao_settings.slices,
                                    graphics.gtao_settings.steps,
                                    graphics.gtao_settings.half_resolution ? " half" : ""
                                )
                              : std::string("off"),
                graphics.motion_blur ? "on" : "off",
                graphics.agx_preview ? "on" : "off",
                graphics.sweep_rim_light_off ? "off" : "on"
            )
        );
    }
}
#if defined(OPENRAC_VULKAN)

// Returns how the Vulkan renderer timed its passes: split out in every frame, in one frame of
// every few, or not split.
std::string pass_timing_text() {
    // OPENRAC_GPU_PASS_TIMING splits every timed pass out in every frame.
    if (vkgl::split_pass_timing()) {
        return std::string(
            "each timed pass split out in every frame (OPENRAC_GPU_PASS_TIMING: "
            "its GPU times are its own; the frame is slower)"
        );
    }

    return g_capture.pass_sampling > 0
               ? std::format(
                     "passes split out in one frame of {} to time them; those frames are left "
                     "out of the frame's GPU time",
                     g_capture.pass_sampling
                 )
               : std::string("passes not split (their GPU times are their own here)");
}
#endif

// Adds the settings sweep's lines to `ctx` when a sweep ran, moving its steps' lines out of it.
void add_sweep_lines(perf_capture::Context& ctx) {
    // A sweep ran: its steps' lines follow.
    if (!g_sweep.results.empty()) {
        add_line(
            ctx,
            "settings sweep",
            std::format(
                "VSync off, {:.0f} s a step, its first {:.1f} s not counted; frames tagged by the "
                "\"settings sweep step\" gauge",
                kSweepStepS,
                kSweepSettleS
            )
        );

        // Each step's line, moved into the report.
        for (std::string& line : g_sweep.results) {
            add_line(ctx, "sweep", std::move(line));
        }

        g_sweep.results.clear();
    }
}

// The report's lines about the build, the device, the GPU and the picture.
perf_capture::Context context(const Shown& shown) {
    perf_capture::Context ctx;

    ctx.title = capture_title();
    add_system_lines(ctx);
    add_picture_lines(ctx, shown);
    add_settings_lines(ctx);
    add_enhanced_line(ctx);
#if defined(OPENRAC_VULKAN)
    // The Vulkan renderer says how its passes were timed.
    if (gl::is_vulkan()) {
        add_line(
            ctx,
            "gpu passes",
            std::format(
                "{}tile-based GPU, {}", vkgl::tile_based() ? "" : "not a ", pass_timing_text()
            )
        );
    }
#endif
    add_sweep_lines(ctx);
    const stats::ProcessMemory memory = stats::process_memory();

    add_line(
        ctx,
        "process",
        std::format(
            "{} resident{}",
            megabytes(memory.resident),
            memory.peak > 0 ? std::format(", peak {}", megabytes(memory.peak)) : std::string()
        )
    );

    return ctx;
}

// Raw deflate by stb_image_write's compressor (scene/stb_extra.h): a zlib stream, whose two-byte
// header and four-byte checksum zip does not keep.
std::vector<std::uint8_t> deflate(std::span<const std::uint8_t> data) {
    int length = 0;

    // stbi_zlib_compress takes a non-const pointer and does not write it; 8 is its quality.
    const std::unique_ptr<unsigned char, decltype(&std::free)> packed(
        stbi_zlib_compress(
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): a C API that does not write it
            const_cast<unsigned char*>(data.data()),
            static_cast<int>(data.size()),
            &length,
            8
        ),
        &std::free
    );
    std::vector<std::uint8_t> raw;

    // A stream shorter than its header and checksum has nothing to keep.
    if (packed != nullptr && length > 6) {
        // The zlib header is 2 bytes, its checksum 4.
        raw.assign(packed.get() + 2, packed.get() + length - 4);
    }

    return raw;
}

// Returns the bytes of the file at `path`; empty when it cannot be read.
std::vector<std::uint8_t> file_bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);

    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Writes `report`, its frames and the effects snapshot into the zip `<base>.zip` in `dir`. True
// when written, with `path` set to the zip; else the frames file is moved beside the report.
bool write_zip(
    const std::filesystem::path& dir,
    const std::string& base,
    const std::string& report,
    std::filesystem::path& path
) {
    std::error_code ignored;

    // One zip of the report and its frames, a tenth of their size (a minute of frames is tens
    // of megabytes as text), to be sent on whole.
    std::vector<zip_writer::Entry> entries;

    entries.push_back({base + ".md", std::vector<std::uint8_t>(report.begin(), report.end())});
    const std::filesystem::path frames = dir / "capture_frames.jsonl";

    // The frames go into the zip only when the capture wrote them.
    if (g_capture.opened_dump) {
        entries.push_back({base + ".jsonl", file_bytes(frames)});
    }

    // The effects snapshot, when one was taken.
    if (const std::string effects = effects_dump::latest(); !effects.empty()) {
        entries.push_back(
            {base + "_effects.json", std::vector<std::uint8_t>(effects.begin(), effects.end())}
        );
    }

    std::string error;
    const std::filesystem::path zip = dir / (base + ".zip");

    const bool written = zip_writer::write(zip, entries, deflate, error);

    // Zipped: the loose frames file is no longer needed.
    if (written) {
        path = zip;

        // The capture's own frames file is removed.
        if (g_capture.opened_dump) {
            std::filesystem::remove(frames, ignored);
        }
    } else {
        log::warn("performance capture: {}", error);

        // The loose files, then.
        // The frames file is moved beside where the report goes.
        if (g_capture.opened_dump) {
            std::filesystem::rename(frames, dir / (base + ".jsonl"), ignored);
        }
    }

    return written;
}

// Logs where the report went and puts up its notification, or says it could not be written.
void announce_report(
    const perf_capture::Recorder& recorder, bool written, bool copied, const std::string& where
) {
    // Written: the log says where; else a warning.
    if (written) {
        log::info(
            "performance capture: {} frames, report {}{}",
            recorder.frames(),
            where,
            copied ? ", copied to the clipboard" : ""
        );
    } else {
        log::warn("performance capture: could not write {}", where);
    }

    Notification done{
        .title =
            written
                ? std::format("Diagnostics report {}", copied ? "copied to the clipboard" : "ready")
                : std::string("The diagnostics report could not be saved"),
        .text = (written ? "Saved to " : "Not written to ") + where,
        .where = written ? program::kFilesHint : std::string(),
        .tone = written ? Tone::Done : Tone::Error,
        .seconds = written ? 8.0 : 15.0,  // a failure stays up longer
    };
    s.message = done.title + ": " + done.text;
    notify(std::move(done));
}

// Writes the finished capture's report (a zip with its frames, or the file asked for), copies it
// to the clipboard, announces where it went and shows the panel again if the capture hid it.
void finish_capture(const Shown& shown, const perf_capture::Recorder& recorder) {
    stats::set_pass_sampling(0);

    // A running sweep ends with the capture: its last frames counted, its settings given back.
    if (g_sweep.running) {
        sweep_collect();
        sweep_end();
    }

    // The hot functions of the threads sampled while it ran, at the report's end.
    const std::string report = recorder.report(context(shown)) + sampler::stop();

    // Only the capture's own frame dump is closed.
    if (g_capture.opened_dump) {
        stats::close_dump();
    }

    // UTC, which every system's library formats the same way.
    const std::string stamp = std::format(
        "{:%Y%m%d-%H%M%S}",
        std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now())
    );
    const std::filesystem::path dir = capture_dir();
    const std::string base = std::format("perf_{}_{}", s.game.empty() ? "game" : s.game, stamp);

    std::filesystem::path path =
        g_capture.path.empty() ? dir / (base + ".md") : std::filesystem::path(g_capture.path);
    bool written = false;

    // No file asked for: the report and its frames go into one zip.
    if (g_capture.path.empty()) {
        written = write_zip(dir, base, report, path);
    }

    g_capture.opened_dump = false;
    effects_dump::arm(false);

    // No zip: the report is written as a file of its own.
    if (!written) {
        // A file that cannot be opened leaves the report unwritten.
        if (std::ofstream out(path, std::ios::binary); out) {
            out << report;
            written = static_cast<bool>(out);
        }
    }

    const bool copied = SDL_SetClipboardText(report.c_str());
    // UTF-8 whatever the user's name: path.string() throws on Windows for a letter outside the
    // system's code page.
    const std::u8string where8 = path.u8string();
    const std::string where(where8.begin(), where8.end());

    announce_report(recorder, written, copied, where);

    // The panel the capture hid comes back.
    if (g_capture.hid_panel) {
        set_visible(true);
        g_capture.hid_panel = false;
    }
}

}  // namespace

const char* capture_length_name() {
    const double seconds = s.capture_seconds;
    static std::string name;

    name = seconds > 0.0 ? std::format("{:.0f} s", seconds) : std::string("Until stopped");
    return name.c_str();
}

std::string slow_cpu_name() {
    return slow_cpu::factor() > 1 ? std::format("{}x", slow_cpu::factor()) : std::string("Off");
}

void step_slow_cpu(int by) {
    constexpr int kCount = static_cast<int>(std::size(kSlowFactors));
    int at = 0;

    // The factor in use now, or the first (off) when it is not listed.
    for (int i = 0; i < kCount; ++i) {
        // This is the factor in use.
        if (kSlowFactors[i] == slow_cpu::factor()) {
            at = i;
        }
    }

    slow_cpu::set_factor(kSlowFactors[(at + by + kCount) % kCount]);
}

void step_capture_length(int by) {
    constexpr int kCount = static_cast<int>(std::size(kLengths));
    int at = 0;

    // The length in use now, or the first when it is not listed.
    for (int i = 0; i < kCount; ++i) {
        // This is the length in use.
        if (kLengths[i] == s.capture_seconds) {
            at = i;
        }
    }

    s.capture_seconds = kLengths[(at + by + kCount) % kCount];
}

void toggle_capture(bool after_drawer) {
    // A running capture stops; its report is written when it has finished.
    if (perf_capture::active()) {
        perf_capture::stop();
        return;
    }

    // A second ask during the countdown cancels it.
    if (g_capture.start_at) {
        g_capture.start_at.reset();  // asked again during the countdown: not after all
        return;
    }

    // From the drawer: a moment to put the thumbs back on the controls once it has gone.
    g_capture.wait_for_drawer = after_drawer;
    // Three seconds after the drawer, at once otherwise.
    g_capture.start_at = Clock::now() + std::chrono::seconds(after_drawer ? 3 : 0);
    g_capture.path.clear();
    g_sweep.asked = false;
}

void toggle_settings_sweep() {
    toggle_capture(true);
    g_sweep.asked = g_capture.start_at.has_value();
}

double settings_sweep_seconds() {
    // The running sweep keeps its steps: its own steps switch Enhanced graphics off and on.
    const std::size_t steps = g_sweep.running ? g_sweep.steps.size() : sweep_steps().size();

    return static_cast<double>(steps) * kSweepStepS;
}

bool capture_busy() {
    // Asked before every picture's overlay, so the script's capture is known from the first one.
    configure_capture();
    return g_capture.start_at.has_value() || perf_capture::active() || g_capture.scripted;
}

bool capture_pending() {
    return g_capture.start_at.has_value();
}

std::string capture_badge() {
    // Counting down to the start.
    if (g_capture.start_at) {
        const double left =
            std::chrono::duration<double>(*g_capture.start_at - Clock::now()).count();

        return g_capture.wait_for_drawer
                   ? std::string("Recording starts when the menu closes")
                   : std::format("Recording starts in {:.0f}", std::max(left, 0.0) + 0.5);
    }

    // Nothing counting down or running: no badge.
    if (!perf_capture::active()) {
        return {};
    }

    const double length = perf_capture::length_s();
    const double elapsed = perf_capture::elapsed_s();

    // A timed capture past its length is writing its report.
    if (length > 0.0 && elapsed >= length) {
        return "Recording finished, writing the report";
    }

    // A sweep shows which step it is on.
    if (g_sweep.running && g_sweep.step >= 0) {
        return std::format(
            "REC {:.0f} s, step {} of {}: stand still",
            elapsed,
            g_sweep.step + 1,
            g_sweep.steps.size()
        );
    }

    return length > 0.0 ? std::format("REC {:.0f} / {:.0f} s", elapsed, length)
                        : std::format("REC {:.0f} s", elapsed);
}

namespace {

// The graphics settings sweep: one capture as long as all its steps, the first step applied.
void begin_sweep(const Shown& shown, const std::string& path) {
    const std::span<const SweepStep> steps = sweep_steps();

    begin_capture(shown, settings_sweep_seconds() + kSweepHoldS, path);

    // A capture that did not start starts no sweep.
    if (!perf_capture::active()) {
        return;
    }

    g_sweep.running = true;
    g_sweep.steps = steps;
    g_sweep.saved = settings::get();
    g_sweep.step = -1;
    g_sweep.starts.clear();
    g_sweep.compiled_s = 0.0;
    g_sweep.held_s = 0.0;
    g_sweep.seen_s = 0.0;
    g_sweep.done_serial = 0;
    g_sweep.picture_s.assign(steps.size(), {});
    g_sweep.gpu_ms.assign(steps.size(), {});
    sweep_apply(0);
}

// Runs the countdown of a start that was asked for: it waits until the drawer has gone, then
// starts the capture or the sweep.
void count_down(const Shown& shown) {
    // The countdown waits until the drawer has gone; else it runs.
    if (g_capture.wait_for_drawer && (s.menu_open || s.menu_at > 0.0f)) {
        g_capture.start_at =
            Clock::now() + std::chrono::seconds(3);  // counted from when it is gone
    } else {
        g_capture.wait_for_drawer = false;

        // The countdown is over: the capture or the sweep starts.
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): called only while start_at is set
        if (Clock::now() >= *g_capture.start_at) {
            g_capture.start_at.reset();

            // A sweep was asked for, or a plain capture.
            if (g_sweep.asked) {
                g_sweep.asked = false;
                begin_sweep(shown, {});
            } else {
                begin_capture(shown, s.capture_seconds, {});
            }
        }
    }
}

// Steps a running sweep through its settings by the capture's clock, and ends the capture when
// every step has had its time.
void step_sweep() {
    const double now = perf_capture::elapsed_s();

#if defined(OPENRAC_VULKAN)
    // The steps' clock stands still while the workers make pipelines.
    if (const stats::Frame* last = stats::history(0);
        last != nullptr && gl::is_vulkan() && vkgl::pipeline_prewarm_busy()) {
        g_sweep.compiled_s = last->start_s + last->interval_ms / 1000.0;
        g_sweep.held_s = std::min(kSweepHoldS, g_sweep.held_s + now - g_sweep.seen_s);
    }
#endif

    g_sweep.seen_s = now;
    sweep_collect();
    const double at = now - g_sweep.held_s;

    // Every step has had its time: the capture ends before the time kept for waiting.
    if (at >= settings_sweep_seconds()) {
        perf_capture::stop();
    }

    const int last_step = static_cast<int>(g_sweep.steps.size()) - 1;
    const int step = std::min(static_cast<int>(at / kSweepStepS), last_step);

    // Time for the next step.
    if (step != g_sweep.step) {
        sweep_apply(step);
    }

    stats::gauge("settings sweep step", g_sweep.step);
}

}  // namespace

void capture_frame(const Shown& shown) {
    configure_capture();

    // The scripted capture starts at its tick, once.
    if (g_capture.scripted && s.tick >= g_capture.script_frame && !perf_capture::active()) {
        g_capture.scripted = false;

        // The script asked for a sweep, or for a plain capture.
        if (g_capture.script_sweep) {
            begin_sweep(shown, g_capture.script_path);
        } else {
            begin_capture(shown, g_capture.script_seconds, g_capture.script_path);
        }
    }

    // A start was asked for and is counting down.
    if (g_capture.start_at) {
        count_down(shown);
    }

    // A running sweep steps through its settings by the capture's clock.
    if (g_sweep.running && perf_capture::active()) {
        step_sweep();
    }

    // A capture is running, or has finished and waits to be written.
    if (perf_capture::active()) {
        // Opening the drawer pauses the game: the capture ends with what it has.
        if (s.menu_open) {
            perf_capture::stop();
        }

        // A finished capture is written once.
        if (const std::unique_ptr<perf_capture::Recorder> done = perf_capture::take_finished()) {
            finish_capture(shown, *done);
        }
    }
}

}  // namespace openrac::frontend::debug_overlay
