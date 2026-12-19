// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's game section: the level, the camera, the pad, the functions without C that
// were called, and the probes (debug/overlay.h).

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <imgui.h>
#include <string>

#include "common/stats.h"
#include "debug/overlay.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

namespace openrac::frontend::debug_overlay {

namespace {

// Shows the game, the level, the tick and game mode, the bolts, and the state the game's host C
// reports.
void level_rows() {
    // No level loaded means the boot program runs: the title and the menus.
    const std::string level = openrac_game_has_level(s.level)
                                  ? std::format("{} {}", s.level, openrac_game_level_name(s.level))
                                  : std::string("none (the boot program: title, menus)");
    text("{}   level {}", s.game, level);
    std::uint32_t mode = 0;

    // The game mode comes from the game's own reader, else the front end's address of it.
    if (openrac_game_mode != nullptr && openrac_game_mode(&mode) != 0) {
        text("tick {}   game mode {}", s.tick, mode);
    } else if (const openrac_front_end* fe = openrac_game_front_end;
               fe != nullptr && fe->game_mode != 0) {
        // A game with no reader names the word that holds the mode.
        text("tick {}   game mode {}", s.tick, read<std::int32_t>(fe->game_mode));
    } else {
        // A game that says neither shows the tick alone.
        text("tick {}", s.tick);
    }

    // Bolts are shown only in a level, by a game that can read them.
    if (openrac_game_bolts != nullptr && openrac_game_has_level(s.level)) {
        text("bolts {}", openrac_game_bolts());
    }

    // What the game's host C says of its state (OPENRAC_STATE_DUMP's members): rac3's front-end
    // mode and state, the level words, a level's mode.
    if (const openrac_game_tools* tools = openrac_game_tools_host;
        tools != nullptr && tools->state_json != nullptr) {
        // The JSON text, 2048 bytes at most; kept between frames.
        static char members[2048];

        ImGui::SetNextItemOpen(true, ImGuiCond_Once);

        // An empty answer shows no tree.
        if (tools->state_json(members, sizeof members) > 0 && ImGui::TreeNode("game state")) {
            ImGui::TextWrapped("%s", members);
            ImGui::TreePop();
        }
    }
}

// Shows the camera of `shown` (the freecam's when it is on, else the game's), its direction, field
// of view and fog, and the button that copies the freecam's place.
void camera_rows(const Shown& shown) {
    const host::GameState& g = s.state;
    // With the freecam on, its camera is shown instead of the game's.
    const auto* freecam = shown.freecam ? shown.camera : nullptr;
    const auto position = freecam ? freecam->position : g.camera_position;
    const auto forward = freecam ? camera_forward(*freecam) : g.forward;
    // A projection's first and sixth elements are 1 over the tangent of half the field of view.
    const float fov_x = freecam ? 1.0f / std::abs(freecam->projection[0]) : g.tan_half_fov_x;
    const float fov_y = freecam ? 1.0f / std::abs(freecam->projection[5]) : g.tan_half_fov_y;

    text(
        "{} {:.2f} {:.2f} {:.2f}",
        freecam ? "freecam" : "camera",
        position[0],
        position[1],
        position[2]
    );
    text(
        "  forward {:.3f} {:.3f} {:.3f}   tan fov {:.3f} x {:.3f}",
        forward[0],
        forward[1],
        forward[2],
        fov_x,
        fov_y
    );

    // The freecam's place and direction go to the clipboard as JSON.
    if (freecam && ImGui::Button("Copy freecam JSON")) {
        const auto json = std::format(
            "{{\"position\":[{},{},{}],\"forward\":[{},{},{}]}}",
            position[0],
            position[1],
            position[2],
            forward[0],
            forward[1],
            forward[2]
        );
        ImGui::SetClipboardText(json.c_str());
    }

    text(
        "  fog {:.0f} {:.0f} {:.0f} from {:.0f} to {:.0f}",
        // The fog colour is 0 to 1; 255 shows it as bytes.
        g.fog_colour[0] * 255.0f,
        g.fog_colour[1] * 255.0f,
        g.fog_colour[2] * 255.0f,
        g.fog_near,
        g.fog_far
    );
}

// Shows the pad's buttons held and its sticks.
void pad_rows() {
    std::string held;

    // The names of the buttons held, one bit a button.
    for (std::size_t bit = 0; bit < kButtonNames.size(); ++bit) {
        // The pad's bits are 0 while a button is held (assumed).
        if ((s.buttons & (1u << bit)) == 0) {
            held += (held.empty() ? "" : " ") + std::string(kButtonNames[bit]);
        }
    }

    text("pad {:#06x} {}", s.buttons, held.empty() ? "(nothing held)" : held);
    // The analog bytes hold the right stick first, then the left.
    text(
        "  left stick {} {}   right stick {} {}", s.analog[2], s.analog[3], s.analog[0], s.analog[1]
    );
}

// Shows up to the first 64 functions with no C that were called, with their call counts.
void missing_function_list() {
    unsigned long count = 0;

    // 64 rows at most; the list stops early where the functions end.
    for (unsigned i = 0; i < 64; ++i) {
        const char* name = openrac_guest_missing_at(i, &count);

        // No more functions.
        if (name == nullptr) {
            break;
        }

        text("{:8} {}", count, name);
    }
}

// Shows the calls into functions that have no C, and up to 64 of those functions.
void missing_function_rows() {
    unsigned functions = 0;
    const unsigned long calls = openrac_guest_missing_calls(&functions);

    // A call into a function with no C is a gap in the port, so any shows red.
    if (functions == 0) {
        text_coloured(kGreen, "no function without C was called");
    } else {
        text_coloured(kRed, "{} calls to {} functions without C", calls, functions);

        // The functions and their call counts, up to the first 64.
        if (ImGui::TreeNode("the functions")) {
            missing_function_list();
            ImGui::TreePop();
        }
    }
}

// Draws the cheats the game's host C offers: give everything, full health, and go to a place.
void cheat_buttons() {
    // The cheats a game's host C offers; each button shows only when the game has it.
    if (const openrac_game_tools* tools = openrac_game_tools_host; tools != nullptr) {
        // Gives everything the game can give.
        if (tools->give != nullptr && ImGui::Button("give everything")
            && tools->give("everything") < 0) {
            tools->give("all");
        }

        // Heals the hero, on the same line.
        if (tools->heal != nullptr) {
            ImGui::SameLine();

            // The heal runs on the click.
            if (ImGui::Button("full health")) {
                tools->heal();
            }
        }

        // The place typed in, kept between frames.
        static float place[3]{};

        // Moves the hero to the place typed in.
        if (tools->teleport != nullptr) {
            ImGui::InputFloat3("place", place);
            ImGui::SameLine();

            // The move runs on the click.
            if (ImGui::Button("go there")) {
                tools->teleport(place);
            }
        }
    }
}

// Draws the probes' switches, one box a probe.
void probe_switches() {
    // The probes switch on and off here as their OPENRAC_* variables do at start.
    if (ImGui::TreeNode("probes (the OPENRAC_* switches)")) {
        // One box a probe, its description as the tooltip.
        for (stats::Probe* p : stats::probes()) {
            ImGui::Checkbox(p->variable, &p->on);

            // The tooltip says what the probe does.
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", p->what);
            }
        }

        // A probe joins the list the first time its code asks for it (common/stats.h).
        if (stats::probes().empty()) {
            ImGui::TextDisabled("none read yet");
        }

        ImGui::TreePop();
    }
}

}  // namespace

void game_section(const Shown& shown) {
    level_rows();

    // The hero's place (its matrix's translation row) and its state byte at +0x20 (assumed).
    if (const host::LiveMoby* h = hero()) {
        text(
            "hero {:.2f} {:.2f} {:.2f}   state {}",
            h->matrix[12],
            h->matrix[13],
            h->matrix[14],
            read<std::uint8_t>(h->address + 0x20)
        );
    } else {
        ImGui::TextDisabled("no hero moby");
    }

    camera_rows(shown);
    pad_rows();
    missing_function_rows();

    text_coloured(kDim, "a fault in the game's code ends the program: its report is in the log");

    cheat_buttons();
    probe_switches();
}

}  // namespace openrac::frontend::debug_overlay
