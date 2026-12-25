// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The screen that covers the window while Enhanced's shaders are made (frontend/prepare_draws.cpp):
// the game's art, its name and a bar in its colour. Dear ImGui draws it at the window's resolution.

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <format>
#include <imgui.h>
#include <imgui_internal.h>
#include <string>
#include <string_view>

#include <SDL3/SDL.h>

#include "game/common/debug/menu_ui.h"
#include "game/common/debug/overlay.h"
#include "game/common/debug_overlay.h"
#include "game/common/options_menu.h"
#include "game/common/ui_colors.h"

// The game's name, as its window has it (cmake/Games.cmake).
#ifndef OPENRAC_GAME_TITLE
#define OPENRAC_GAME_TITLE "OpenRAC"
#endif

namespace openrac::frontend::debug_overlay {
namespace {

// The screen's colours: the page under the art, and the bar from its start to its end.
struct Look {
    ui_colors::Color page = ui_colors::rgba(0x12, 0x10, 0x0C);
    ui_colors::Color start = ui_colors::rgba(0xE0, 0x86, 0x10);
    ui_colors::Color end = ui_colors::rgba(0xFF, 0xCF, 0x5A);
};

// A text in the game's languages, in options_menu::language()'s order.
using Words = std::array<const char*, 5>;

constexpr Words kCompiling = {
    "Compiling shaders",
    "Compilation des shaders",
    "Shader werden kompiliert",
    "Compilando shaders",
    "Compilazione degli shader",
};
constexpr Words kWhy = {
    "Needed the first time and after an update. The game runs smoothly once it is done.",
    "Nécessaire la première fois et après une mise à jour. Le jeu sera fluide ensuite.",
    "Nötig beim ersten Mal und nach einem Update. Danach läuft das Spiel flüssig.",
    "Necesario la primera vez y tras una actualización. Después, el juego irá fluido.",
    "Necessario la prima volta e dopo un aggiornamento. Poi il gioco sarà fluido.",
};

// Returns the look of game `game` (its id: "rac2-pal").
Look look_of(std::string_view game) {
    // Going Commando: night blue.
    if (game.starts_with("rac2")) {
        return {
            .page = ui_colors::rgba(0x08, 0x0E, 0x18),
            .start = ui_colors::rgba(0x14, 0x87, 0xB3),
            .end = ui_colors::rgba(0x6F, 0xD6, 0xFF),
        };
    }

    // Up Your Arsenal: the green of its plasma.
    if (game.starts_with("rac3")) {
        return {
            .page = ui_colors::rgba(0x0E, 0x12, 0x0A),
            .start = ui_colors::rgba(0x2F, 0x9E, 0x3F),
            .end = ui_colors::rgba(0xA6, 0xF2, 0x5A),
        };
    }

    return {};
}

// Returns the game's name without its video standard: "Ratchet & Clank (PAL)" as "Ratchet & Clank".
std::string_view game_name() {
    constexpr std::string_view kTitle = OPENRAC_GAME_TITLE;

    return kTitle.substr(0, kTitle.find(" ("));
}

// The room for the logo, the texts and the bar.
struct Room {
    ImVec2 a{};  // Its top left corner,
    ImVec2 b{};  // and its bottom right one.
};

// Returns the room in `window`: inside an even edge, and clear of notches and round corners.
Room room_in(SDL_Window* window) {
    // The edge as a share of the window, and never less than this many dp.
    constexpr float kEdge = 0.06f;
    constexpr float kLeastEdge = 20.0f;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const float gap = dp(kLeastEdge);
    const ImVec2 edge(std::max(size.x * kEdge, gap), std::max(size.y * kEdge, gap));
    Room room{.a = edge, .b = ImVec2(size.x - edge.x, size.y - edge.y)};
    SDL_Rect safe{};

    // A notch or a round corner pushes the edges in, unless they are past it already.
    if (window != nullptr && SDL_GetWindowSafeArea(window, &safe) && safe.w > 0 && safe.h > 0) {
        const auto left = static_cast<float>(safe.x);
        const auto top = static_cast<float>(safe.y);

        room.a = ImVec2(std::max(room.a.x, left + gap), std::max(room.a.y, top + gap));
        room.b = ImVec2(
            std::min(room.b.x, left + static_cast<float>(safe.w) - gap),
            std::min(room.b.y, top + static_cast<float>(safe.h) - gap)
        );
    }

    return room;
}

// Draws the art across the window's top, `height` high, cut to fit there and never stretched, and
// fades its foot into the page.
void draw_art(
    ImDrawList* list, const CompileScreen& screen, ImVec2 size, float height, ImU32 page
) {
    // The point of the art that is kept: the heroes stand right of its middle.
    constexpr ImVec2 kHeroes(0.58f, 0.45f);
    const float scale = std::max(
        size.x / static_cast<float>(screen.art_width),
        height / static_cast<float>(screen.art_height)
    );
    // The shares of the art that the window shows, and where they begin.
    const float across = size.x / (static_cast<float>(screen.art_width) * scale);
    const float down = height / (static_cast<float>(screen.art_height) * scale);
    const ImVec2 from(
        std::clamp(kHeroes.x - across * 0.5f, 0.0f, 1.0f - across),
        std::clamp(kHeroes.y - down * 0.5f, 0.0f, 1.0f - down)
    );
    const ImU32 clear = ui_colors::fade(page, 0.0f);
    const ImU32 shade = ui_colors::fade(page, 0.75f);

    list->AddImage(
        static_cast<ImTextureID>(screen.art),
        ImVec2(0.0f, 0.0f),
        ImVec2(size.x, height),
        from,
        ImVec2(from.x + across, from.y + down)
    );
    // A shade at the top too, under the logo.
    list->AddRectFilledMultiColor(
        ImVec2(0.0f, 0.0f), ImVec2(size.x, height * 0.3f), shade, shade, clear, clear
    );
    list->AddRectFilledMultiColor(
        ImVec2(0.0f, height * 0.45f), ImVec2(size.x, height + 1.0f), clear, clear, page, page
    );
}

// Draws the bar over [a, b], filled up to the share `done`, with a light that runs along it.
void draw_bar(ImDrawList* list, ImVec2 a, ImVec2 b, float done, const Look& look) {
    constexpr double kLightEvery = 1.8;  // Seconds between two runs of the light.
    const float round = (b.y - a.y) * 0.5f;
    const float end = a.x + (b.x - a.x) * done;

    list->AddRectFilled(a, b, IM_COL32(255, 255, 255, 34), round);

    // An empty bar has no rounded end to draw.
    if (end - a.x < round * 2.0f) {
        return;
    }

    const int first = list->VtxBuffer.Size;

    list->AddRectFilled(a, ImVec2(end, b.y), IM_COL32_WHITE, round);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(
        list, first, list->VtxBuffer.Size, a, ImVec2(b.x, a.y), look.start, look.end
    );

    const float run = static_cast<float>(std::fmod(ImGui::GetTime(), kLightEvery) / kLightEvery);
    const float width = (b.x - a.x) * 0.12f;
    const float middle = a.x - width + (end - a.x + width * 2.0f) * run;
    const ImU32 light = IM_COL32(255, 255, 255, 110);
    const ImU32 none = IM_COL32(255, 255, 255, 0);

    list->PushClipRect(ImVec2(a.x + round, a.y), ImVec2(end - round, b.y), true);
    list->AddRectFilledMultiColor(
        ImVec2(middle - width, a.y), ImVec2(middle, b.y), none, light, light, none
    );
    list->AddRectFilledMultiColor(
        ImVec2(middle, a.y), ImVec2(middle + width, b.y), light, none, none, light
    );
    list->PopClipRect();
}

}  // namespace

void compile_screen(const CompileScreen& screen, SDL_Window* window) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const Room room = room_in(window);
    const Look look = look_of(screen.game);
    const auto language = static_cast<std::size_t>(options_menu::language());
    const float width = room.b.x - room.a.x;
    ImDrawList* list = ImGui::GetForegroundDrawList();

    // Returns the size `text` takes in `font`, in lines as long as the bar.
    const auto measure = [width](ImFont* font, std::string_view text) {
        return font
            ->CalcTextSizeA(font->FontSize, FLT_MAX, width, text.data(), text.data() + text.size());
    };
    // Draws it with its top left corner at `x` and `y`.
    const auto write = [list,
                        width](ImFont* font, float x, float y, ImU32 ink, std::string_view text) {
        list->AddText(
            font,
            font->FontSize,
            ImVec2(std::round(x), std::round(y)),
            ink,
            text.data(),
            text.data() + text.size(),
            width
        );
    };

    // The lines from the window's foot up.
    const float why_y = room.b.y - measure(menu_fonts.body, kWhy[language]).y;
    const float bar_b = std::round(why_y - dp(14.0f));
    const float bar_a = std::round(bar_b - dp(6.0f));
    const float head_y = bar_a - dp(12.0f) - menu_fonts.head->FontSize;
    const float title_y = head_y - dp(8.0f) - measure(menu_fonts.title, game_name()).y;

    list->AddRectFilled(ImVec2(0.0f, 0.0f), size, look.page);

    // A game without art has the plain page.
    if (screen.art != 0) {
        // Down to the name, but in a tall window no higher than a little over its width.
        const float height = std::min(title_y + menu_fonts.title->FontSize, size.x * 1.15f);

        draw_art(list, screen, size, height, look.page);
    }

    const std::string percent = std::format("{}%", static_cast<int>(screen.done * 100.0f));
    const float percent_x = room.b.x - measure(menu_fonts.head, percent).x;

    write(menu_fonts.title, room.a.x, title_y, ui().text, game_name());
    write(menu_fonts.head, room.a.x, head_y, look.end, kCompiling[language]);
    write(menu_fonts.head, percent_x, head_y, ui().text, percent);
    draw_bar(list, ImVec2(room.a.x, bar_a), ImVec2(room.b.x, bar_b), screen.done, look);
    write(menu_fonts.body, room.a.x, why_y, ui_colors::fade(ui().text, 0.8f), kWhy[language]);
    draw_logo(list, ImVec2(room.a.x, room.a.y + dp(14.0f)), look.end, ui().text);
    // The whole screen comes out of black and goes back into it.
    list->AddRectFilled(
        ImVec2(0.0f, 0.0f), size, ui_colors::fade(IM_COL32_BLACK, 1.0f - screen.light)
    );
}

}  // namespace openrac::frontend::debug_overlay
