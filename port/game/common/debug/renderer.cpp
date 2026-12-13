// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's renderer section: the GPU, the frame's counters and the renderer's passes,
// each of which it can hide (debug/overlay.h).

#include "renderer/renderer.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <imgui.h>
#include <string>
#include <utility>
#include <vector>

#include "common/stats.h"
#include "debug/overlay.h"
#include "renderer/gl/gl_stats.h"
#include "renderer/settings/render_opt.h"

namespace openrac::frontend::debug_overlay {

namespace {

// The passes, averaged over the frames of the last half second whose GPU times are back.
struct Pass {
    double cpu = 0.0, gpu = 0.0;             // Summed CPU and GPU milliseconds.
    std::uint64_t draws = 0, triangles = 0;  // Summed draw calls and triangles.
    int frames = 0, gpu_frames = 0;          // Frames summed, and those with a GPU time.
};

// Shows the last frame's counters: draw calls, triangles, uploads, program changes and binds.
void frame_counters() {
    const stats::Frame* f = stats::history(0);

    // The last frame's counters; none before the first frame.
    if (f != nullptr) {
        // Reads one counter of the last frame.
        const auto c = [&](stats::Counter counter) {
            return f->counters[static_cast<std::size_t>(counter)];
        };
        text(
            "{} draw calls   {} triangles",
            c(stats::Counter::DrawCalls),
            c(stats::Counter::Triangles)
        );
        text(
            "{} texture uploads ({:.1f} KB)   {:.1f} KB of buffers",
            c(stats::Counter::TextureUploads),
            // Bytes to KB: 1024 bytes a KB.
            static_cast<double>(c(stats::Counter::TextureUploadBytes)) / 1024.0,
            static_cast<double>(c(stats::Counter::BufferUploadBytes)) / 1024.0
        );
        text(
            "{} program changes   {} framebuffer binds",
            c(stats::Counter::ProgramBinds),
            c(stats::Counter::FramebufferBinds)
        );
    }
}

// Returns each renderer pass's sums over the frames of the last half second, in the order the
// passes were first seen.
std::vector<std::pair<std::string, Pass>> recent_passes() {
    std::vector<std::pair<std::string, Pass>> passes;
    const stats::Frame* newest = stats::history(0);

    // From the newest frame back, until the history ends or a frame is over half a second old.
    for (std::size_t back = 0; back < stats::history_size(); ++back) {
        const stats::Frame* h = stats::history(back);

        // 0.5 is the half second the averages cover.
        if (h == nullptr || newest == nullptr || newest->start_s - h->start_s > 0.5) {
            break;
        }

        // Each pass of the frame adds to its row, found by name or added.
        for (const stats::Section& section : h->sections) {
            // A pass is a section at depth 1; deeper sections are parts of one.
            if (section.depth != 1) {
                continue;
            }

            auto found = std::find_if(passes.begin(), passes.end(), [&](const auto& p) {
                return p.first == std::string_view(section.name);
            });

            // A pass seen for the first time gets a row of its own.
            if (found == passes.end()) {
                passes.emplace_back(section.name, Pass{});
                found = passes.end() - 1;
            }

            Pass& p = found->second;

            p.cpu += section.cpu_ms;
            p.draws += section.draw_calls;
            p.triangles += section.triangles;
            p.frames++;

            // A negative GPU time is a timer query that has not answered yet.
            if (section.gpu_ms >= 0.0) {
                p.gpu += section.gpu_ms;
                p.gpu_frames++;
            }
        }
    }

    return passes;
}

// Draws the table row of the pass `name`: its box that hides it, and its averages from `passes`.
void pass_row(const std::string& name, const std::vector<std::pair<std::string, Pass>>& passes) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(name.c_str());
    ImGui::TableNextColumn();
    bool on = !s.hidden.contains(name);

    ImGui::PushID(name.c_str());

    // A pass in s.hidden is not drawn; the box adds or removes it.
    if (ImGui::Checkbox("##on", &on)) {
        // Ticked again: the pass draws.
        if (on) {
            s.hidden.erase(name);
        } else {
            s.hidden.insert(name);
        }
    }

    ImGui::PopID();
    const auto found =
        std::find_if(passes.begin(), passes.end(), [&](const auto& p) { return p.first == name; });

    // A pass with no section in the last half second drew nothing to average.
    if (found == passes.end() || found->second.frames == 0) {
        ImGui::TableNextColumn();
        ImGui::TextDisabled("not drawn");
        return;
    }

    const Pass& p = found->second;

    ImGui::TableNextColumn();
    text("{}", p.draws / static_cast<std::uint64_t>(p.frames));
    ImGui::TableNextColumn();
    text("{}", p.triangles / static_cast<std::uint64_t>(p.frames));
    ImGui::TableNextColumn();
    text("{:.2f}", p.cpu / p.frames);
    ImGui::TableNextColumn();

    // No GPU time came back for this pass: a dash.
    if (p.gpu_frames > 0) {
        text("{:.2f}", p.gpu / p.gpu_frames);
    } else {
        ImGui::TextDisabled("-");
    }
}

// Draws a box for each render optimisation, and the button that puts them all back.
void optimisation_switches() {
    // Each render optimisation, switched off or on again while the game runs: a device without
    // adb can then tell which one a drawing bug follows.
    if (ImGui::TreeNode("Render optimisations")) {
        // One box an optimisation, with its description as the tooltip.
        for (const renderer::render_opt::Entry& e : renderer::render_opt::entries()) {
            bool on = renderer::render_opt::enabled(e.opt);
            const std::string name(e.name);

            // A click switches the optimisation at once.
            if (ImGui::Checkbox(name.c_str(), &on)) {
                renderer::render_opt::set(e.opt, on);
            }

            ImGui::SetItemTooltip(
                "%.*s", static_cast<int>(e.description.size()), e.description.data()
            );
        }

        // One button undoes every change made here.
        if (ImGui::Button("all back to default")) {
            renderer::render_opt::reset();
        }

        ImGui::TreePop();
    }
}

// Shows the window's and the picture's sizes, the textures, the shader programs used and the
// counts of the 2D path.
void sizes_and_counts(const Shown& shown) {
    text(
        "window {} x {}   picture {} x {} at {},{}",
        shown.window_width,
        shown.window_height,
        shown.box_width,
        shown.box_height,
        shown.box_x,
        shown.box_y
    );
    text(
        "frame buffer {} x {}   last world {} x {}",
        shown.frame_width,
        shown.frame_height,
        shown.last_world_width,
        shown.last_world_height
    );
    const renderer::gl_stats::Textures textures = renderer::gl_stats::textures();

    // NOLINTBEGIN(cppcoreguidelines-pro-type-const-cast): Renderer::textures() is not const
    text(
        "GL textures {} ({})   texture pool {} entries",
        textures.count,
        megabytes(textures.bytes),
        // No renderer, no pool: 0. textures() is not const, so the const_cast reads it.
        shown.renderer != nullptr
            ? const_cast<renderer::Renderer*>(shown.renderer)->textures().size()
            : 0
    );
    // NOLINTEND(cppcoreguidelines-pro-type-const-cast)
    int used = 0;
    const std::vector<renderer::gl_stats::Program> programs = renderer::gl_stats::programs();

    // A program bound at least once this frame counts as used.
    for (const renderer::gl_stats::Program& p : programs) {
        used += p.binds > 0 ? 1 : 0;
    }

    text("shader programs {} ({} used this frame)", programs.size(), used);
    text(
        "2D path {} bytes   native 2D quads {}   effect quads {}   strips {}",
        s.counts.packet_bytes,
        s.counts.ui_quads,
        s.counts.effect_quads,
        s.counts.strips
    );
    text("layers the game drew: {:#x}", s.draws);
}

}  // namespace

void renderer_section(const Shown& shown) {
    // hidden: Photo mode waits for a later release; the freecam is back until then.
    // if (ImGui::Button(s.photo.on ? "Leave photo mode" : "Photo mode")) {
    //     s.photo.on ? leave_photo_mode() : enter_photo_mode();
    // }
    // hidden end
    // The freecam's controls fold away under their own header.
    if (ImGui::CollapsingHeader("Freecam")) {
        camera_tools_controls();
    }

    const renderer::gl_stats::Info& info = renderer::gl_stats::info();

    text("{}", info.renderer);
    text_coloured(kDim, "{} | OpenGL {} | GLSL {}", info.vendor, info.version, info.glsl);

    // A software rasteriser makes every time below meaningless for a player's GPU.
    if (info.software) {
        text_coloured(kRed, "A SOFTWARE RASTERISER: no GPU is drawing this");
    } else {
        text_coloured(kGreen, "hardware renderer");
    }

    ImGui::SameLine();
    text_coloured(kDim, "| GPU timer queries {}", info.timer_queries ? "yes" : "no");
    frame_counters();

    const std::vector<std::pair<std::string, Pass>> passes = recent_passes();

    // One row for each of the renderer's passes, in six columns, with a box that hides it.
    if (shown.renderer != nullptr
        && ImGui::BeginTable("passes", 6, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("pass");
        ImGui::TableSetupColumn("on");
        ImGui::TableSetupColumn("draws");
        ImGui::TableSetupColumn("triangles");
        ImGui::TableSetupColumn("CPU ms");
        ImGui::TableSetupColumn("GPU ms");
        ImGui::TableHeadersRow();

        // The passes in the order the renderer lists them.
        for (const auto& r : shown.renderer->renderers()) {
            pass_row(r->name(), passes);
        }

        ImGui::EndTable();
    }

    ImGui::Checkbox("wireframe", &s.wireframe);

    optimisation_switches();
    sizes_and_counts(shown);
}

}  // namespace openrac::frontend::debug_overlay
