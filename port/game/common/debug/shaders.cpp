// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's shaders section: the GPU programs and their state (debug/overlay.h).

#include <format>
#include <imgui.h>
#include <string>
#include <vector>

#include "debug/overlay.h"
#include "polaris/gpu/stats.h"

namespace openrac::frontend::debug_overlay {

namespace {

// Draws the table row of program `p`: id, name and binds.
void program_row(const renderer::gpu::stats::Program& p) {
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
    text("{} ({} in all)", p.binds, p.binds_total);
}

}  // namespace

void shaders_section() {
    const std::vector<renderer::gpu::stats::Program> programs = renderer::gpu::stats::programs();

    // One row a program, in three columns: id, name, binds.
    if (ImGui::BeginTable("programs", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        // The headers of the three columns.
        for (const char* column : {"id", "program", "binds"}) {
            ImGui::TableSetupColumn(column);
        }

        ImGui::TableHeadersRow();

        // Every program the renderer has.
        for (const renderer::gpu::stats::Program& p : programs) {
            program_row(p);
        }

        ImGui::EndTable();
    }

    const std::vector<std::string>& failures = renderer::gpu::stats::failures();

    // The compile errors are listed under the table.
    if (failures.empty()) {
        text_coloured(kGreen, "every program was built");
    } else {
        text_coloured(kRed, "{} failures:", failures.size());

        // One wrapped line a failure, as the driver wrote it.
        for (const std::string& f : failures) {
            ImGui::TextWrapped("%s", f.c_str());
        }
    }
}

}  // namespace openrac::frontend::debug_overlay
