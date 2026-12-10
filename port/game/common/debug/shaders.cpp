// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's shaders section: the GL programs, their state, and reloading them from their
// source folder (debug/overlay.h).

#include <format>
#include <imgui.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/env.h"
#include "common/stats.h"
#include "debug/overlay.h"
#include "renderer/gl/gl_stats.h"

namespace openrac::frontend::debug_overlay {

std::string shader_root() {
    const std::optional<std::string_view> named = env::value(env::Var::ShaderDir);

    // OPENRAC_SHADER_DIR wins over the folder the build read the shaders from.
    return named ? std::string(*named) : stats::shader_root();
}

namespace {

// Draws the table row of program `p`: id, name, status, binds and its reload button, which reads
// its files again from `root`.
void program_row(const renderer::gl_stats::Program& p, const std::string& root) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    text("{}", p.id);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(p.name.c_str());

    // The name's tooltip gives the files a program read from the source folder.
    if (ImGui::IsItemHovered() && !p.vertex_file.empty()) {
        ImGui::SetTooltip("%s\n%s", p.vertex_file.c_str(), p.fragment_file.c_str());
    }

    ImGui::TableNextColumn();

    // A linked program shows its last reload's status after it.
    if (p.linked) {
        text_coloured(kGreen, "linked{}", p.reload_status.empty() ? "" : ", " + p.reload_status);
    } else {
        text_coloured(kRed, "NOT linked");
    }

    ImGui::TableNextColumn();
    text("{} ({} in all)", p.binds, p.binds_total);
    ImGui::TableNextColumn();
    ImGui::PushID(static_cast<int>(p.id));

    // Only a program with both files on disk can be read again.
    if (!p.vertex_file.empty() && !p.fragment_file.empty() && ImGui::SmallButton("reload")) {
        renderer::gl_stats::reload(p.id, root, s.message);
    }

    ImGui::PopID();
}

}  // namespace

void shaders_section() {
    const std::string root = shader_root();
    const std::vector<renderer::gl_stats::Program> programs = renderer::gl_stats::programs();

    // The button reads every program's files again from the source folder.
    if (ImGui::Button("reload all from disk")) {
        std::string message;
        const int done = renderer::gl_stats::reload_all(root, message);

        // The reload's own message, when it has one, goes on a line under the count.
        s.message =
            std::format("{} programs reloaded{}", done, message.empty() ? "" : "\n" + message);
    }

    ImGui::SameLine();
    // A build with no shaders built in has no folder to name.
    text_coloured(kDim, "{}", root.empty() ? "no source folder" : root);

    // One row a program, in five columns: id, name, status, binds, the reload button.
    if (ImGui::BeginTable("programs", 5, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        // The headers of the five columns; the last one holds the buttons.
        for (const char* column : {"id", "program", "status", "binds", ""}) {
            ImGui::TableSetupColumn(column);
        }

        ImGui::TableHeadersRow();

        // Every program the renderer made, linked or not.
        for (const renderer::gl_stats::Program& p : programs) {
            program_row(p, root);
        }

        ImGui::EndTable();
    }

    const std::vector<std::string>& failures = renderer::gl_stats::failures();

    // The compile and link errors are listed under the table.
    if (failures.empty()) {
        text_coloured(kGreen, "every shader compiled and every program linked");
    } else {
        text_coloured(kRed, "{} failures:", failures.size());

        // One wrapped line a failure, as the GL driver wrote it.
        for (const std::string& f : failures) {
            ImGui::TextWrapped("%s", f.c_str());
        }
    }
}

}  // namespace openrac::frontend::debug_overlay
