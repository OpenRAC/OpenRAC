// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The menu on a desktop (debug/overlay.h): the menu key (` by default, the controller's R4) slides
// a bar of tabs down from the window's top, in the launcher's desktop header's look (no bar of its
// own: the logo and round tabs over the dimmed game), and under it a window with the open tab's
// entries (menu_catalog.h) on cards, drawn by debug/menu_ui.h as the touch screen's drawer draws
// them, and beside them what the entry under the pointer or the focus does. The game waits while
// it is open.

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <format>
#include <imgui.h>
#include <imgui_internal.h>  // ShadeVertsLinearColorGradientKeepAlpha
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include "common/build_info.h"
#include "debug/menu_ui.h"
#include "debug/tab_strip.h"
#include "openrac/game_host.h"
#include "polaris/features/ui/backdrop_blur.h"

namespace openrac::frontend::debug_overlay {

namespace {

// How long the controller's quit button is held to quit, in seconds.
constexpr float kQuitHold = 1.0f;

// A tab of the bar: one of the catalog's, or a mod's menu (mods::developer_menus).
struct BarTab {
    std::string name;
    int catalog = -1;  // menu::Tab, or -1
    int mod = -1;      // the mod menu's index, or -1
    int chip = 0;      // Chip: one of the bar's buttons, or 0
};

// After the tabs, L1 and R1 also reach the bar's two buttons at its right: Quit game (its page
// asks first) and Resume.
enum Chip : int {
    kQuitPage = 1,
    kResumePage = 2
};

// The tabs with something to show now: the catalog's in order, then the mods'.
std::vector<BarTab> bar_tabs() {
    std::vector<BarTab> tabs;

    // The catalog's tabs before Program; Program holds Quit, which the bar shows as a button of its
    // own.
    for (int t = 0; t < static_cast<int>(menu::Tab::Program); ++t) {
        // A tab with nothing to show on a desktop gets no place on the bar.
        if (tab_shown(static_cast<menu::Tab>(t), menu::kDesktop)) {
            tabs.push_back({menu::tab_name(static_cast<menu::Tab>(t)), t, -1});
        }
    }

    // Each mod's developer menu is a tab after the catalog's.
    for (int i = 0; i < mod_menu_count(); ++i) {
        tabs.push_back({mod_menu_title(i), -1, i});
    }

    return tabs;
}

// A tab on the bar, a button of its own: the launcher's control fill, the accent's text, lighter
// under the pointer, no edge; the open one is the accent's pill under it (drawn by the bar,
// sliding from tab to tab), its name in the bar's dark ink. `width` comes from the bar's layout
// (lay_out_tabs), and so does `text_scale`, below 1 when the labels shrink to fit. True when
// clicked.
bool bar_tab(const char* name, bool open, float width, float height, float text_scale) {
    ImFont* font = menu_fonts.bar;

    ImGui::PushFont(font);
    const ImVec2 size(width, height);
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(name, size);
    ImDrawList* list = ImGui::GetWindowDrawList();

    const float hover =
        tween(item_part("hover"), ImGui::IsItemHovered() && !open ? 1.0f : 0.0f, kFast);
    const float on = tween(item_part("on"), open ? 1.0f : 0.0f, kMedium);

    // The button's own fill fades out as the open tab's pill comes under it.
    if (on < 1.0f) {
        const ImVec2 b(a.x + size.x, a.y + size.y);

        list->AddRectFilled(
            a,
            b,
            ui_colors::fade(ui_colors::mix(ui().panel, ui().control_card, hover), 1.0f - on),
            dp(6.0f)
        );
    }

    const float text = font->FontSize * text_scale;

    list->AddText(
        font,
        text,
        centred_text(font, text, name, ImVec2(a.x + size.x * 0.5f, a.y + size.y * 0.5f)),
        ui_colors::mix(ui().amber, ui().bar_ink, on),
        name
    );
    ImGui::PopFont();

    return pressed;
}

// How a bar chip is lit beyond the pointer: the controller's hold, and L1/R1's pick.
struct ChipState {
    float held = 0.0f;    // How far a hold on the controller has filled it, 0 to 1.
    bool picked = false;  // True when L1/R1 reached it.
};

// A chip on the bar's right: a bar button (the launcher's control fill), no border, 6 px corners,
// its text; true when clicked.
bool bar_chip(const char* label, ImU32 ink, bool light, float height, ChipState state = {}) {
    ImGui::PushFont(menu_fonts.bar);
    const ImVec2 text = ImGui::CalcTextSize(label);
    // 14 dp of room on each side of the text.
    const ImVec2 size(text.x + dp(28.0f), height);
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(label, size);
    const ImVec2 b(a.x + size.x, a.y + size.y);
    ImDrawList* list = ImGui::GetWindowDrawList();
    const float hover = tween(item_part("hover"), ImGui::IsItemHovered() ? 1.0f : 0.0f, kFast);
    const float round = dp(6.0f);

    // A light chip is white, tinted gold under the pointer.
    if (light) {
        list->AddRectFilled(a, b, ui_colors::mix(IM_COL32_WHITE, ui().gold, 0.25f * hover), round);
    } else {
        // A bar button: the control fill, lighter under the pointer, no edge.
        list->AddRectFilled(a, b, ui_colors::mix(ui().panel, ui().control_card, hover), round);
    }

    // A chip held on the controller fills from its left.
    if (state.held > 0.0f) {
        // Held on the controller: filling up to the moment it acts.
        list->PushClipRect(a, ImVec2(a.x + size.x * state.held, b.y), true);
        list->AddRectFilled(a, b, ui_colors::fade(ink, 0.35f), round);
        list->PopClipRect();
    }

    // Reached with L1/R1: a ring of the accent around it, as the open tab has its pill.
    const float ring = tween(item_part("picked"), state.picked ? 1.0f : 0.0f, kFast);

    // A ring faded out all the way is not drawn.
    if (ring > 0.0f) {
        const float out = dp(3.0f);

        list->AddRect(
            ImVec2(a.x - out, a.y - out),
            ImVec2(b.x + out, b.y + out),
            ui_colors::fade(ui().amber, ring),
            round + out,
            ImDrawFlags_None,
            dp(2.0f)
        );
    }

    list->AddText(
        centred_text(
            menu_fonts.bar,
            menu_fonts.bar->FontSize,
            label,
            ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f)
        ),
        ink,
        label
    );
    ImGui::PopFont();

    return pressed;
}

// Text in `font` at `at` in the window's list, wrapped at `wrap`: the height it took.
float text_block(ImFont* font, ImVec2 at, ImU32 ink, const char* text, float wrap) {
    ImGui::GetWindowDrawList()->AddText(font, font->FontSize, at, ink, text, nullptr, wrap);
    return font->CalcTextSizeA(font->FontSize, FLT_MAX, wrap, text).y;
}

// Small capitals with room between the letters, as the launcher's section numbers and kickers;
// in the accent's light amber, which reads on the dark panels for every game.
void kicker(ImDrawList* list, ImVec2 at, ImU32 ink, const std::string& text) {
    ImFont* font = menu_fonts.small;
    // The kicker's letters are 1.6 dp apart.
    const float gap = dp(1.6f);
    float x = at.x;

    // Each letter in capitals, drawn alone so the gap goes between letters.
    for (const char c : text) {
        const char up[2] = {static_cast<char>(std::toupper(static_cast<unsigned char>(c))), 0};

        list->AddText(font, font->FontSize, ImVec2(x, at.y), ink, up);
        x += font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, up).x + gap;
    }
}

// Returns `c` faded by how far the help has come in, `in` (0 to 1): a fifth of it shows at first.
ImU32 fade_in(ImU32 c, float in) {
    return ui_colors::fade(c, 0.2f + 0.8f * in);
}

// Draws the help pane's ground over [a, b]: a darker fill, faint stripes in its top left corner,
// and a hairline down its left edge.
void help_ground(ImDrawList* list, ImVec2 a, ImVec2 b) {
    const float round = dp(12.0f);

    list->AddRectFilled(
        a, b, ui_colors::fade(ui().ink_deep, 0.55f), round, ImDrawFlags_RoundCornersRight
    );
    faint_stripes(
        list,
        ImVec2(a.x, a.y + 1.0f),
        ImVec2(std::min(b.x - 1.0f, a.x + dp(300.0f)), a.y + dp(170.0f)),
        ui().amber,
        0.05f
    );
    list->AddLine(ImVec2(a.x, a.y), ImVec2(a.x, b.y), ui().line);
}

// Returns how far the help of the entry under the pointer has risen into place, 0 to 1, after this
// frame's step.
float help_rise() {
    // A new entry's help rises into place and fades in.
    MenuMotion& m = s.menu_motion;

    // Another entry, or another row of one, starts its help's rise again.
    if (m.help_of != s.menu_hover || m.help_title != s.menu_hover_title) {
        m.help_of = s.menu_hover;
        m.help_title = s.menu_hover_title;
        m.help = 0.0f;
    }

    m.help = std::min(1.0f, m.help + ImGui::GetIO().DeltaTime / kMedium);

    // The rise eases out (a cubic), as the launcher's pages do.
    return 1.0f - std::pow(1.0f - m.help, 3.0f);
}

// Draws the Quit page's question from `at`, wrapped at `wrap`, faded in by `in`.
void quit_help(ImDrawList* list, ImVec2 at, float wrap, float in) {
    const float x = at.x;
    float y = at.y;

    // The Quit page's question, where an option's details are.
    kicker(list, ImVec2(x, y), fade_in(ui().amber, in), menu::entry(menu::Id::Quit).label);
    y += menu_fonts.small->FontSize + dp(12.0f);
    y += text_block(menu_fonts.head, ImVec2(x, y), fade_in(ui().gold, in), "Quit the game?", wrap);
    y += dp(12.0f);
    list->AddRectFilled(
        ImVec2(x, y), ImVec2(x + dp(36.0f), y + dp(3.0f)), fade_in(ui().amber, in), dp(1.5f)
    );
    y += dp(18.0f);
    text_block(
        menu_fonts.body,
        ImVec2(x, y),
        fade_in(ui().amber, in),
        "Progress since the last save is lost.",
        wrap
    );
}

// Draws the help of the entry under the pointer or the focus from `at`, wrapped at `wrap`, faded
// in by `in`: its tab and section, its label and its help.
void entry_help(ImDrawList* list, ImVec2 at, float wrap, float in) {
    const float x = at.x;
    float y = at.y;
    const auto id = static_cast<menu::Id>(s.menu_hover);
    const menu::Entry& e = menu::entry(id);

    kicker(
        list,
        ImVec2(x, y),
        fade_in(ui().amber, in),
        std::string(menu::tab_name(e.tab)) + "  /  "
            + (s.menu_hover_section.empty() ? std::string(e.section) : s.menu_hover_section)
    );
    y += menu_fonts.small->FontSize + dp(12.0f);
    const bool own = !s.menu_hover_title.empty();
    const std::string label = own ? s.menu_hover_title : entry_label(id, menu::kDesktop);

    y += text_block(menu_fonts.head, ImVec2(x, y), fade_in(ui().gold, in), label.c_str(), wrap);
    y += dp(12.0f);
    list->AddRectFilled(
        ImVec2(x, y), ImVec2(x + dp(36.0f), y + dp(3.0f)), fade_in(ui().amber, in), dp(1.5f)
    );
    y += dp(18.0f);
    text_block(
        menu_fonts.body,
        ImVec2(x, y),
        fade_in(ui().soft, in),
        own ? s.menu_hover_help.c_str() : e.help,
        wrap
    );
}

// The right side of the window: what the entry under the pointer or the focus is and does, on a
// darker ground with stripes, barely there, in its top left corner.
void help_pane(ImVec2 a, ImVec2 b, bool mod_tab, int chip) {
    ImDrawList* list = ImGui::GetWindowDrawList();

    help_ground(list, a, b);
    const float pad = dp(30.0f);
    const float in = help_rise();

    // The help starts 34 dp down, rising the last 8 dp as it fades in.
    const float y = a.y + dp(34.0f) + dp(8.0f) * (1.0f - in);
    const float wrap = b.x - a.x - pad * 2.0f;

    // On Quit's page the pane asks the question.
    if (chip == kQuitPage) {
        quit_help(list, ImVec2(a.x + pad, y), wrap, in);
    } else if (s.menu_hover >= 0 && s.menu_hover < menu::kIds) {
        // An entry under the pointer or the focus: its tab and section, its label and its help.
        entry_help(list, ImVec2(a.x + pad, y), wrap, in);
    } else {
        // No entry under the pointer: a mod's tab says what its items are, any other tab how to see
        // help.
        const char* line = mod_tab ? "A mod's own menu: its items do what the mod says they do."
                                   : "Point at an option, or move to it with the arrow keys or a "
                                     "controller, to see what it does here.";
        text_block(menu_fonts.body, ImVec2(a.x + pad, y), fade_in(ui().dim, in), line, wrap);
    }

    // At its foot, over a hairline: what draws the picture.
    ImFont* body = menu_fonts.body;
    // The foot line is 1.4 lines of text high, over a hairline 14 dp above it.
    const float line = body->FontSize * 1.4f;
    const float foot = b.y - pad - line;

    list->AddLine(
        ImVec2(a.x + pad, foot - dp(14.0f)), ImVec2(b.x - pad, foot - dp(14.0f)), ui().line
    );
    list->AddText(
        body,
        body->FontSize,
        ImVec2(a.x + pad, foot),
        ui().dim,
        menu_graphics_line().c_str(),
        nullptr,
        wrap
    );
}

// The open tab's name over its rows, large, with its place among the tabs before it.
void tab_title(const std::string& name, int index, int count) {
    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImVec2 at = ImGui::GetCursorScreenPos();

    ImGui::Dummy(ImVec2(0.0f, dp(22.0f)));
    const std::string place = std::format("{:02} / {:02}", index + 1, count);

    kicker(list, ImVec2(at.x + dp(4.0f), at.y + dp(22.0f)), ui().amber, place);
    ImFont* title = menu_fonts.title;

    list->AddText(
        title,
        title->FontSize,
        ImVec2(at.x + dp(2.0f), at.y + dp(22.0f) + menu_fonts.small->FontSize + dp(6.0f)),
        ui().text,
        name.c_str()
    );
    ImGui::Dummy(ImVec2(0.0f, menu_fonts.small->FontSize + dp(6.0f) + title->FontSize));
}

// Where the game comes from, at the screen's foot on the right while the menu is open: OpenRAC's
// version and commit, the game and its disc.
void version_corner(const ImGuiViewport* viewport, float shown) {
    ImDrawList* list = ImGui::GetForegroundDrawList();
    ImFont* font = menu_fonts.small;

    const std::string first =
        std::format("OpenRAC {}  ·  {}", build_info::version(), build_info::commit());
    const std::string second = std::format("{}  ·  {}", openrac_game.title, openrac_game.serial);
    const float pad = dp(18.0f);
    // Two lines at 1.45 times the small font, 18 dp in from the corner.
    const float line = font->FontSize * 1.45f;
    const float right = viewport->Pos.x + viewport->Size.x - pad;
    const float foot = viewport->Pos.y + viewport->Size.y - pad;
    const ImU32 strong = ui_colors::fade(ui().soft, shown);
    const ImU32 quiet = ui_colors::fade(ui().dim, shown);
    const ImVec2 one = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, first.c_str());
    const ImVec2 two = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, second.c_str());

    list->AddText(font, font->FontSize, ImVec2(right - two.x, foot - line), strong, second.c_str());
    list->AddText(
        font, font->FontSize, ImVec2(right - one.x, foot - line * 2.0f), quiet, first.c_str()
    );
}

}  // namespace

// The make of the first controller connected (SDL's), for the names its buttons wear.
SDL_GamepadType pad_type() {
    SDL_GamepadType type = SDL_GAMEPAD_TYPE_STANDARD;
    int count = 0;

    // SDL lists the controllers connected; with none, a standard pad's names are used.
    if (SDL_JoystickID* pads = SDL_GetGamepads(&count)) {
        // The first one connected names the buttons.
        if (count > 0) {
            type = SDL_GetGamepadTypeForID(pads[0]);
        }

        SDL_free(pads);
    }

    return type;
}

// A controller's button as it is printed on a pad of `type`: A, Cross, B ...; its shoulders as
// that make names them.
PadMake pad_make(SDL_GamepadType type) {
    const bool sony = type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4
                      || type == SDL_GAMEPAD_TYPE_PS5;
    const bool nintendo = type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO
                          || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;

    // A Sony pad, a Nintendo pad, or any other pad, which goes by Xbox's names.
    if (sony) {
        return PadMake::Sony;
    }

    return nintendo ? PadMake::Nintendo : PadMake::Xbox;
}

const char* make_name(PadMake make, const char* sony, const char* nintendo, const char* xbox) {
    // Each make's own name.
    switch (make) {
        case PadMake::Sony:
            return sony;
        case PadMake::Nintendo:
            return nintendo;
        case PadMake::Xbox:
            return xbox;
    }

    return xbox;  // not reached: every make is named above
}

std::string pad_name(SDL_GamepadType type, SDL_GamepadButton button) {
    const PadMake make = pad_make(type);

    // The shoulders, which SDL gives no label: each make's own names.
    // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the default is every button but the shoulders
    switch (button) {
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
            // A Sony pad's name, a Nintendo pad's, or an Xbox pad's.
            return make_name(make, "L1", "L", "LB");
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
            // The same for the right shoulder.
            return make_name(make, "R1", "R", "RB");
        // Any other button goes by its label (below).
        default:
            break;
    }

    // The face buttons by what a pad of this make has printed on them.
    switch (SDL_GetGamepadButtonLabelForType(type, button)) {
        case SDL_GAMEPAD_BUTTON_LABEL_A:
            return "A";
        case SDL_GAMEPAD_BUTTON_LABEL_B:
            return "B";
        case SDL_GAMEPAD_BUTTON_LABEL_X:
            return "X";
        case SDL_GAMEPAD_BUTTON_LABEL_Y:
            return "Y";
        case SDL_GAMEPAD_BUTTON_LABEL_CROSS:
            return "Cross";
        case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE:
            return "Circle";
        case SDL_GAMEPAD_BUTTON_LABEL_SQUARE:
            return "Square";
        case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE:
            return "Triangle";
        // A button with no letter or shape printed on it.
        case SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN:
        default:
            return "?";
    }
}

namespace {

// What the buttons do, along the screen's foot on the left while the menu is open: the
// controller's when it was the last used, else the keyboard's. Each as a key cap and its use.
void hints(const ImGuiViewport* viewport, float shown) {
    // One hint: the caps and what they do.
    struct Hint {
        std::vector<std::string> keys;  // each its own cap
        const char* does;               // its use, after the caps
    };

    const bool pad = s.menu_motion.pad;
    std::vector<Hint> list;

    // A controller was used last: its buttons, named for its make.
    if (pad) {
        const SDL_GamepadType type = pad_type();

        list = {
            {{pad_name(type, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER),
              pad_name(type, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)},
             "Tabs"},
            {{pad_name(type, SDL_GAMEPAD_BUTTON_SOUTH)}, "Select"},
            {{"\u2190", "\u2192"}, "Change"},
            {{pad_name(type, SDL_GAMEPAD_BUTTON_EAST)}, "Back to the game"},
            {{pad_name(type, SDL_GAMEPAD_BUTTON_NORTH)}, "Hold to quit"},
        };
    } else {
        // Else the keyboard's keys.
        list = {
            {{"PgUp", "PgDn"}, "Tabs"},
            {{"Enter"}, "Select"},
            {{"\u2190", "\u2192"}, "Change"},
            {{"Esc"}, "Back to the game"},
        };
    }

    ImDrawList* draw = ImGui::GetForegroundDrawList();
    ImFont* body = menu_fonts.body;
    const float edge = dp(18.0f);
    float x = viewport->Pos.x + edge;
    const float middle = viewport->Pos.y + viewport->Size.y - edge - key_cap_height() * 0.5f;

    // Each hint in turn: its caps 4 dp apart, its words, then 22 dp to the next.
    for (const Hint& hint : list) {
        // The hint's caps side by side.
        for (const std::string& key : hint.keys) {
            x += key_cap(draw, x, middle, key, shown) + dp(4.0f);
        }

        const ImVec2 size = body->CalcTextSizeA(body->FontSize, FLT_MAX, 0.0f, hint.does);

        draw->AddText(
            body,
            body->FontSize,
            ImVec2(x + dp(4.0f), beside_caps(body, middle)),
            ui_colors::fade(ui().soft, shown),
            hint.does
        );
        x += dp(4.0f) + size.x + dp(22.0f);
    }
}

}  // namespace

// The game under the menu blurred (as the launcher's header blurs its page) and dimmed, more at
// the foot and the sides, so the menu stands out of it: the desktop window's and the drawer's.
void game_backdrop(const ImGuiViewport* viewport, const Shown& shown, float ease) {
    // A window with no height, or a menu fully shut, has no backdrop.
    if (viewport->Size.y <= 0.0f || ease <= 0.0f) {
        return;
    }

    ImDrawList* back = ImGui::GetBackgroundDrawList();
    const ImVec2 a = viewport->Pos;
    const ImVec2 b(a.x + viewport->Size.x, a.y + viewport->Size.y);
    const float scale = static_cast<float>(shown.window_height) / viewport->Size.y;
    // Darker at the foot and the sides, so the menu stands out of it. Laid over in the blur's
    // own pass, with its noise: drawn here as gradients, they banded in stripes.
    const ImU32 ink = ui().ink_deep;
    renderer::ui::backdrop_blur::Shade shade;

    // The ink's channels from 0 to 1.
    shade.r = static_cast<float>((ink >> IM_COL32_R_SHIFT) & 0xFF) / 255.0f;
    shade.g = static_cast<float>((ink >> IM_COL32_G_SHIFT) & 0xFF) / 255.0f;
    shade.b = static_cast<float>((ink >> IM_COL32_B_SHIFT) & 0xFF) / 255.0f;
    // How dark: 45 % at the top, 82 % at the foot, 50 % at the sides over 22 % of the width.
    shade.top = 0.45f;
    shade.bottom = 0.82f;
    shade.side = 0.5f;
    shade.side_width = 0.22f;
    // A blur of 9 dp, in the window's own pixels.
    const renderer::ui::backdrop_blur::Picture picture = renderer::ui::backdrop_blur::blur(
        shown.window_width, shown.window_height, shown.window_height, dp(9.0f) * scale, shade
    );

    // With the blur made, its picture is the backdrop.
    if (picture.texture != 0) {
        // The texture's first row is its bottom.
        back->AddImage(
            static_cast<ImTextureID>(picture.texture),
            a,
            b,
            ImVec2(0.0f, 1.0f),
            ImVec2(1.0f, 0.0f),
            ui_colors::fade(IM_COL32_WHITE, ease)
        );
        return;
    }

    // No blur: the same darkening, drawn.
    const ImU32 light = ui_colors::fade(ink, shade.top * ease);
    const ImU32 heavy = ui_colors::fade(ink, shade.bottom * ease);

    back->AddRectFilledMultiColor(a, b, light, light, heavy, heavy);
    const float side = viewport->Size.x * shade.side_width;
    const ImU32 edge = ui_colors::fade(ink, shade.side * ease);
    const ImU32 none = ui_colors::fade(ink, 0.0f);

    back->AddRectFilledMultiColor(a, ImVec2(a.x + side, b.y), edge, none, none, edge);
    back->AddRectFilledMultiColor(ImVec2(b.x - side, a.y), b, none, edge, edge, none);
}

namespace {

// The flags of the menu's windows: fixed in place, with no title, frame or saved settings.
constexpr ImGuiWindowFlags kFixed = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                                    | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings;

// Opens the tab a mod or the menu asked for: a mod's tab by name, or a catalog tab by number.
void open_asked_tab(const std::vector<BarTab>& tabs) {
    // A mod asked for its own menu's tab by name, in lower case: open it.
    if (!s.menu_want_mod_tab.empty() && s.menu_open) {
        // Find the mod's tab of that name.
        for (std::size_t i = 0; i < tabs.size(); ++i) {
            std::string name = tabs[i].name;

            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });

            // Only a mod's tab matches, compared in lower case.
            if (tabs[i].mod >= 0 && name == s.menu_want_mod_tab) {
                s.menu_tab = static_cast<int>(i);
            }
        }

        s.menu_want_mod_tab.clear();
    }

    // A catalog tab asked for by number (menu::Tab): open it with the focus on its rows.
    if (s.menu_want_tab >= 0) {
        // Find the bar's tab for that catalog tab.
        for (std::size_t i = 0; i < tabs.size(); ++i) {
            // This bar tab shows the catalog tab asked for.
            if (tabs[i].catalog == s.menu_want_tab) {
                s.menu_tab = static_cast<int>(i);
                s.menu_focus = true;
            }
        }

        s.menu_want_tab = -1;
    }
}

// Keeps the open tab among the `tab_total` the bar has, and remembers it when it is one of the
// first `tab_count`, the tabs before the buttons.
void settle_tab(int tab_total, int tab_count) {
    s.menu_tab = std::clamp(s.menu_tab, 0, tab_total - 1);

    // The menu opens again at the tab it was on, not at a button's page.
    if (s.menu_tab < tab_count) {
        s.menu_motion.last_tab = s.menu_tab;
    } else if (!s.menu_open) {
        // A shut menu reopens at the last tab it showed, not at a button's page.
        s.menu_tab = std::min(s.menu_motion.last_tab, tab_count - 1);
    }
}

// Takes the open menu's presses of B and a held Y. Returns the tab step of the shoulder buttons
// and Page Up and Page Down: -1, 1, or 0 for none.
int menu_presses() {
    // Tabs back and on: the controller's shoulder buttons, Page Up and Page Down, held or pressed.
    int switch_by = 0;

    // Only an open menu takes the controller's and the keys' presses.
    if (s.menu_open) {
        switch_by = tab_step();

        // B goes back to the game, as the menu's button does (debug_overlay.cpp); Start does not,
        // being the game's pause.
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
            set_menu(false);
        }

        MenuMotion& m = s.menu_motion;

        // Held for a second, Y is its own confirmation.
        // The hold restarts whenever Y is let go.
        m.quit_hold = ImGui::IsKeyDown(ImGuiKey_GamepadFaceUp)
                          ? m.quit_hold + ImGui::GetIO().DeltaTime
                          : 0.0f;

        // Held long enough: quit.
        if (m.quit_hold >= kQuitHold) {
            m.quit_hold = 0.0f;
            quit_game();
        }
    }

    return switch_by;
}

// The widths of what the bar holds, in its font: the two buttons and each tab's label.
struct BarWidths {
    float quit = 0.0f;          // Quit game's button.
    float resume = 0.0f;        // Resume's button.
    std::vector<float> labels;  // Each tab's label.
};

// Returns the widths of the bar's buttons and of the labels of its first `tab_count` tabs.
BarWidths bar_widths(const std::vector<BarTab>& tabs, int tab_count) {
    BarWidths widths;

    // At the right: Quit and Resume, both bar buttons; the tabs take the room up to them.
    ImGui::PushFont(menu_fonts.bar);
    widths.quit = ImGui::CalcTextSize(menu::entry(menu::Id::Quit).label).x + dp(28.0f);
    widths.resume = ImGui::CalcTextSize("Resume").x + dp(28.0f);

    widths.labels.reserve(static_cast<std::size_t>(tab_count));

    // Each tab's label width, for the layout.
    for (int i = 0; i < tab_count; ++i) {
        widths.labels.push_back(
            ImGui::CalcTextSize(tabs[static_cast<std::size_t>(i)].name.c_str()).x
        );
    }

    ImGui::PopFont();

    return widths;
}

// Where the bar's row of tabs is: its left end, its top and its height.
struct StripPlace {
    float x = 0.0f;       // The strip's left end.
    float y = 0.0f;       // The tabs' top.
    float height = 0.0f;  // The tabs' height.
};

// Draws the bar's first `tab_count` tabs laid out as `strip` at `place`, with the open tab's pill
// in the accent sliding from tab to tab. A click opens a tab.
void bar_strip(
    ImDrawList* list,
    const std::vector<BarTab>& tabs,
    int tab_count,
    const TabStrip& strip,
    StripPlace place
) {
    const float strip_x = place.x;
    const float tab_y = place.y;
    const float tab_h = place.height;
    // On a button's page the pill stays on the last tab.
    const int pill_tab = s.menu_tab < tab_count ? s.menu_tab : s.menu_motion.last_tab;

    // The open tab's pill in the accent, sliding from tab to tab.
    list->ChannelsSplit(2);
    list->ChannelsSetCurrent(1);

    // Each tab at its place in the strip.
    for (int i = 0; i < tab_count; ++i) {
        const std::size_t k = static_cast<std::size_t>(i);

        ImGui::SetCursorScreenPos(ImVec2(strip_x + strip.x[k], tab_y));

        // A click opens that tab and focuses its rows.
        if (bar_tab(tabs[k].name.c_str(), i == s.menu_tab, strip.w[k], tab_h, strip.text_scale)) {
            s.menu_tab = i;
            s.menu_hover = -1;
            s.menu_focus = true;
        }
    }

    list->ChannelsSetCurrent(0);
    // On Quit's or Resume's page the pill stays on the last tab and fades there, not sliding
    // off to the bar's start.
    const std::size_t lit = static_cast<std::size_t>(std::clamp(pill_tab, 0, tab_count - 1));
    const float px = tween(ImGui::GetID("pill x"), strip.x[lit], kMedium);
    const float pw = tween(ImGui::GetID("pill w"), strip.w[lit], kMedium);

    // The pill fades out on a button's page.
    const float pill_alpha =
        tween(ImGui::GetID("pill alpha"), s.menu_tab < tab_count ? 1.0f : 0.0f, kFast);
    list->AddRectFilled(
        ImVec2(strip_x + px, tab_y),
        ImVec2(strip_x + px + pw, tab_y + tab_h),
        ui_colors::fade(ui().amber, pill_alpha),
        dp(6.0f)
    );
    list->ChannelsMerge();
}

// Draws the bar's Quit game and Resume buttons from `at`, `tab_h` high; Quit's page is the tab
// after the first `tab_count`.
void bar_buttons(ImVec2 at, float tab_h, int tab_count) {
    ImGui::SetCursorScreenPos(at);
    // Quit opens its page, which asks first.
    const int quit_at = tab_count;

    // A click opens Quit's page; the fill shows the controller's hold.
    if (bar_chip(
            menu::entry(menu::Id::Quit).label,
            ui().err,
            false,
            tab_h,
            {.held = s.menu_motion.quit_hold / kQuitHold, .picked = s.menu_tab == quit_at}
        )) {
        s.menu_tab = quit_at;
        s.menu_hover = -1;
        s.menu_focus = true;
    }

    ImGui::SameLine(0.0f, dp(8.0f));

    // A bar button with gold text, as Quit game beside it.
    if (bar_chip("Resume", ui().amber, false, tab_h, {.picked = s.menu_tab == quit_at + 1})) {
        set_menu(false);
    }
}

// Draws what the bar holds, its top left at `bar_a` and `bar` high: the logo, the first
// `tab_count` tabs and the two buttons.
void bar_contents(ImVec2 bar_a, float bar, const std::vector<BarTab>& tabs, int tab_count) {
    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();

    // Without the logo in the atlas, 120 dp is kept for it.
    const float logo_w = s.logo_rect >= 0
                             ? ImGui::GetIO().Fonts->GetCustomRectByIndex(s.logo_rect)->Width
                             : dp(120.0f);
    const float tab_h = dp(32.0f);
    const float tab_y = bar_a.y + (bar - tab_h) * 0.5f;
    const BarWidths widths = bar_widths(tabs, tab_count);
    const float right = bar_a.x + viewport->Size.x - dp(18.0f);
    const float quit_x = right - widths.resume - dp(8.0f) - widths.quit;
    // In a narrow window the logo gives its room to the tabs.
    const float gap = dp(6.0f);
    const float with_logo = bar_a.x + dp(18.0f) + logo_w + dp(22.0f);

    const TabStrip beside_logo = lay_out_tabs(
        widths.labels, quit_x - dp(16.0f) - with_logo, gap, dp(16.0f), dp(28.0f), false
    );
    const bool logo = beside_logo.text_scale >= 1.0f;

    // The logo shows only when the tabs fit beside it at full size.
    if (logo) {
        // The logo as on the launcher's desktop header: its mark in the accent, its name in
        // the text's colour.
        draw_logo(list, ImVec2(bar_a.x + dp(18.0f), bar_a.y + bar * 0.5f), ui().amber, ui().text);
    }

    const float strip_x = logo ? with_logo : bar_a.x + dp(18.0f);
    const float room = std::max(quit_x - dp(16.0f) - strip_x, 1.0f);
    // Too many tabs for the room even without the logo: their labels shrink, so every tab
    // stays whole and readable before Quit game.
    const TabStrip strip = lay_out_tabs(widths.labels, room, gap, dp(16.0f), dp(28.0f), false);

    bar_strip(list, tabs, tab_count, strip, {.x = strip_x, .y = tab_y, .height = tab_h});
    bar_buttons(ImVec2(quit_x, tab_y), tab_h, tab_count);
}

// Draws the menu's bar, `ease` of the way down from above the window as it opens: the logo, the
// first `tab_count` tabs and the two buttons, in a window of its own that takes no focus. Returns
// the bar's height.
float draw_bar(float ease, const std::vector<BarTab>& tabs, int tab_count) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    // The bar is 56 dp high and slides down from above the window as it opens.
    const float bar = dp(56.0f);
    const ImVec2 bar_a(viewport->Pos.x, viewport->Pos.y - bar * (1.0f - ease));

    ImGui::SetNextWindowPos(bar_a);
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, bar));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(18.0f), 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(4.0f), 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));

    // The bar: logo, tabs and the two buttons, in a window of its own that takes no focus.
    if (ImGui::Begin(
            "OpenRAC menu bar",
            nullptr,
            kFixed | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing
        )) {
        bar_contents(bar_a, bar, tabs, tab_count);
    }

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(4);

    return bar;
}

// Returns how far the open tab's page has turned in, 0 to 1, after this frame's step. A tab picked
// now starts its turn from the side of the tab before.
float page_turn() {
    MenuMotion& m = s.menu_motion;

    // A tab picked now: its page comes in from the side of the one before, as the launcher's
    // pages do, at the top of its rows.
    if (m.page_tab != s.menu_tab) {
        // Where a new page comes from: nowhere the first time, else the side of the tab before.
        float from = 0.0f;

        // The first page comes from nowhere; a later one from the side of the tab before.
        if (m.page_tab >= 0) {
            from = s.menu_tab > m.page_tab ? 1.0f : -1.0f;
        }

        m.page_from = from;
        m.page_tab = s.menu_tab;
        m.page = 0.0f;
        m.scroll_target = 0.0f;
        m.scroll_shown = 0.0f;
    }

    // A page turns in 0.38 s, eased out as a cubic.
    m.page = std::min(1.0f, m.page + ImGui::GetIO().DeltaTime / 0.38f);

    return 1.0f - std::pow(1.0f - m.page, 3.0f);
}

// Eases the rows' scroll to where it is sent: by the wheel over the rows, which are [a, b], or by
// the focus moving to a row out of sight (ImGui's own scroll request, taken over here).
void ease_rows_scroll(ImVec2 a, ImVec2 b) {
    const ImGuiIO& io = ImGui::GetIO();
    MenuMotion& m = s.menu_motion;
    const ImGuiWindow* rows = m.rows_window != 0 ? ImGui::FindWindowByID(m.rows_window) : nullptr;

    // No rows drawn yet: nothing to scroll.
    if (rows == nullptr) {
        return;
    }

    const float most = rows->ScrollMax.y;

    // ImGui asked to scroll to the focus: take its target over, 48 dp further on.
    if (s.menu_open && rows->ScrollTarget.y != FLT_MAX) {
        // ImGui brings the focus right inside the edge; a little further, so it stands
        // clear of the edge's fade.
        const float to = rows->ScrollTarget.y - rows->ScrollTargetCenterRatio.y * rows->SizeFull.y;
        // A little further on, in the way the scroll goes.
        const float clear = to > m.scroll_shown ? dp(48.0f) : -dp(48.0f);

        // A target already in place gets no extra.
        m.scroll_target = to + (std::abs(to - m.scroll_shown) > 0.5f ? clear : 0.0f);
    }

    const ImVec2 mouse = io.MousePos;

    // The wheel over the rows scrolls them 120 dp a notch.
    if (s.menu_open && io.MouseWheel != 0.0f && mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y
        && mouse.y < b.y) {
        m.scroll_target -= io.MouseWheel * dp(120.0f);
    }

    m.scroll_target = std::clamp(m.scroll_target, 0.0f, most);
    // The scroll eases towards its target, frame rate independent.
    m.scroll_shown += (m.scroll_target - m.scroll_shown) * (1.0f - std::exp(-io.DeltaTime * 14.0f));

    // The last half pixel is skipped so the scroll lands on its target.
    if (std::abs(m.scroll_target - m.scroll_shown) < 0.5f) {
        m.scroll_shown = m.scroll_target;
    }

    ImGui::SetNextWindowScroll(ImVec2(-1.0f, std::round(m.scroll_shown)));
}

// Draws the rows of the open tab's page `tab`, one of `tab_total` tabs: its title, then a button's
// page, the Controls tab, a catalog tab's sections or a mod's items.
void page_rows(const BarTab& tab, int tab_total) {
    tab_title(tab.name, s.menu_tab, tab_total);

    // A button's page puts the focus on "Back to the game" first.
    if (tab.chip != 0 && s.menu_focus) {
        s.quit_focus = true;  // "Back to the game" first
    }

    // A new page focuses its first row.
    if (s.menu_focus) {
        s.menu_focus_first = true;
    }

    // A button's page has no section heading, so it leaves the room one would.
    if (tab.chip != 0) {
        // The space a tab's first section heading leaves under the title.
        ImGui::Dummy(ImVec2(0.0f, dp(14.0f)));
    }

    // Quit's page: its confirmation rows.
    if (tab.chip == kQuitPage) {
        card_begin();
        quit_confirm_rows(false);  // the question is on the right
        card_end();
    } else if (tab.chip == kResumePage) {
        // Resume's page: one row back to the game.
        card_begin();

        // The focus asked for by a new page goes to this row.
        if (s.quit_focus) {
            s.quit_focus = false;
            s.menu_focus_first = true;
        }

        // The row closes the menu.
        if (menu_row("Back to the game")) {
            set_menu(false);
        }

        card_end();
    } else if (tab.catalog == static_cast<int>(menu::Tab::Controls)) {
        // The Controls tab has its own layout (sub tabs on a desktop).
        draw_controls_tab(menu::kDesktop);
    } else if (tab.catalog >= 0) {
        // Any other catalog tab: its sections.
        draw_tab(static_cast<menu::Tab>(tab.catalog), menu::kDesktop);
    } else {
        // A mod's tab: its items.
        draw_mod_menu(tab.mod);
    }
}

// Returns the window's ground colour at height `y`, as panel_fill draws it for a window from `top`
// and `height` high.
ImU32 window_ground(float y, float top, float height) {
    const float t = std::clamp((y - top) / height, 0.0f, 1.0f);
    const float lit = std::clamp(1.0f - (y - top) / dp(160.0f), 0.0f, 1.0f);

    return ui_colors::mix(
        ui_colors::mix(ui_colors::mix(ui().panel, ui().panel_hi, 0.6f), ui().ink_deep, t),
        ui_colors::mix(ui().panel_hi, ui().amber, 0.08f),
        lit * lit
    );
}

// Fades the rows at [rows_a, rows_b] into the window's ground at their top and foot, while there
// are more rows that way; the window is from `top`, `height` high.
void rows_edge_fades(ImVec2 rows_a, ImVec2 rows_b, float top, float height) {
    // Rows under the window's edges fade into its ground rather than being cut, while
    // there is more of them that way.
    ImDrawList* rows_list = ImGui::GetWindowDrawList();
    // The fades are 44 dp high, across the rows less the card's insets.
    const float fade_h = dp(44.0f);
    const float x0 = rows_a.x + dp(16.0f);
    const float x1 = rows_b.x - dp(8.0f);
    const float top_y = rows_a.y;
    const float foot_y = rows_b.y;

    // Rows scrolled above the top fade in under it.
    if (ImGui::GetScrollY() > 0.5f) {
        const ImU32 c = window_ground(top_y, top, height);
        const ImU32 none = ui_colors::fade(c, 0.0f);

        rows_list->AddRectFilledMultiColor(
            ImVec2(x0, top_y), ImVec2(x1, top_y + fade_h), c, c, none, none
        );
    }

    // More rows under the foot fade out over it.
    if (ImGui::GetScrollY() < ImGui::GetScrollMaxY() - 0.5f) {
        const ImU32 c = window_ground(foot_y, top, height);
        const ImU32 none = ui_colors::fade(c, 0.0f);

        rows_list->AddRectFilledMultiColor(
            ImVec2(x0, foot_y - fade_h), ImVec2(x1, foot_y), none, none, c, c
        );
    }
}

// Where the menu's window is: its top left and its size.
struct WindowBox {
    ImVec2 at;     // Its top left.
    float width;   // Its width.
    float height;  // Its height.
};

// Draws the inside of the menu's window `box`, faded in by `ease`: its panel, the open tab's rows
// `tab`, one of `tab_total`, in a scrolled child on the left, and the help pane on the right.
void window_contents(const WindowBox& box, float ease, const BarTab& tab, int tab_total) {
    const ImVec2 at = box.at;
    const float width = box.width;
    const float height = box.height;
    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImVec2 b(at.x + width, at.y + height);

    // The launcher's panel, no border and no shadow (a shadow ringed it over the blur).
    // The launcher's panel, lit a little from above: the theme's coal with a glow of the
    // game's colour along its top (--glow), as the launcher's page under its bar.
    panel_fill(
        list,
        at,
        b,
        ui_colors::mix(ui().panel, ui().panel_hi, 0.6f),
        ui().ink_deep,
        panel_glow(),
        dp(160.0f),
        dp(12.0f)
    );
    // The rows take 62 % of the width, the help pane the rest.
    const float rows_w = std::floor(width * 0.62f);
    MenuMotion& m = s.menu_motion;
    const float page = page_turn();
    // The rows stop short of the window's top and foot, so none reach its rounded corners.
    const float inset = dp(10.0f);
    const ImVec2 rows_at(at.x + dp(48.0f) * m.page_from * (1.0f - page), at.y + inset);
    const float rows_h = height - inset * 2.0f;

    ease_rows_scroll(at, ImVec2(at.x + rows_w, b.y));
    ImGui::SetCursorScreenPos(rows_at);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ease * page);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(24.0f), dp(6.0f)));

    // The rows scroll in a child window of their own, the scroll eased above.
    if (ImGui::BeginChild(
            "rows",
            ImVec2(rows_w, rows_h),
            ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened,
            ImGuiWindowFlags_NoScrollWithMouse
        )) {
        m.rows_window = ImGui::GetCurrentWindow()->ID;  // its scroll, eased next frame
        page_rows(tab, tab_total);
        ImGui::Dummy(ImVec2(0.0f, dp(20.0f)));
        s.menu_focus_first = false;
        s.menu_focus = false;
        rows_edge_fades(rows_at, ImVec2(rows_at.x + rows_w, rows_at.y + rows_h), at.y, height);
    }

    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    help_pane(ImVec2(at.x + rows_w, at.y), b, tab.mod >= 0, tab.chip);
}

// Draws the menu's window under the bar, `bar` high, faded in by `ease`: the open tab `tab`, one
// of `tab_total`. A window too short for a row or two is not drawn.
void draw_window(float bar, float ease, const BarTab& tab, int tab_total) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float margin = dp(32.0f);
    // At most 1060 dp wide, with 32 dp of margin; 24 dp under the bar.
    const float width = std::min(viewport->Size.x - margin * 2.0f, dp(1060.0f));
    const float top = viewport->Pos.y + bar + dp(24.0f);

    // Its foot clear of the hints and the version in the corners below, with a gap.
    const float foot = dp(18.0f)
                       + std::max(key_cap_height(), menu_fonts.small->FontSize * 1.45f * 2.0f)
                       + dp(20.0f);
    // At most 700 dp high.
    const float height =
        std::min(viewport->Pos.y + viewport->Size.y - top - std::max(margin, foot), dp(700.0f));

    // A window too short for a row or two is not drawn.
    if (height < dp(120.0f)) {
        return;
    }

    // In from a little above, as the launcher's pages come.
    // It comes 12 dp from above as it opens.
    const ImVec2 at(
        viewport->Pos.x + (viewport->Size.x - width) * 0.5f, top - dp(12.0f) * (1.0f - ease)
    );
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::SetNextWindowBgAlpha(0.0f);

    // A new page takes the keyboard's and the controller's focus.
    if (s.menu_focus) {
        ImGui::SetNextWindowFocus();
    }

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ease);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(12.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, dp(5.0f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImGui::ColorConvertU32ToFloat4(ui().line_strong));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));  // the rows draw their own
    ImGui::PushFont(menu_fonts.body);

    // The window: the open tab's rows on the left, the help pane on the right.
    if (ImGui::Begin(
            "OpenRAC menu",
            nullptr,
            kFixed | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
        )) {
        window_contents({.at = at, .width = width, .height = height}, ease, tab, tab_total);
    }

    ImGui::End();
    ImGui::PopFont();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(6);
}

}  // namespace

void menu_window(const Shown& shown) {
    const bool was_out = s.menu_at > 0.0f;

    s.menu_at = slide(s.menu_at, s.menu_open);

    // A menu fully shut draws nothing.
    if (s.menu_at <= 0.0f) {
        // Once, as it shuts. The overlay also draws while the menu is shut (a notification is up),
        // and holding back every frame then ate the game's presses.
        if (was_out) {
            menu_closed();
        }

        return;
    }

    // The desktop's rows are 42 dp high.
    s.menu_row_height = 42.0f;
    const float ease = ease_out(s.menu_at);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();

    game_backdrop(viewport, shown, ease);
    version_corner(viewport, ease);
    hints(viewport, ease);

    std::vector<BarTab> tabs = bar_tabs();

    // With no tab to show there is no menu to draw.
    if (tabs.empty()) {
        return;
    }

    const int tab_count = static_cast<int>(tabs.size());  // the bar's tabs, before its buttons

    tabs.push_back({menu::entry(menu::Id::Quit).label, -1, -1, kQuitPage});
    tabs.push_back({"Resume", -1, -1, kResumePage});
    open_asked_tab(tabs);
    settle_tab(static_cast<int>(tabs.size()), tab_count);
    const int switch_by = menu_presses();
    const float bar = draw_bar(ease, tabs, tab_count);

    // A tab step wraps round the bar, its buttons included, and focuses the new page.
    if (switch_by != 0) {
        s.menu_tab = (s.menu_tab + switch_by + static_cast<int>(tabs.size()))
                     % static_cast<int>(tabs.size());
        s.menu_hover = -1;
        s.menu_focus = true;
    }

    const BarTab& tab = tabs[static_cast<std::size_t>(s.menu_tab)];

    draw_window(bar, ease, tab, static_cast<int>(tabs.size()));
}

void open_chat_controls() {
    const auto tabs = bar_tabs();

    for (std::size_t i = 0; i < tabs.size(); ++i) {
        if (tabs[i].catalog == static_cast<int>(menu::Tab::Controls)) {
            s.menu_tab = static_cast<int>(i);
            s.controls_sub_tab = 2;
            return;
        }
    }
}

}  // namespace openrac::frontend::debug_overlay
