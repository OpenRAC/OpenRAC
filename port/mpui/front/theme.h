// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The online front end's look: Up Your Arsenal's own menu palette and measures, in one place so
// every screen agrees. Colours are the game's gold, its amber panels and its bar; the greys, greens
// and reds are set beside them for what the original screens never showed.

#pragma once

#include "mpui/front/geometry.h"

namespace openrac::mpui::front::theme {

// Text.
inline constexpr Colour kGold{255, 204, 102, 1.0f};      // The menus' text.
inline constexpr Colour kBright{250, 238, 214, 1.0f};    // The selected row's.
inline constexpr Colour kMuted{204, 163, 82, 1.0f};      // Secondary text and counts.
inline constexpr Colour kDisabled{128, 128, 128, 1.0f};  // What cannot be chosen now.
inline constexpr Colour kFriend{122, 230, 140, 1.0f};    // Friends, your own name, "ready".
inline constexpr Colour kDanger{255, 168, 92, 1.0f};     // A failed ping, an error's sign.
inline constexpr Colour kWhisper{206, 176, 248, 1.0f};   // Private messages.
inline constexpr Colour kWarning{255, 186, 74, 1.0f};    // A middling ping, a warning notice.
inline constexpr Colour kShadow{0, 0, 0, 0.56f};         // Under every text, as the game prints it.

// Lines and fields. The game has two colours for all of them: a gold for what is drawn as a line or
// a bar, and an amber for what is filled.
inline constexpr Colour kLine{222, 153, 34, 0.40f};      // Panels' edges, the lines between rows.
inline constexpr Colour kLineHot{222, 153, 34, 1.0f};    // The frame's lit traces.
inline constexpr Colour kPanel{183, 101, 20, 0.40f};     // The frame's plates and the main panel.
inline constexpr Colour kPopup{73, 40, 8, 1.0f};         // A popup: the amber over black.
inline constexpr Colour kField{28, 14, 2, 0.45f};        // A text field, a slider's track.
inline constexpr Colour kScrim{0, 0, 0, 0.55f};          // Over the screen under a popup.
inline constexpr Colour kBar{222, 153, 34, 0.40f};       // The bar behind the selected row.
inline constexpr Colour kBarHover{222, 153, 34, 0.16f};  // Behind the row under the pointer.

// The eight team colours, in the game's order.
inline constexpr Colour kTeams[8] = {
    {92, 148, 255, 1.0f},
    {255, 84, 70, 1.0f},
    {96, 214, 104, 1.0f},
    {255, 156, 56, 1.0f},
    {246, 222, 76, 1.0f},
    {176, 112, 246, 1.0f},
    {86, 220, 224, 1.0f},
    {248, 140, 200, 1.0f},
};

// Measures, in units.
inline constexpr float kRow = 22.5f;           // A row's pitch, the game's.
inline constexpr float kAnswer = 28.0f;        // An answer of a message box.
inline constexpr float kRowSmall = 18.0f;      // A row of chat or of a dense list.
inline constexpr float kPad = 8.0f;            // Between a panel's edge and what it holds.
inline constexpr float kGap = 6.0f;            // Between two panels.
inline constexpr float kStroke = 2.3f;         // A panel's edge.
inline constexpr float kRule = 1.8f;           // The line under a row.
inline constexpr float kShadowAcross = 0.25f;  // How far a text's shadow falls, in its height.
inline constexpr float kShadowDown = 0.145f;
inline constexpr float kIcon = 13.0f;  // An icon beside a row's text.

// Text heights (capital letters and descenders, the font's own cell).
inline constexpr float kTitle = 17.5f;    // A screen's title.
inline constexpr float kHeading = 14.0f;  // A panel's heading, a menu's command.
inline constexpr float kBody = 14.0f;     // A row's text.
inline constexpr float kSmall = 12.4f;    // A description, a count, a hint.

// Motion, in seconds to cover most of the way.
inline constexpr float kQuick = 0.07f;  // The bar's move, a hover.
inline constexpr float kEase = 0.14f;   // A popup, a screen, a list's scroll.

}  // namespace openrac::mpui::front::theme
