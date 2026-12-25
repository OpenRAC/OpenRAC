// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the debug overlay draws over the game's picture (debug/overlay.h): the selected moby's
// marker and the mobys' labels; and the notifications of what stands: a game paused or slowed, a
// recording, a mod's line.

#include <algorithm>
#include <cstdint>
#include <format>
#include <imgui.h>
#include <iterator>
#include <string>

#include "debug/overlay.h"
#include "frontend/shortcuts.h"
#include "mods.h"
#include "polaris/core/math.h"

namespace openrac::frontend::debug_overlay {

namespace {

// Takes a point of the game's world to the picture's place in the window, with the camera the
// picture was drawn with.
struct Projector {
    renderer::Mat4 clip_from_world;  // the camera's projection times its view
    float x, y, width, height;       // the picture, in ImGui's coordinates (top left origin)

    // Sets `out` to where the world point (wx, wy, wz) is in the window. Returns false, leaving
    // `out` alone, for a point behind the camera or outside the picture.
    bool project(float wx, float wy, float wz, ImVec2& out) const {
        const renderer::Mat4& m = clip_from_world;
        const float cx = m[0] * wx + m[4] * wy + m[8] * wz + m[12];
        const float cy = m[1] * wx + m[5] * wy + m[9] * wz + m[13];
        const float cw = m[3] * wx + m[7] * wy + m[11] * wz + m[15];

        // A point at or behind the camera's plane has no place in the picture (w near 0 or below).
        if (cw <= 0.001f) {
            return false;
        }

        const float nx = cx / cw;
        const float ny = cy / cw;

        // Clip space runs from -1 to 1 on each axis; past that the point is off the picture.
        if (nx < -1.0f || nx > 1.0f || ny < -1.0f || ny > 1.0f) {
            return false;
        }

        // From -1..1 to 0..1, with y turned over: clip space's y goes up, ImGui's goes down.
        out = ImVec2(x + (nx * 0.5f + 0.5f) * width, y + (1.0f - (ny * 0.5f + 0.5f)) * height);

        return true;
    }
};

// Shows the card for the pause or the slowed speed the keys have set, or takes it away. `keys`
// says whether the keys are the way to change them (no drawer).
void speed_notification(bool keys) {
    // Photo mode holds the game on purpose and has its own bar: no card about it.
    // NOLINTNEXTLINE(bugprone-branch-clone): photo mode and full speed both mean no card
    if (s.photo.on) {
        dismiss("status.speed");
    } else if (s.paused) {
        // A paused game keeps its card until it runs again.
        notify({
            .id = "status.speed",
            .title = "Paused",
            // With no keys, the drawer's rows say how to resume, so the card has no text.
            .text = keys ? std::format(
                               "{} resumes, {} runs one tick",
                               shortcuts::label(shortcuts::Id::Pause),
                               shortcuts::label(shortcuts::Id::StepTick)
                           )
                         : "",
            .tone = Tone::Warning,
            .seconds = 0.0,
        });
    } else if (s.stretch != 1.0) {
        // A game slowed by the keys runs at 1 over the stretch.
        notify({
            .id = "status.speed",
            .title = std::format("Speed 1/{}", static_cast<int>(s.stretch)),
            // With no keys, the drawer's rows change the speed, so the card has no text.
            .text = keys ? std::format(
                               "{} faster, {} slower",
                               shortcuts::label(shortcuts::Id::Faster),
                               shortcuts::label(shortcuts::Id::Slower)
                           )
                         : "",
            .tone = Tone::Warning,
            .seconds = 0.0,
        });
    } else {
        // Running at full speed: no card.
        dismiss("status.speed");
    }
}

// Shows, changes or takes away the mods' cards (openrac_api.play_card) that changed.
void mod_cards() {
    // The mods' cards (openrac_api.play_card) that changed.
    for (mods::ModCard& c : mods::take_mod_cards()) {
        // A card with no title is the mod taking its card away.
        if (c.title.empty()) {
            dismiss(c.id);
            continue;
        }

        // The tones in the order of the card's icon number; a number past the end is the last.
        static constexpr Tone kTones[] =
            {Tone::Info, Tone::Done, Tone::Warning, Tone::Error, Tone::Bolt};
        notify({
            .id = std::move(c.id),
            .title = std::move(c.title),
            .text = std::move(c.text),
            .tone = kTones[std::min<std::size_t>(c.icon, std::size(kTones) - 1)],
            .seconds = c.seconds,
            .progress = c.progress,
        });
    }
}

}  // namespace

void picture_marks(const Shown& shown) {
    // Nothing to mark without a picture, or with labels off and no moby selected.
    if (shown.camera == nullptr || shown.box_width <= 0 || (!s.labels && s.selected == 0)) {
        return;
    }

    const ImGuiIO& io = ImGui::GetIO();
    // The box is in framebuffer pixels; a display that gives no scale counts as 1 to 1.
    const float scale = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
    Projector p;

    p.clip_from_world = renderer::multiply(shown.camera->projection, shown.camera->view);
    p.x = static_cast<float>(shown.box_x) / scale;
    p.width = static_cast<float>(shown.box_width) / scale;
    p.height = static_cast<float>(shown.box_height) / scale;
    // The box counts rows from the window's bottom, as OpenGL does; it is centred, so the same.
    p.y = static_cast<float>(shown.window_height - shown.box_y - shown.box_height) / scale;
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const host::LiveMoby* h = hero();

    // Every live moby gets a mark when it is selected, or a label when labels are on.
    for (const host::LiveMoby& m : s.state.mobys) {
        ImVec2 at;

        // A moby behind the camera or off the picture gets nothing.
        if (!p.project(m.matrix[12], m.matrix[13], m.matrix[14], at)) {
            continue;
        }

        const bool selected = m.address == s.selected;

        // The selected moby gets a yellow ring: 14 pixels across, 24 segments, 2 pixels thick.
        if (selected) {
            draw->AddCircle(at, 14.0f, IM_COL32(255, 230, 80, 255), 24, 2.0f);
        }

        // A label for the selected moby, and with labels on for each one near the hero (or all).
        if (selected || (s.labels && (h == nullptr || distance(m, *h) <= s.radius))) {
            const std::string name = class_name(m.class_id);

            // A class with no known name shows its number alone.
            const std::string label = name.empty() ? std::format("{}", m.class_id)
                                                   : std::format("{} {}", m.class_id, name);
            // A white dot, then the label over a black shadow one pixel right and one down.
            draw->AddCircleFilled(at, 2.5f, IM_COL32(255, 255, 255, 220));
            draw->AddText(ImVec2(at.x + 7.0f, at.y - 5.0f), IM_COL32(0, 0, 0, 255), label.c_str());
            draw->AddText(
                ImVec2(at.x + 6.0f, at.y - 6.0f),
                // The selected moby's label is yellow like its ring; the others white.
                selected ? IM_COL32(255, 230, 80, 255) : IM_COL32(255, 255, 255, 255),
                label.c_str()
            );
        }
    }
}

// What stands, as notifications kept while it lasts: the pause and the speed the keys have set (a
// game standing still or running at a quarter speed with nothing saying why is a puzzle), a
// recording, a mod's line.
void status_notifications() {
    // With the drawer, without the keys: its rows change them.
    const bool keys = !drawer_possible();

    speed_notification(keys);

    // A recording or a capture in progress keeps its card while it runs.
    if (const std::string capture = capture_badge(); !capture.empty()) {
        notify({.id = "status.capture", .title = capture, .tone = Tone::Live, .seconds = 0.0});
    } else {
        dismiss("status.capture");
    }

    // A mod's line (openrac_api.play_notice): a party waiting for its players.
    if (const std::string line = mods::play_notice(); !line.empty()) {
        notify({.id = "status.mod", .title = line, .tone = Tone::Info, .seconds = 0.0});
    } else {
        dismiss("status.mod");
    }

    mod_cards();
}

}  // namespace openrac::frontend::debug_overlay
