// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The online settings and the native HUD use the same coverage at their own opacity scales.

#include <array>
#include <cstddef>

#include "debug/menu_ui.h"
#include "mpui/badge_sheet.h"
#include "openrac/frame.h"
#include "openrac/mp_badges.h"

namespace openrac::frontend::debug_overlay {
namespace {

// Atlas index belongs to the current menu font set.
using Page = std::array<std::uint8_t, MPUI_SHEET * MPUI_SHEET * 4>;
Page page;
bool pending = false;

int& sheet_index() {
    static int index = -1;
    return index;
}

}  // namespace

int reserve_badges() {
    return ImGui::GetIO().Fonts->AddCustomRectRegular(MPUI_SHEET, MPUI_SHEET);
}

void fill_badges(int rect, unsigned char* pixels, int width) {
    sheet_index() = -1;
    const auto* at = ImGui::GetIO().Fonts->GetCustomRectByIndex(rect);
    // An atlas rebuild can fail under memory pressure.
    if (!pixels || !at || !at->IsPacked()) {
        return;
    }
    constexpr int kChannels = 4;
    for (int y = 0; y < MPUI_SHEET; ++y) {
        for (int x = 0; x < MPUI_SHEET; ++x) {
            const bool covered = mpui_covered(x, y);
            auto* game = page.data() + kChannels * (y * MPUI_SHEET + x);
            auto* menu = pixels + kChannels * ((at->Y + y) * width + at->X + x);
            // The console multiplies tint by the sample divided by 128. The menu divides by 255.
            for (int i = 0; i < 3; ++i) {
                game[i] = 128;
                menu[i] = 255;
            }
            game[3] = covered ? 128 : 0;
            menu[3] = covered ? 255 : 0;
        }
    }
    pending = true;
    sheet_index() = rect;
}

// The menu builds its font atlas before the game window starts recording.
void load_match_badges() {
    if (pending) {
        openrac_frame_picture_set(OPENRAC_BADGE_PICTURE, page.data(), MPUI_SHEET, MPUI_SHEET);
        pending = false;
    }
}

void menu_badge(int icon, ImU32 colour, ImVec2 a, float side) {
    // Hidden cards have no second mark.
    if (sheet_index() < 0 || static_cast<unsigned>(icon) >= MPUI_BADGES) {
        return;
    }
    auto* atlas = ImGui::GetIO().Fonts;
    const auto* at = atlas->GetCustomRectByIndex(sheet_index());
    const float u = static_cast<float>(at->X + icon % MPUI_ACROSS * MPUI_CELL);
    const float v = static_cast<float>(at->Y + icon / MPUI_ACROSS * MPUI_CELL);
    const auto scale = atlas->TexUvScale;
    ImGui::GetWindowDrawList()->AddImage(
        atlas->TexID,
        a,
        {a.x + side, a.y + side},
        {u * scale.x, v * scale.y},
        {(u + static_cast<float>(MPUI_CELL)) * scale.x,
         (v + static_cast<float>(MPUI_CELL)) * scale.y},
        colour
    );
}

}  // namespace openrac::frontend::debug_overlay
