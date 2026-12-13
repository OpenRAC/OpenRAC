// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's frame section: the tick and frame rates, the frame times' plots and where a
// frame's time goes, averaged over the last second (debug/overlay.h).

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <imgui.h>
#include <string>

#include "common/stats.h"
#include "debug/overlay.h"
#include "renderer/gl/gl_stats.h"

namespace openrac::frontend::debug_overlay {

namespace {

// Turns the sums in `a` into averages: a frame's, a tick's, and the GPU's over the frames that
// have its time. `span` is the milliseconds the frames covered; `gpu` the sum of their GPU times.
void to_averages(Averages& a, double span, double gpu) {
    // The sums become averages a frame; 1000 turns milliseconds into a rate a second.
    if (a.frames > 0 && span > 0.0) {
        a.fps = 1000.0 * a.frames / span;
        a.tps = 1000.0 * a.ticks / span;
        a.frame_ms /= a.frames;
        a.prepare_ms /= a.frames;
        a.render_ms /= a.frames;
        a.present_ms /= a.frames;
        a.overlay_ms /= a.frames;
        a.swap_ms /= a.frames;
    }

    // The game's time, the scene read and the wait are averaged a tick, not a frame.
    if (a.ticks > 0) {
        a.game_ms /= a.ticks;
        a.scene_ms /= a.ticks;
        a.wait_ms /= a.ticks;
    }

    // Only the frames with a GPU time count toward its average; it stays unset with none.
    if (a.gpu_frames > 0) {
        a.gpu_ms = gpu / a.gpu_frames;
    }
}

// Draws the plots of the frame times and of the game's time of each tick, oldest left. `tick_ms`
// is the game's tick period in milliseconds.
void frame_plots(double tick_ms) {
    // The frame times, oldest left; and the game's own time of each tick.
    // Each plot holds 240 values: four seconds at 60 frames a second.
    static std::array<float, 240> frame_ms{};
    static std::array<float, 240> game_ms{};
    const std::size_t n = std::min<std::size_t>(frame_ms.size(), stats::history_size());
    std::size_t ticks = 0;

    // The plot reads left to right, so the oldest frame of the n goes first.
    for (std::size_t i = 0; i < n; ++i) {
        const stats::Frame* f = stats::history(n - 1 - i);

        // A missing frame shows as 0 ms.
        frame_ms[i] = f != nullptr ? static_cast<float>(f->interval_ms) : 0.0f;
    }

    // The newest ticks fill the plot from its right end, until it is full or the history ends.
    for (std::size_t back = 0; back < stats::history_size() && ticks < game_ms.size(); ++back) {
        const stats::Frame* f = stats::history(back);

        // Only frames that ran a tick have a game time.
        if (f != nullptr && f->kind == stats::FrameKind::Tick) {
            game_ms[game_ms.size() - 1 - ticks++] = static_cast<float>(f->game_ms);
        }
    }

    // The frame plot's top is two ticks, or 10 ms at least; plot size in unscaled pixels.
    const float top = static_cast<float>(std::max(2.0 * tick_ms, 10.0));

    ImGui::PlotLines(
        "##frame",
        frame_ms.data(),
        static_cast<int>(n),
        0,
        std::format("frame, 0-{:.0f} ms", top).c_str(),
        0.0f,
        top,
        ImVec2(dp(300.0f), dp(44.0f))
    );
    // Scaled to its own worst: the game's code takes a small part of a tick on a PC.
    float game_top = 0.5f;

    // A quarter of headroom over the worst tick, and at least 0.5 ms.
    for (std::size_t i = game_ms.size() - ticks; i < game_ms.size(); ++i) {
        game_top = std::max(game_top, game_ms[i] * 1.25f);
    }

    ImGui::PlotHistogram(
        "##game",
        game_ms.data() + (game_ms.size() - ticks),
        static_cast<int>(ticks),
        0,
        std::format("game tick, 0-{:.1f} ms", game_top).c_str(),
        0.0f,
        game_top,
        ImVec2(dp(300.0f), dp(34.0f))
    );
}

// Draws where a frame's time goes, one row a part, from the averages `a`.
void time_table(const Averages& a) {
    // Where a frame's time goes, one row a part, name and time.
    if (ImGui::BeginTable("split", 2, ImGuiTableFlags_SizingFixedFit)) {
        row("game tick (the decompiled C)", std::format("{:6.2f} ms / tick", a.game_ms));
        row("scene read from memory", std::format("{:6.2f} ms / tick", a.scene_ms));
        row("blend between ticks", std::format("{:6.2f} ms / frame", a.prepare_ms));
        row("render submission (CPU)", std::format("{:6.2f} ms / frame", a.render_ms));

        // The GPU time is negative until a timer query has answered.
        if (a.gpu_ms >= 0.0) {
            row("GPU (timer queries)", std::format("{:6.2f} ms / frame", a.gpu_ms));
        } else {
            // A driver with no timer queries never measures the GPU.
            row("GPU",
                renderer::gl_stats::info().timer_queries ? "no result yet"
                                                         : "not measured: no timer queries");
        }

        row("present + overlay",
            std::format("{:6.2f} + {:.2f} ms / frame", a.present_ms, a.overlay_ms));
        row("swap and frame pacing", std::format("{:6.2f} ms / frame", a.swap_ms));
        row("wait for the next tick", std::format("{:6.2f} ms / tick", a.wait_ms));
        ImGui::EndTable();
    }
}

}  // namespace

Averages averages() {
    Averages a;
    const stats::Frame* newest = stats::history(0);

    // No frame has been recorded yet: every average stays at its start.
    if (newest == nullptr) {
        return a;
    }

    double gpu = 0.0;
    double span = 0.0;

    // From the newest frame back, until the history ends or a frame started over a second ago.
    for (std::size_t back = 0; back < stats::history_size(); ++back) {
        const stats::Frame* f = stats::history(back);

        // The averages cover one second: 1.0 is that second.
        if (f == nullptr || newest->start_s - f->start_s > 1.0) {
            break;
        }

        a.frames++;
        span += f->interval_ms;
        a.frame_ms += f->interval_ms;
        a.worst_ms = std::max(a.worst_ms, f->interval_ms);
        a.prepare_ms += f->cpu_ms("prepare");
        a.render_ms += f->cpu_ms("render");
        a.present_ms += f->cpu_ms("present");
        a.overlay_ms += f->cpu_ms("overlay");
        a.swap_ms += f->cpu_ms("swap");

        // The game's code and the scene read run only on a frame that ran a tick.
        if (f->kind == stats::FrameKind::Tick) {
            a.ticks++;
            a.game_ms += f->game_ms;
            a.scene_ms += f->cpu_ms("scene");
        }

        a.wait_ms += f->cpu_ms("wait");

        // A GPU time counts only once all of the frame's timer queries have answered.
        if (const double g = f->gpu_ms(); g >= 0.0 && f->pending_gpu == 0) {
            gpu += g;
            a.gpu_frames++;
        }
    }

    to_averages(a, span, gpu);

    return a;
}

void frame_section(const Shown& shown, const Averages& a) {
    const double tick_ms = shown.tick_period * 1000.0;

    // The game's own rate is 1 over its tick period; a period of 0 shows 0.
    text(
        "{:.1f} ticks/s (the game's {:.0f})   {:.1f} frames/s shown",
        a.tps,
        shown.tick_period > 0.0 ? 1.0 / shown.tick_period : 0.0,
        a.fps
    );

    // A worst frame over one and a half ticks (or 1.5 ms) is a hitch, so it shows red.
    if (a.worst_ms > 1.5 * std::max(tick_ms, 1.0)) {
        text_coloured(
            kRed, "frame {:.2f} ms average, {:.2f} ms worst (last second)", a.frame_ms, a.worst_ms
        );
    } else {
        text("frame {:.2f} ms average, {:.2f} ms worst (last second)", a.frame_ms, a.worst_ms);
    }

    frame_plots(tick_ms);
    time_table(a);

    const stats::Frame* last = stats::history(0);

    // With no tick or no frame yet, the ratio shows 0 and the last frame "-".
    text(
        "frames per tick {:.2f}   last: {} alpha {:.3f}",
        a.ticks > 0 ? static_cast<double>(a.frames) / a.ticks : 0.0,
        last != nullptr ? stats::frame_kind_name(last->kind) : "-",
        last != nullptr ? static_cast<double>(last->alpha) : 0.0
    );
    text(
        "between-tick frames {}   vsync {}   refresh {}",
        shown.interpolating ? "on" : "off (one frame a tick)",
        shown.vsync ? "on" : "off",
        // A refresh interval of 0 means the display did not say its rate.
        shown.refresh_interval > 0.0 ? std::format(
                                           "{:.2f} ms ({:.0f} Hz)",
                                           shown.refresh_interval * 1000.0,
                                           1.0 / shown.refresh_interval
                                       )
                                     : std::string("unknown")
    );
    text(
        "frame cost before swap {:.2f} ms   process CPU {:.0f}% of a core",
        // Seconds to milliseconds, and a fraction of a core to a percent.
        shown.cost * 1000.0,
        s.cpu_load * 100.0
    );
}

}  // namespace openrac::frontend::debug_overlay
