// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The in-game menu's pieces in the launcher's look (debug/menu_ui.h): the rows, switches, arrows,
// headings, buttons and notes both menus draw, their typefaces, and the menu's opening and closing.

#include "debug/menu_ui.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <format>
#include <imgui.h>
#include <imgui_internal.h>  // ImHashStr, ShadeVertsLinearColorGradientKeepAlpha
#include <string>

#include "frontend.h"
#include "platform/input.h"

// The menu's typefaces as bytes (cmake/Games.cmake, openrac_menu_fonts, from game/common/fonts/).
// NOLINTBEGIN(readability-identifier-naming): CMake-generated symbols, frozen names (Games.cmake)
extern const unsigned char openrac_font_inter[];
extern const unsigned int openrac_font_inter_size;
extern const unsigned char openrac_font_inter_semibold[];
extern const unsigned int openrac_font_inter_semibold_size;
extern const unsigned char openrac_font_inter_medium[];
extern const unsigned int openrac_font_inter_medium_size;

// NOLINTEND(readability-identifier-naming)

namespace openrac::frontend::debug_overlay {

// Kept as it is for main.cpp and debug_overlay.cpp, outside this pass; renamed when the overlay's
// state becomes an object (11.4).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables,readability-identifier-naming)
MenuFonts menu_fonts;

const ui_colors::Colors& ui() {
    return ui_colors::launcher();
}

ImU32 pressed_fill() {
    // A neutral lift, as a list row under the pointer on the site: no gold tint (that reads brown
    // on dark) and no navy.
    return ui().control_card_hi;
}

ImU32 control_fill() {
    return ui().control_card;
}

float tween(ImGuiID id, float target, float seconds) {
    auto [at, made] = s.tweens.try_emplace(id, target);
    float& v = at->second;

    // A new tween starts at its target; an old one eases towards it each frame.
    if (!made) {
        // Three time constants in `seconds` take it about 95 % of the way, whatever the frame rate.
        v += (target - v) * (1.0f - std::exp(-ImGui::GetIO().DeltaTime * 3.0f / seconds));

        // The last step, too small to see, is skipped so the value lands on its target.
        if (std::abs(target - v) < 0.002f) {
            v = target;
        }
    }

    return v;
}

ImGuiID item_part(const char* part) {
    return ImHashStr(part, 0, ImGui::GetItemID());
}

namespace {

// A choice's row makes its own sound (menu_choice), not the press's.
// The menu's free functions carry no state pointer; only the window thread touches it (11.4).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the reason above
bool g_quiet_row = false;

// One typeface from its bytes, at `pixels`: ImGui copies nothing (the bytes stay the program's),
// and Latin with its accents, as the subset holds.
ImFont* add_font(const unsigned char* bytes, unsigned int size, float pixels) {
    // An empty font file leaves no font to add.
    if (size == 0) {
        return nullptr;
    }

    ImFontConfig config;

    config.FontDataOwnedByAtlas = false;
    // Oversampled twice across and once down, so letters stay sharp between whole pixels.
    config.OversampleH = 2;
    config.OversampleV = 1;
    // Latin up to Latin Extended-A, the dashes to the ellipsis, and the four arrows U+2190 to
    // U+2193.
    static constexpr ImWchar kRanges[] = {0x0020, 0x017F, 0x2013, 0x2026, 0x2190, 0x2193, 0};

    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(
        // AddFontFromMemoryTTF takes void*; with FontDataOwnedByAtlas off, ImGui only reads it.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): the reason above
        const_cast<unsigned char*>(bytes),
        static_cast<int>(size),
        pixels,
        &config,
        kRanges
    );
}

}  // namespace

void add_menu_fonts(bool touch) {
    // Sizes in pixels at scale 1: text 15, headings 17, the open tab's title 30, kickers 12.
    const float body = std::round(15.0f * s.ui_scale);

    menu_fonts.body = add_font(openrac_font_inter, openrac_font_inter_size, body);
    menu_fonts.strong =
        add_font(openrac_font_inter_semibold, openrac_font_inter_semibold_size, body);
    menu_fonts.bar = add_font(openrac_font_inter_medium, openrac_font_inter_medium_size, body);
    menu_fonts.head = add_font(
        openrac_font_inter_semibold,
        openrac_font_inter_semibold_size,
        std::round(17.0f * s.ui_scale)
    );
    menu_fonts.title = add_font(
        openrac_font_inter_semibold,
        openrac_font_inter_semibold_size,
        std::round(30.0f * s.ui_scale)
    );
    menu_fonts.small = add_font(
        openrac_font_inter_semibold,
        openrac_font_inter_semibold_size,
        std::round(12.0f * s.ui_scale)
    );
    // Larger on a touch screen, for reading at arm's length and pressing with a finger.
    menu_fonts.panel = add_font(
        openrac_font_inter,
        openrac_font_inter_size,
        std::round((touch ? 16.0f : 14.0f) * s.ui_scale)
    );
    ImFont* fallback =
        ImGui::GetIO().Fonts->Fonts.empty() ? nullptr : ImGui::GetIO().Fonts->Fonts[0];

    // A typeface whose file had no bytes takes the atlas's first font, the overlay's own.
    for (ImFont** font :
         {&menu_fonts.body,
          &menu_fonts.strong,
          &menu_fonts.bar,
          &menu_fonts.head,
          &menu_fonts.title,
          &menu_fonts.small,
          &menu_fonts.panel}) {
        // Only a missing face takes the fallback.
        if (*font == nullptr) {
            *font = fallback;
        }
    }
}

void draw_logo(ImDrawList* list, ImVec2 left_middle, ImU32 mark, ImU32 name) {
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;

    // A negative index means the logo was never added to the atlas.
    const ImFontAtlasCustomRect* at =
        s.logo_rect >= 0 ? atlas->GetCustomRectByIndex(s.logo_rect) : nullptr;

    // Without the logo there is nothing to draw.
    if (at == nullptr) {
        return;
    }

    ImVec2 uv0;
    ImVec2 uv1;

    atlas->CalcCustomRectUV(at, &uv0, &uv1);
    const float w = at->Width;
    const float h = at->Height;
    // The capitals of "RAC" sit 63% of the way down the logo's box (y 320 to 455 of 176 to 510).
    const ImVec2 a(std::round(left_middle.x), std::round(left_middle.y - h * 0.633f));
    const float split = static_cast<float>(s.logo_name_x);
    const float uv_split = uv0.x + (uv1.x - uv0.x) * split / w;

    list->AddImage(
        atlas->TexID, a, ImVec2(a.x + split, a.y + h), uv0, ImVec2(uv_split, uv1.y), mark
    );
    list->AddImage(
        atlas->TexID,
        ImVec2(a.x + split, a.y),
        ImVec2(a.x + w, a.y + h),
        ImVec2(uv_split, uv0.y),
        uv1,
        name
    );
}

void focus_ring(ImDrawList* list, ImVec2 a, ImVec2 b, float round) {
    // The ring shows only while a gamepad or the keyboard moves the focus (ImGui's NavVisible).
    const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
    const float shown = tween(item_part("focus"), focused ? 1.0f : 0.0f, kFast);

    // A ring faded out all the way is not drawn.
    if (shown > 0.0f) {
        list->AddRect(a, b, ui_colors::fade(ui().amber, shown), round, 0, dp(2.0f));
    }
}

// Bands of `ink` at 35 degrees over [a, b], `strength` at its top left corner and fading out to
// none down and to the right: stripes, barely there, in a corner (user decision: the
// help pane's top left on a desktop, the drawer's top left on a phone).
void faint_stripes(ImDrawList* list, ImVec2 a, ImVec2 b, ImU32 ink, float strength) {
    // Bands 20 dp wide with gaps as wide, leaning 35 degrees from upright.
    const float band = dp(20.0f);
    const float lean = (b.y - a.y) * std::tan(35.0f * 3.14159265f / 180.0f);
    const ImU32 top = ui_colors::fade(ink, strength);
    const ImU32 bottom = ui_colors::fade(ink, 0.0f);

    list->PushClipRect(a, b, true);

    // One band every two band widths, from far enough left that a leaning band still covers the
    // left edge.
    for (float x = a.x - lean; x < b.x + lean; x += band * 2.0f) {
        const int first = list->VtxBuffer.Size;

        list->AddQuadFilled(
            ImVec2(x + band, a.y),
            ImVec2(x + band * 2.0f, a.y),
            ImVec2(x + band * 2.0f - lean, b.y),
            ImVec2(x + band - lean, b.y),
            IM_COL32_WHITE
        );

        // Each corner's colour by its height: the top's, fading to none at the bottom.
        for (int v = first; v < list->VtxBuffer.Size; ++v) {
            ImDrawVert& vert = list->VtxBuffer[v];
            const float down = std::clamp((vert.pos.y - a.y) / (b.y - a.y), 0.0f, 1.0f);
            const float across = std::clamp((vert.pos.x - a.x) / (b.x - a.x), 0.0f, 1.0f);

            vert.col = ui_colors::mix(top, bottom, std::min(1.0f, down + across));
        }
    }

    list->PopClipRect();
}

namespace {

// The heights a panel is cut at, top to foot, so each band between two cuts gets its own colours.
struct BandCuts {
    // It holds the most cuts: the top, two round ends, ten light bands and the foot.
    std::array<float, 16> y{};
    int count = 0;  // The cuts made, from y[0].
};

// Returns the cuts of a panel over [a, b] with its light `glow_depth` deep, rounded `round` at
// `corners`.
BandCuts band_cuts(ImVec2 a, ImVec2 b, float glow_depth, float round, ImDrawFlags corners) {
    BandCuts band;
    std::array<float, 16>& cuts = band.y;
    int& count = band.count;

    cuts[count++] = a.y;
    // A rounded end takes a band of its own, a pixel past its radius.
    const float top_round = (corners & ImDrawFlags_RoundCornersTop) ? round + 1.0f : 0.0f;
    const float bottom_round = (corners & ImDrawFlags_RoundCornersBottom) ? round + 1.0f : 0.0f;
    const float lowest = b.y - bottom_round;

    // The top's round corners get their own band when the panel is tall enough.
    if (a.y + top_round < lowest) {
        cuts[count++] = a.y + top_round;
    }

    // The light along the top fades over this many bands.
    constexpr int kBands = 10;

    // A cut at each step of the light, down to its depth.
    for (int i = 1; i <= kBands; ++i) {
        const float y = a.y + glow_depth * static_cast<float>(i) / kBands;

        // A step closer than half a pixel to the last cut, or into the foot's corners, makes no
        // band.
        if (y > cuts[count - 1] + 0.5f && y < lowest) {
            cuts[count++] = y;
        }
    }

    // The plain part between the light and the rounded foot is one band.
    if (lowest > cuts[count - 1]) {
        cuts[count++] = lowest;
    }

    cuts[count++] = b.y;

    return band;
}

}  // namespace

// The parameters are the signature menu_ui.h gives drawer.cpp and menu_window.cpp; kept.
// NOLINTNEXTLINE(readability-function-size): nine parameters, for the reason above
void panel_fill(
    ImDrawList* list,
    ImVec2 a,
    ImVec2 b,
    ImU32 top,
    ImU32 bottom,
    ImU32 glow,
    float glow_depth,
    float round,
    ImDrawFlags corners
) {
    // A panel with no height has nothing to draw.
    if (b.y <= a.y) {
        return;
    }

    // With no corner named, all four are rounded.
    if ((corners & ImDrawFlags_RoundCornersMask_) == 0) {
        corners |= ImDrawFlags_RoundCornersAll;
    }

    // Colours are set per vertex, so the panel is cut into bands down through the light; one
    // rect would fade the light over the whole height and not match a panel drawn over it.
    const BandCuts band = band_cuts(a, b, glow_depth, round, corners);
    const std::array<float, 16>& cuts = band.y;
    const int count = band.count;

    // Each band is drawn white with the panel's corners where it meets them, then coloured per
    // vertex.
    for (int i = 0; i + 1 < count; ++i) {
        ImDrawFlags flags = ImDrawFlags_RoundCornersNone;

        // The first band carries the top's round corners.
        if (i == 0) {
            flags |= corners & ImDrawFlags_RoundCornersTop;
        }

        // The last band carries the foot's.
        if (i + 2 == count) {
            flags |= corners & ImDrawFlags_RoundCornersBottom;
        }

        const int first = list->VtxBuffer.Size;

        list->AddRectFilled(
            ImVec2(a.x, cuts[i]), ImVec2(b.x, cuts[i + 1]), IM_COL32_WHITE, round, flags
        );

        // Each vertex blends top to bottom by height, and the glow over it, squared so it falls off
        // fast.
        for (int v = first; v < list->VtxBuffer.Size; ++v) {
            ImDrawVert& vert = list->VtxBuffer[v];
            const float t = std::clamp((vert.pos.y - a.y) / (b.y - a.y), 0.0f, 1.0f);
            const float lit = std::clamp(1.0f - (vert.pos.y - a.y) / glow_depth, 0.0f, 1.0f);

            vert.col = ui_colors::mix(ui_colors::mix(top, bottom, t), glow, lit * lit);
        }
    }
}

ImU32 panel_glow() {
    return ui_colors::mix(ui().panel_hi, ui().glow, 0.08f);
}

void primary_fill(ImDrawList* list, ImVec2 a, ImVec2 b, float round, float held) {
    // The launcher's main button: a flat fill of the accent, no edge, no stripes; darker while held.
    list->AddRectFilled(a, b, ui_colors::mix(ui().amber, ui().ink_deep, 0.18f * held), round);
}

void arrow(ImDrawList* list, ImVec2 tip, float dx, float dy, ImU32 ink) {
    // An arm 5 dp long, drawn 2 dp wide.
    const float arm = dp(5.0f);
    const ImVec2 back(tip.x - dx * arm, tip.y - dy * arm);

    const ImVec2 points[3] =
        {ImVec2(back.x - dy * arm, back.y - dx * arm),
         tip,
         ImVec2(back.x + dy * arm, back.y + dx * arm)};
    list->AddPolyline(points, 3, ink, ImDrawFlags_None, dp(2.0f));
}

namespace {

// A key that is a single symbol (an arrow, `, /) is drawn larger and centred by its own shape:
// at the caps' small size it would be a speck, and ` sits at the top of the line.
bool cap_sign(const std::string& key) {
    unsigned int c = 0;
    // One character in all: ASCII punctuation (under 0x80), or one of the arrows U+2190 to U+2193.
    const int length = ImTextCharFromUtf8(&c, key.c_str(), nullptr);

    return length == static_cast<int>(key.size())
           && (c < 0x80 ? std::ispunct(static_cast<int>(c)) != 0 : c >= 0x2190 && c <= 0x2193);
}

// The font and size a key cap's text is drawn in.
struct CapText {
    ImFont* font;
    float size;
};

// Returns the font and size for the text of the cap of `key`.
CapText cap_text(const std::string& key) {
    // Words and letters use the caps' small font at its own size.
    if (!cap_sign(key)) {
        return {menu_fonts.small, menu_fonts.small->FontSize};
    }

    // An arrow a little over the text's size; a mark, smaller of itself, in the titles' larger
    // letters at the size they were made at (scaled up, a glyph blurs).
    if (static_cast<unsigned char>(key[0]) >= 0x80) {
        return {menu_fonts.body, menu_fonts.body->FontSize * 1.25f};
    }

    return {menu_fonts.title, menu_fonts.title->FontSize};
}

}  // namespace

// The parameters are the signature menu_ui.h gives notifications.cpp; kept.
// NOLINTNEXTLINE(readability-function-size): eight parameters, for the reason above
void soft_shadow(
    ImDrawList* list,
    ImVec2 a,
    ImVec2 b,
    float round,
    float spread,
    float drop,
    int layers,
    float alpha
) {
    const ImU32 ink = ui_colors::fade(ui_colors::rgba(0, 0, 0, 255), alpha);

    // Largest layer first, so the smaller ones stack darker towards the box.
    for (int i = layers; i >= 1; --i) {
        const float grow = spread * static_cast<float>(i) / static_cast<float>(layers);

        list->AddRectFilled(
            ImVec2(a.x - grow, a.y - grow + drop),
            ImVec2(b.x + grow, b.y + grow + drop),
            ink,
            round + grow
        );
    }
}

float ease_out(float t) {
    return 1.0f - std::pow(1.0f - std::clamp(t, 0.0f, 1.0f), 4.0f);
}

namespace {

// A held LB or RB: the first repeat after this wait (s), then one tab every kTabRepeatRate (s).
// Slower than ImGui's key repeat, so each tab can be read as it passes.
constexpr float kTabRepeatDelay = 0.35f;
constexpr float kTabRepeatRate = 0.12f;

// Whether `key` stepped a tab this frame: its press, or a repeat while held.
bool tab_key(ImGuiKey key) {
    return ImGui::GetKeyPressedAmount(key, kTabRepeatDelay, kTabRepeatRate) > 0;
}

}  // namespace

int tab_step() {
    // LB and Page Up go back; checked first, so both held at once step back.
    if (tab_key(ImGuiKey_GamepadL1) || tab_key(ImGuiKey_PageUp)) {
        return -1;
    }

    // RB and Page Down go on.
    if (tab_key(ImGuiKey_GamepadR1) || tab_key(ImGuiKey_PageDown)) {
        return 1;
    }

    return 0;
}

float slide(float at, bool open) {
    const float dt = ImGui::GetIO().DeltaTime;

    return std::clamp(at + (open ? dt / kMedium : -dt / 0.2f), 0.0f, 1.0f);
}

float key_caps(ImDrawList* list, float x, float middle, std::string_view keys, float alpha) {
    float w = 0.0f;

    // One cap per key; the last key returns the width.
    while (true) {
        // "+" joins two keys, unless it ends the name ("Keypad +").
        const std::size_t plus = keys.find('+', 1);
        const bool joined = plus != std::string_view::npos && plus + 1 < keys.size();
        const std::string key(keys.substr(0, joined ? plus : keys.size()));

        // With no list, the cap is measured, not drawn.
        w += list != nullptr ? key_cap(list, x + w, middle, key, alpha) : key_cap_width(key);

        // The last key ends the row of caps.
        if (!joined) {
            return w;
        }

        // The "+" sits in 4 dp of space on each side.
        ImFont* font = menu_fonts.small;

        // A measure passes no list: nothing to draw.
        if (list != nullptr) {
            list->AddText(
                font,
                font->FontSize,
                ImVec2(x + w + dp(4.0f), beside_caps(font, middle)),
                ui_colors::fade(ui().dim, alpha),
                "+"
            );
        }

        w += font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, "+").x + dp(8.0f);
        keys.remove_prefix(plus + 1);
    }
}

float key_cap_height() {
    // A cap is 22 dp high.
    return dp(22.0f);
}

float key_cap_width(const std::string& key) {
    const CapText t = cap_text(key);
    const float w = t.font->CalcTextSizeA(t.size, FLT_MAX, 0.0f, key.c_str()).x;

    // 7 dp of room on each side of the text, and never narrower than it is high.
    return std::max(key_cap_height(), w + dp(14.0f));
}

ImVec2 centred_text(ImFont* font, float size, std::string_view text, ImVec2 centre) {
    const float scale = size / font->FontSize;
    float pen = 0.0f;
    float ink_left = 0.0f;
    float ink_right = 0.0f;
    bool first = true;

    // Measures the ink: from the first visible glyph's left edge to the last one's right.
    for (const char* at = text.data(); at < text.data() + text.size();) {
        unsigned int c = 0;

        at += ImTextCharFromUtf8(&c, at, text.data() + text.size());
        const ImFontGlyph* glyph = font->FindGlyph(static_cast<ImWchar>(c));

        // A character the font lacks takes no room.
        if (glyph == nullptr) {
            continue;
        }

        // A space moves the pen but has no ink.
        if (glyph->Visible) {
            // Only the first glyph with ink sets the left edge.
            ink_left = first ? pen + glyph->X0 * scale : ink_left;
            ink_right = pen + glyph->X1 * scale;
            first = false;
        }

        pen += glyph->AdvanceX * scale;
    }

    // A capital's top and bottom; a font without H falls back to its line box.
    const ImFontGlyph* cap = font->FindGlyph('H');
    const float cap_middle = cap != nullptr ? (cap->Y0 + cap->Y1) * 0.5f * scale : size * 0.5f;

    // Whole pixels: Dear ImGui truncates a text's position, which would set it up to a pixel left
    // of and above the middle.
    return ImVec2(
        std::round(centre.x - (ink_left + ink_right) * 0.5f), std::round(centre.y - cap_middle)
    );
}

float beside_caps(const ImFont* font, float middle) {
    // Centre a capital letter (0.727 of the size in Inter) rather than the line box, which has
    // room for descenders and would sit the letters low.
    return middle + menu_fonts.small->FontSize * 0.727f * 0.5f - font->Ascent;
}

float key_cap(ImDrawList* list, float x, float middle, const std::string& key, float alpha) {
    const float h = key_cap_height();
    const float w = key_cap_width(key);
    // On whole pixels, as its text is (centred_text), so the two share one middle.
    const ImVec2 a(std::round(x), std::round(middle - h * 0.5f));
    const ImVec2 b(a.x + std::round(w), a.y + std::round(h));
    const ImVec2 centre((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);

    // Filled as the launcher's pad glyphs and buttons (never black): the lighter control fill,
    // which still shows on a card. 4 px corners, no border.
    list->AddRectFilled(a, b, ui_colors::fade(ui().control_card_hi, alpha), dp(4.0f));
    const CapText t = cap_text(key);
    ImVec2 at = centred_text(t.font, t.size, key, centre);

    // A single sign is set by its own ink's middle, not a capital's height.
    if (cap_sign(key)) {
        // A sign is centred by its own shape, not by a capital's.
        unsigned int c = 0;

        ImTextCharFromUtf8(&c, key.c_str(), nullptr);

        // A font without the sign keeps the capital's place.
        if (const ImFontGlyph* glyph = t.font->FindGlyph(static_cast<ImWchar>(c))) {
            at.y =
                std::round(centre.y - (glyph->Y0 + glyph->Y1) * 0.5f * (t.size / t.font->FontSize));
        }
    }

    list->AddText(t.font, t.size, at, ui_colors::fade(ui().gold, alpha), key.c_str());

    return w;
}

void card_begin() {
    ImDrawList* list = ImGui::GetWindowDrawList();

    // Two layers: the rows on top, and under them the card's fill, drawn once its height is known.
    list->ChannelsSplit(2);
    list->ChannelsSetCurrent(1);
    s.card = {ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail().x, 0};
}

void card_end() {
    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImVec2 end(s.card.top.x + s.card.width, ImGui::GetCursorScreenPos().y);

    list->ChannelsSetCurrent(0);
    // A card is a flat fill with no frame, 12 px corners (no stripes on big surfaces).
    list->AddRectFilled(s.card.top, end, ui().panel_hi, dp(12.0f));
    list->ChannelsMerge();
}

void menu_heading(const char* title) {
    // 18 dp above a heading.
    ImGui::Dummy(ImVec2(0.0f, dp(18.0f)));
    // Before the fonts are added, the current font stands in.
    ImFont* font = menu_fonts.head != nullptr ? menu_fonts.head : ImGui::GetFont();

    // The heading font at its own size; a stand-in a little larger than the text.
    const float size =
        font == menu_fonts.head && font != nullptr ? font->FontSize : ImGui::GetFontSize() * 1.05f;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* list = ImGui::GetWindowDrawList();

    list->AddText(font, size, ImVec2(at.x + dp(4.0f), at.y), ui().gold, title);
    // A hairline after it to the card's edge, fading out, as the launcher's section rules.
    const float end = at.x + ImGui::GetContentRegionAvail().x;

    const float from =
        at.x + dp(4.0f) + font->CalcTextSizeA(size, FLT_MAX, 0.0f, title).x + dp(14.0f);

    // A gap shorter than 24 dp would show a stray mark; no hairline then.
    if (end - from > dp(24.0f)) {
        // Under the letters' middle, on a pixel's centre so the 1 px line stays sharp.
        const float y = std::round(at.y + size * 0.55f) + 0.5f;
        const ImU32 near = ui().line_strong;
        const ImU32 far = ui_colors::fade(ui().line, 0.0f);

        list->AddRectFilledMultiColor(
            ImVec2(from, y), ImVec2(end - dp(4.0f), y + 1.0f), near, far, far, near
        );
    }

    ImGui::Dummy(ImVec2(0.0f, size + dp(8.0f)));
}

namespace {

// Where a menu row is drawn: its height, its top left, its width and the list it is drawn into.
struct RowBox {
    float height;      // The row's height in pixels.
    ImVec2 at;         // Its top left, on the screen.
    float width;       // Its width in pixels.
    ImDrawList* list;  // The window's list the row is drawn into.
};

// Draws the hairline above `row` and its button, and sounds a press. Returns whether the row was
// pressed.
bool row_button(
    const RowBox& row, const char* label, const char* stable_id, const RowExtra* extra
) {
    const ImVec2 at = row.at;
    const float width = row.width;

    // A hairline between rows, inset 16 dp: every row but the card's first.
    if (s.card.rows++ > 0) {
        row.list->AddLine(
            ImVec2(at.x + dp(16.0f), at.y), ImVec2(at.x + width - dp(16.0f), at.y), ui().line
        );
    }

    // A row whose label changes keeps its id through `stable_id`.
    ImGui::PushID(stable_id ? stable_id : label);
    const bool pressed =
        ImGui::InvisibleButton("row", ImVec2(width, row.height), ImGuiButtonFlags_EnableNav);
    ImGui::PopID();

    // A press sounds, unless the row makes its own sound or is quiet.
    if (pressed && !g_quiet_row && !(extra != nullptr && extra->quiet)) {
        menu_sound(MenuSound::Confirm);
    }

    return pressed;
}

// Gives the row drawn last the focus when the menu asks for its first row to take it.
void take_first_focus(const RowBox& row) {
    // The menu has opened or changed tab: its first row takes the focus, so that the arrows and a
    // controller start there and the desktop's side says what it does.
    // On reopening a scrolled page, focus a row in view without scrolling back to the top.
    const auto& clip = ImGui::GetCurrentWindow()->ClipRect;

    // Only a row fully in view and not disabled takes that focus.
    if (s.menu_focus_first && row.at.y >= clip.Min.y && row.at.y + row.height <= clip.Max.y
        && !(ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled)) {
        s.menu_focus_first = false;
        ImGui::FocusItem();
    }
}

// Lights `row` under a press, the pointer or the focus, with the accent's bar at its left. Returns
// how far the bar is out, 0 to 1, which moves the label right.
float row_highlight(const RowBox& row) {
    ImDrawList* list = row.list;
    const ImVec2 at = row.at;
    const float width = row.width;
    const float height = row.height;

    // The lit area is inset 3 dp, with 6 dp corners.
    const ImVec2 a(at.x + dp(3.0f), at.y + dp(3.0f));
    const ImVec2 b(at.x + width - dp(3.0f), at.y + height - dp(3.0f));
    const float held = tween(item_part("held"), ImGui::IsItemActive() ? 1.0f : 0.0f, kFast);
    // Mouse hover: a fainter accent than a press. Not on a touch screen, where a finger only
    // presses.
    const bool over = !drawer_possible() && ImGui::IsItemHovered();
    const float hover = tween(item_part("hover"), over ? 1.0f : 0.0f, kFast);

    // A press or the pointer lights the row; the pointer at half strength.
    if (held > 0.0f || hover > 0.0f) {
        list->AddRectFilled(
            a, b, ui_colors::fade(pressed_fill(), std::max(held, hover * 0.5f)), dp(6.0f)
        );
    }

    focus_ring(list, a, b, dp(6.0f));
    // The row under the pointer or the focus: a short bar of the accent at its left, the label
    // moved a little right of it.
    const bool lit = over || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
    const float mark = tween(item_part("mark"), lit ? 1.0f : 0.0f, kFast);

    // The bar grows from the row's middle to 44 % of its height, 3 dp wide and 7 dp in.
    if (mark > 0.0f) {
        const float half = height * 0.22f * mark;

        list->AddRectFilled(
            ImVec2(at.x + dp(7.0f), at.y + height * 0.5f - half),
            ImVec2(at.x + dp(10.0f), at.y + height * 0.5f + half),
            ui_colors::fade(ui().amber, mark),
            dp(2.0f)
        );
    }

    return mark;
}

// Draws the extra's progress bar under the label at `text_at`, which it moves up, ending at
// `until` when the row has something `right_width` wide on its right.
void row_progress(
    const RowBox& row, float until, float right_width, const RowExtra& extra, ImVec2& text_at
) {
    ImDrawList* list = row.list;
    const float bar_end = right_width > 0.0f ? until : row.at.x + row.width - dp(16.0f);

    // No room for a bar (a narrow card, a wide value): none.
    if (bar_end > text_at.x + dp(4.0f) * 2.0f) {
        // The label up a little, the bar under it, as long as the label's room.
        text_at.y -= dp(4.0f);
        const float top = std::round(text_at.y + ImGui::GetFontSize() + dp(3.0f));
        const float end = bar_end;
        const float h = dp(4.0f);
        const float k = std::clamp(extra.progress, 0.0f, 1.0f);

        list->AddRectFilled(
            ImVec2(text_at.x, top), ImVec2(end, top + h), ui().line_strong, h * 0.5f
        );

        // An empty bar shows its track alone; a dim row's fill is grey.
        if (k > 0.0f) {
            list->AddRectFilled(
                ImVec2(text_at.x, top),
                ImVec2(std::min(end, text_at.x + std::max(h, (end - text_at.x) * k)), top + h),
                extra.dim ? ui().dim : ui().amber,
                h * 0.5f
            );
        }
    }
}

}  // namespace

// The parameters are the signature menu_ui.h gives the menu's other files; kept.
// NOLINTNEXTLINE(readability-function-size): six parameters, for the reason above
bool menu_row(
    const char* label,
    ImU32 ink,
    const RowRight& right,
    float right_width,
    const char* stable_id,
    const RowExtra* extra
) {
    const RowBox row{
        .height = dp(s.menu_row_height),
        .at = ImGui::GetCursorScreenPos(),
        .width = ImGui::GetContentRegionAvail().x,
        .list = ImGui::GetWindowDrawList(),
    };
    const float height = row.height;
    const ImVec2 at = row.at;
    const float width = row.width;
    ImDrawList* list = row.list;
    const bool pressed = row_button(row, label, stable_id, extra);

    take_first_focus(row);
    const float mark = row_highlight(row);

    ImVec2 text_at(
        at.x + dp(16.0f) + dp(4.0f) * mark, at.y + (height - ImGui::GetFontSize()) * 0.5f
    );
    const bool has_bar = extra != nullptr && extra->progress >= 0.0f;

    // An icon goes first, and the label starts 10 dp after it.
    if (extra != nullptr && extra->icon) {
        // The icon a little larger than the letters, before them.
        const float size = std::round(ImGui::GetFontSize() * 1.4f);

        extra->icon(list, ImVec2(text_at.x, std::round(at.y + (height - size) * 0.5f)), size);
        text_at.x += size + dp(10.0f);
    }

    // The label ends 10 dp before what the right side draws; a bar runs to the right side or the
    // inset.
    const float until = at.x + width - dp(16.0f) - right_width - dp(10.0f);

    // A row with a progress bar draws it under its label.
    if (has_bar) {
        row_progress(row, until, right_width, *extra, text_at);
    }

    // With something on the right, the label stops short of it.
    if (right_width > 0.0f) {
        // Up to what the right side draws: a longer label is cut short with "...".
        ImGui::PushStyleColor(ImGuiCol_Text, ink);
        ImGui::RenderTextEllipsis(
            list,
            text_at,
            ImVec2(until, text_at.y + ImGui::GetFontSize()),
            until,
            until,
            label,
            nullptr,
            nullptr
        );
        ImGui::PopStyleColor();
    } else {
        list->AddText(text_at, ink, label);
    }

    // What the row shows on its right is drawn from the right edge, 16 dp in.
    if (right) {
        right(list, ImVec2(at.x + width - dp(16.0f), at.y + height * 0.5f));
    }

    return pressed;
}

bool menu_row(const char* label, ImU32 ink) {
    return menu_row(label, ink, RowRight());
}

bool menu_switch(const char* label, bool on, bool enabled, const RowExtra* extra) {
    ImGui::BeginDisabled(!enabled);
    // menu_row calls this lambda on the menu's thread to draw the switch: a 46 by 26 dp track and
    // its knob.
    const bool pressed = menu_row(
        label,
        enabled ? ui().text : ui().dim,
        [on, enabled](ImDrawList* list, ImVec2 right) {
            const float k = tween(item_part("switch"), on ? 1.0f : 0.0f, kMedium);
            const float h = dp(26.0f);
            const ImVec2 a(right.x - dp(46.0f), right.y - h * 0.5f);
            const ImVec2 b(right.x, right.y + h * 0.5f);
            const ImU32 active = enabled ? ui().brand : ui().line_strong;
            list->AddRectFilled(a, b, ui_colors::mix(ui().ink_deep, active, k), h * 0.5f);
            list->AddRect(a, b, ui_colors::mix(ui().line_strong, active, k), h * 0.5f);
            const float knob = h * 0.5f - dp(4.0f);
            const float from = a.x + h * 0.5f;
            const float to = b.x - h * 0.5f;
            list->AddCircleFilled(
                ImVec2(from + (to - from) * k, right.y),
                knob,
                enabled ? ui_colors::mix(ui().dim, ui().text, k) : ui().dim
            );
        },
        // A row with an extra keeps 46 dp for the switch, so its bar ends before it.
        extra != nullptr ? dp(46.0f) : 0.0f,
        nullptr,
        extra
    );
    ImGui::EndDisabled();

    return pressed;
}

namespace {

// Returns the way a choice's value moves for this frame's press of its row and the arrow keys: -1
// back, 1 on, 0 not at all. `column_left` and `back_until` are where the value's column and its
// back half end, as the row was drawn.
int choice_move(bool pressed, float column_left, float back_until) {
    int by = 0;

    // A tap or click on the value's arrows moves it; one on the row's name only picks the row.
    if (pressed && ImGui::IsMouseReleased(0)) {
        const ImGuiIO& io = ImGui::GetIO();

        // The press began on the value's column, so its left or right half picks the way.
        if (io.MouseClickedPos[0].x >= column_left) {
            // Left of 35 % of the column moves the value back, the rest on.
            by = io.MousePos.x < back_until ? -1 : 1;
        }
    } else if (pressed) {
        by = 1;  // a controller's or a keyboard's press
    }

    // While the row has the focus, the arrow keys move its value too.
    if (ImGui::IsItemFocused()) {
        // The arrow keys, which the d-pad also presses (feed_gamepads); not the sticks.
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            by = -1;
        } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            by = 1;
        }
    }

    return by;
}

// Returns the sound of a choice's move: Denied when `blocked` at an end, Confirm for a press, and
// the cursor's sound for a move.
MenuSound move_sound(bool blocked, bool pressed) {
    // Denied at an end, whatever moved it.
    if (blocked) {
        return MenuSound::Denied;
    }

    // Confirm for a press, the cursor's sound for a move.
    return pressed ? MenuSound::Confirm : MenuSound::Cursor;
}

}  // namespace

// The parameters are the signature menu_ui.h gives menu_controls.cpp and menu_items.cpp; kept.
// NOLINTNEXTLINE(readability-function-size): seven parameters, for the reason above
int menu_choice(
    const char* label,
    const std::string& value,
    bool can_lower,
    bool can_raise,
    bool enabled,
    const char* stable_id,
    const RowExtra* extra
) {
    float back_until = 0.0f;   // a press left of this moves the value back
    float column_left = 0.0f;  // a press that came down left of this (on the label) moves nothing
    // The values of every row in one column, centred between its arrows; a label too long for
    // what is left of the row ends in "..." (the drawer's "Anisotropic filtering").
    // The column is 48 % of the card, at most 190 dp.
    const float column = std::min(s.card.width * 0.48f, dp(190.0f));

    // menu_row calls this lambda while drawing the row; it also records where a press counts.
    const auto draw = [&](ImDrawList* list, ImVec2 right) {
        const float left = right.x - column;
        const ImU32 off = ui_colors::fade(ui().dim, 0.35f);
        arrow(list, ImVec2(left, right.y), -1.0f, 0.0f, enabled && can_lower ? ui().amber : off);
        arrow(list, ImVec2(right.x, right.y), 1.0f, 0.0f, enabled && can_raise ? ui().amber : off);
        ImFont* font = ImGui::GetFont();
        list->AddText(
            centred_text(font, ImGui::GetFontSize(), value, ImVec2(left + column * 0.5f, right.y)),
            enabled ? ui().gold : ui().dim,
            value.c_str()
        );
        back_until = left + column * 0.35f;
        column_left = left - dp(12.0f);
    };
    g_quiet_row = true;  // the row's sound is the value's (below)
    ImGui::BeginDisabled(!enabled);
    const bool pressed =
        menu_row(label, enabled ? ui().text : ui().dim, draw, column + dp(8.0f), stable_id, extra);
    ImGui::EndDisabled();
    g_quiet_row = false;

    // A greyed-out row moves nothing.
    if (!enabled) {
        return 0;
    }

    const int by = choice_move(pressed, column_left, back_until);
    const bool blocked = (by < 0 && !can_lower) || (by > 0 && !can_raise);

    // A move sounds, even one blocked at an end.
    if (by != 0) {
        // As the game's lists: the cursor's sound for a value moved, Confirm for one pressed, and
        // Denied past either end.
        menu_sound(move_sound(blocked, pressed));
    }

    return blocked ? 0 : by;
}

namespace {

// Where a slider's row put its parts as it was drawn, for its press.
struct SliderTrack {
    float left = 0.0f;         // The column's left end, at the lower arrow.
    float track_left = 0.0f;   // The track's left end.
    float track_right = 0.0f;  // The track's right end.
    float right_x = 0.0f;      // The column's right end, at the upper arrow.
    float text_room = 0.0f;    // The value's room, right of the track.
    bool touch = false;        // True on a touch screen, where a finger holds the slider.
};

// The value a slider's press leaves, and the step an arrow's press moves (-1, 1, or 0 for none).
struct SliderMove {
    int next = 0;  // The value after the press.
    int by = 0;    // The arrow's step.
};

// Returns the step of `slider` nearest the pointer along its track, drawn as `track`.
int slider_at_pointer(const SliderValue& slider, const SliderTrack& track) {
    const ImGuiIO& io = ImGui::GetIO();

    const float fraction = std::clamp(
        (io.MousePos.x - track.track_left) / (track.track_right - track.track_left), 0.0f, 1.0f
    );
    const int steps =
        (slider.maximum - slider.minimum) / slider.step;  // a part step is not reached

    return slider.minimum
           + slider.step * static_cast<int>(std::lround(fraction * static_cast<float>(steps)));
}

// Returns what this frame's press or drag does to `slider`, drawn as `track`; `pressed` is the
// row's press. Sets `label_pressed`, when given, when the press was on the row's label.
SliderMove slider_press(
    const SliderValue& slider, const SliderTrack& track, bool pressed, bool* label_pressed
) {
    const float left = track.left;
    const float track_left = track.track_left;
    const float track_right = track.track_right;
    // Where the finger or the mouse came down: on an arrow, or on the track or near it.
    const float start_x = ImGui::GetIO().MouseClickedPos[0].x;
    const bool on_lower = start_x >= left - dp(12.0f) && start_x < track_left - dp(4.0f);

    const bool on_raise =
        start_x > track_right + track.text_room && start_x <= track.right_x + dp(12.0f);
    const bool on_track = start_x >= track_left - dp(4.0f) && start_x <= track_right + dp(8.0f);
    const bool active = ImGui::IsItemActive() && ImGui::IsMouseDown(0);

    // The hold ends when the finger or the mouse button lets go.
    if (!ImGui::IsMouseDown(0)) {
        s.slider_held = false;
    }

    int next = slider.value;
    int by = 0;

    // The label is the part of the row left of the slider's column, 12 dp from it.
    if (label_pressed != nullptr) {
        *label_pressed = pressed && start_x < left - dp(12.0f);
    }

    // A press on an arrow moves one step.
    if (pressed && (on_lower || on_raise)) {
        // The lower arrow steps down, the other up.
        by = on_lower ? -1 : 1;
    } else if (track.touch) {
        // A finger moved sideways first holds the slider, which then follows it until it lets go;
        // moved up or down first, it scrolls the drawer (drag_scroll) and the row lets go. A tap
        // on the track puts the value there.
        const ImVec2 moved = ImGui::GetMouseDragDelta(0, 0.0f);

        // More than 6 dp sideways, and more across than down, holds the slider.
        if (active && on_track && !s.slider_held && std::abs(moved.x) > dp(6.0f)
            && std::abs(moved.x) > std::abs(moved.y)) {
            s.slider_held = true;
        }

        // A held slider follows the finger; a tap on the track jumps there.
        if ((active && s.slider_held) || (on_track && pressed)) {
            next = slider_at_pointer(slider, track);
        }
    } else if (on_track && (active || pressed)) {
        // With a mouse, a press or drag on the track puts the value under it.
        next = slider_at_pointer(slider, track);
    }

    return {next, by};
}

// Returns the slider's new value from its press `move` and the arrow keys, and sounds the move.
int slider_step(const SliderValue& slider, SliderMove move) {
    const int value = slider.value;
    const ImGuiIO& io = ImGui::GetIO();
    int next = move.next;
    int by = move.by;

    // The arrow keys, which the d-pad also presses (feed_gamepads): a step each, held to repeat.
    if (ImGui::IsItemFocused()) {
        // Left steps down and right steps up.
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            by = -1;
        } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            by = 1;
        }
    }

    // An arrow or key moved it a step.
    if (by != 0) {
        // Shift moves ten steps at a time.
        next = std::clamp(
            value + by * slider.step * (io.KeyShift ? 10 : 1), slider.minimum, slider.maximum
        );
    }

    // As the choice rows: the cursor's sound for each step it moves, Denied past either end.
    if (next != value) {
        menu_sound(MenuSound::Cursor);
    } else if (by != 0) {
        menu_sound(MenuSound::Denied);
    }

    return next;
}

// Draws a slider using the same focus and divider as the choice rows: its value between two arrows
// (a tap on one moves it a step), and a track to drag between them. `text` is the value as shown;
// `label_pressed`, when given, says whether the row's label (left of the slider) was pressed.
int slider_row(
    const char* label,
    const SliderValue& slider,
    const std::string& text,
    bool* label_pressed,
    bool enabled = true
) {
    const int value = slider.value;
    // The choice rows' column, so that the arrows line up with theirs.
    // The column is 48 % of the card, at most 190 dp.
    const float column = std::min(s.card.width * 0.48f, dp(190.0f));
    const float arrow_room = dp(16.0f);  // each arrow's part of the column, which a tap on it hits
    SliderTrack track{.text_room = dp(42.0f), .touch = drawer_possible()};  // value's: "120%"

    // menu_row calls this lambda while drawing the row; it also records the track's ends for the
    // press.
    const auto draw = [&](ImDrawList* list, ImVec2 right) {
        const float left = right.x - column;
        const float track_left = left + arrow_room;
        const float track_right = right.x - arrow_room - track.text_room;
        track.left = left;
        track.right_x = right.x;
        track.track_left = track_left;
        track.track_right = track_right;
        const ImU32 off = ui_colors::fade(ui().dim, 0.35f);
        // Greyed out, as a disabled choice: dim arrows, knob and value.
        const ImU32 accent = enabled ? ui().amber : ui().dim;
        const bool lower = enabled && value > slider.minimum;
        arrow(list, ImVec2(left, right.y), -1.0f, 0.0f, lower ? accent : off);
        arrow(list, right, 1.0f, 0.0f, enabled && value < slider.maximum ? accent : off);
        const float fraction = static_cast<float>(value - slider.minimum)
                               / static_cast<float>(slider.maximum - slider.minimum);
        const ImVec2 start(track_left, right.y);
        const ImVec2 knob(std::lerp(track_left, track_right, fraction), right.y);
        list->AddLine(start, ImVec2(track_right, right.y), ui().line_strong, dp(3.0f));
        list->AddLine(start, knob, accent, dp(3.0f));
        // The knob grows while a finger holds it, so that it shows beside the finger what moves.
        const bool held = s.slider_held && ImGui::IsItemActive();
        const float big = tween(item_part("knob"), held ? 1.0f : 0.0f, kFast);
        const float radius = track.touch ? dp(7.0f) : dp(5.0f);
        list->AddCircleFilled(knob, radius + dp(4.0f) * big, accent);
        list->AddText(
            centred_text(
                ImGui::GetFont(),
                ImGui::GetFontSize(),
                text,
                ImVec2(track_right + track.text_room * 0.5f + dp(4.0f), right.y)
            ),
            enabled ? ui().gold : ui().dim,
            text.c_str()
        );
    };
    // The row's sound is the slider's (below).
    g_quiet_row = true;
    ImGui::BeginDisabled(!enabled);
    const bool pressed = menu_row(label, enabled ? ui().text : ui().dim, draw, column + dp(8.0f));

    ImGui::EndDisabled();
    g_quiet_row = false;

    // A greyed-out slider keeps its value.
    if (!enabled) {
        return value;
    }

    return slider_step(slider, slider_press(slider, track, pressed, label_pressed));
}
}  // namespace

int menu_percent_slider(const char* label, const SliderValue& slider, bool enabled) {
    return slider_row(label, slider, std::format("{}%", slider.value), nullptr, enabled);
}

int menu_number_slider(
    const char* label, int index, int count, const std::string& text, bool* label_pressed
) {
    return slider_row(
        label,
        {.value = index, .minimum = 0, .maximum = std::max(count, 1), .step = 1},
        text,
        label_pressed
    );
}

bool menu_button(const char* label) {
    // The button is 46 dp high, with 6 dp corners and a focus ring 3 dp outside it.
    const float height = dp(46.0f);
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const ImVec2 b(a.x + ImGui::GetContentRegionAvail().x, a.y + height);

    const bool pressed =
        ImGui::InvisibleButton(label, ImVec2(b.x - a.x, height), ImGuiButtonFlags_EnableNav);

    // A press sounds.
    if (pressed) {
        menu_sound(MenuSound::Confirm);
    }

    ImDrawList* list = ImGui::GetWindowDrawList();
    const float round = dp(6.0f);

    primary_fill(
        list, a, b, round, tween(item_part("held"), ImGui::IsItemActive() ? 1.0f : 0.0f, kFast)
    );
    focus_ring(
        list,
        ImVec2(a.x - dp(3.0f), a.y - dp(3.0f)),
        ImVec2(b.x + dp(3.0f), b.y + dp(3.0f)),
        round + dp(3.0f)
    );
    // In SemiBold, as the launcher's main button.
    ImFont* font = menu_fonts.strong;

    list->AddText(
        font,
        font->FontSize,
        centred_text(font, font->FontSize, label, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f)),
        ui().bar_ink,
        label
    );

    return pressed;
}

namespace {

// Draws a sub-tab's button over [a, b] named `name`, lit when it is the `current` tab, under the
// pointer, or with the focus. Its button is the item drawn last.
void draw_sub_tab(ImVec2 a, ImVec2 b, const char* name, bool current) {
    ImFont* font = menu_fonts.strong;
    const float round = dp(6.0f);
    // The picked one's tint: the launcher's --on-fill, its accent mixed 22 % into the page's ink.
    const ImU32 on_fill = ui_colors::mix(ui().ink, ui().amber, 0.22f);
    ImDrawList* list = ImGui::GetWindowDrawList();
    const float on = tween(item_part("on"), current ? 1.0f : 0.0f, kFast);

    const float hover = tween(
        item_part("hover"),
        !drawer_possible() && ImGui::IsItemHovered() && !current ? 1.0f : 0.0f,
        kFast
    );
    const ImU32 rest = ui_colors::mix(control_fill(), pressed_fill(), hover);

    list->AddRectFilled(a, b, ui_colors::mix(rest, on_fill, on), round);
    focus_ring(
        list,
        ImVec2(a.x - dp(3.0f), a.y - dp(3.0f)),
        ImVec2(b.x + dp(3.0f), b.y + dp(3.0f)),
        round + dp(3.0f)
    );
    list->AddText(
        font,
        font->FontSize,
        centred_text(font, font->FontSize, name, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f)),
        ui_colors::mix(ui_colors::mix(ui().soft, ui().text, hover), ui().amber, on),
        name
    );
}

}  // namespace

int menu_sub_tabs(
    const char* const* names, const char* const* helps, int count, int current, int entry
) {
    // As far under the title as a section's heading is, and as far over the first heading.
    ImGui::Dummy(ImVec2(0.0f, dp(18.0f)));
    ImFont* font = menu_fonts.strong;
    const float height = dp(40.0f);
    int picked = current;

    // Each name is a button of its own, sized to it with 18 dp on each side.
    for (int i = 0; i < count; ++i) {
        // A gap of 6 dp after every button but the first.
        if (i > 0) {
            ImGui::SameLine(0.0f, dp(6.0f));  // each a button of its own, with room between
        }

        const ImVec2 text = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, names[i]);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const ImVec2 b(a.x + text.x + dp(36.0f), a.y + height);

        const bool pressed =
            ImGui::InvisibleButton(names[i], ImVec2(b.x - a.x, height), ImGuiButtonFlags_EnableNav);

        // A press on another tab picks it and turns the page.
        if (pressed && i != current) {
            menu_sound(MenuSound::Page);
            picked = i;
        }

        // The menu has opened or changed tab: the picked one takes the focus, as a first row
        // would.
        if (s.menu_focus_first && i == current) {
            s.menu_focus_first = false;
            ImGui::FocusItem();
        }

        note_hover_row(entry, names[i], names[i], helps[i]);  // its own name in the help heading
        draw_sub_tab(a, b, names[i], i == current);
    }

    return picked;
}

void menu_note(const char* line, ImU32 ink) {
    // First in its card, as far from the card's top as a row's label is.
    ImGui::Dummy(ImVec2(0.0f, dp(s.card.rows == 0 ? 14.0f : 10.0f)));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + dp(16.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(ink));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - dp(16.0f));
    ImGui::TextUnformatted(line);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0.0f, dp(10.0f)));
    ++s.card.rows;
}

namespace {

// How a card's key rows are laid out: in one column or two, each with its widest caps and words.
struct KeyColumns {
    std::array<float, 2> caps{};   // Each column's widest caps, with their gaps.
    std::array<float, 2> words{};  // Each column's widest words.
    int columns = 1;               // 2 when two columns fit side by side.
    float second = 0.0f;           // Where the second column starts, from the card's inner left.
};

// Returns the columns `rows` take in the card, their caps `gap` apart and their words in `body`.
KeyColumns key_columns(const std::vector<KeyRow>& rows, float gap, ImFont* body) {
    KeyColumns layout;
    std::array<float, 2>& caps = layout.caps;
    std::array<float, 2>& words = layout.words;

    // The width of a row's caps, a gap after each.
    const auto caps_of = [&](const KeyRow& row) {
        float w = 0.0f;

        // Each cap and its gap.
        for (const std::string& key : row.keys) {
            w += key_cap_width(key) + gap;
        }

        return w;
    };
    // The width of a row's words.
    const auto words_of = [&](const KeyRow& row) {
        return body->CalcTextSizeA(body->FontSize, FLT_MAX, 0.0f, row.does.c_str()).x;
    };
    // Two columns, filled row by row, when they fit side by side; each lines its words up after
    // its own widest caps.
    const float inner = ImGui::GetContentRegionAvail().x - dp(32.0f);

    // The widest caps and words of each column: even rows on the left, odd on the right.
    for (std::size_t i = 0; i < rows.size(); ++i) {
        caps[i % 2] = std::max(caps[i % 2], caps_of(rows[i]));
        words[i % 2] = std::max(words[i % 2], words_of(rows[i]));
    }

    const float between = dp(32.0f);

    // Two columns fit when both, 16 dp of margin and 32 dp between them fit the card's inner width.
    const bool two =
        rows.size() > 1 && caps[0] + words[0] + caps[1] + words[1] + dp(16.0f) + between <= inner;

    // One column lines its words up after the widest caps of all.
    if (!two) {
        caps[0] = std::max(caps[0], caps[1]);
    }

    // The second column starts half way or after the first's widest row, whichever is further.
    layout.columns = two ? 2 : 1;
    layout.second = std::max(inner * 0.5f, caps[0] + dp(8.0f) + words[0] + between);

    return layout;
}

}  // namespace

void menu_key_rows(const std::vector<KeyRow>& rows) {
    const float gap = dp(4.0f);
    ImFont* body = menu_fonts.body;
    const KeyColumns layout = key_columns(rows, gap, body);
    const std::array<float, 2>& caps = layout.caps;
    const int columns = layout.columns;
    const float second = layout.second;
    ImDrawList* list = ImGui::GetWindowDrawList();
    const float line = dp(32.0f);

    // 8 dp above the first item of a card, 4 dp above a later one.
    ImGui::Dummy(ImVec2(0.0f, dp(s.card.rows == 0 ? 8.0f : 4.0f)));

    // One line of the card for each `columns` rows.
    for (std::size_t i = 0; i < rows.size(); i += static_cast<std::size_t>(columns)) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float middle = at.y + line * 0.5f;

        // Each row of this line, left column first.
        for (int c = 0; c < columns && i + static_cast<std::size_t>(c) < rows.size(); ++c) {
            const KeyRow& row = rows[i + static_cast<std::size_t>(c)];
            // The second column starts at `second`.
            const float left = at.x + dp(16.0f) + (c == 0 ? 0.0f : second);
            float x = left;

            // The caps side by side, `gap` apart.
            for (const std::string& key : row.keys) {
                x += key_cap(list, x, middle, key, 1.0f) + gap;
            }

            list->AddText(
                body,
                body->FontSize,
                ImVec2(std::round(left + caps[c] + dp(4.0f)), beside_caps(body, middle)),
                ui().text,
                row.does.c_str()
            );
        }

        ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, line));
    }

    ImGui::Dummy(ImVec2(0.0f, dp(6.0f)));
    ++s.card.rows;
}

// Opening pauses the game, as an emulator's menu does; closing leaves it as Keep paused says
// (paused as before it opened, unless changed there). An online match goes on (holding).
void set_menu(bool open) {
    // Opening an open menu or closing a shut one changes nothing.
    if (open == s.menu_open) {
        return;
    }

    s.menu_open = open;

    // Opening keeps the pause from before, pauses, and starts with the menu focused at rest.
    if (open) {
        s.menu_opened_ns = SDL_GetTicksNS();
        s.keep_paused = s.paused;
        s.paused = true;
        s.held_frames = 0;
        s.menu_focus = true;
        s.menu_scroll.velocity = 0.0f;  // a flick from the last time does not glide on
        dismiss("menu.hint");           // the hint at the start has done its work
    } else {
        // Closing stops a scroll on its target and restores the pause from before it opened.
        s.menu_motion.scroll_target = s.menu_motion.scroll_shown;
        s.paused = s.keep_paused;
    }
}

void open_multiplayer_menu() {
    // The menu that is up already stays where it is.
    if (s.menu_open) {
        return;
    }

    set_menu(true);

    // A touch screen has one list of sections, a desktop a tab for each.
    if (drawer_possible()) {
        drawer_multiplayer();
    } else {
        s.menu_want_tab = static_cast<int>(menu::Tab::Multiplayer);
    }
}

// The menu is out of the picture: what waited for that.
void menu_closed() {
    s.menu_confirm_reset = false;
    s.quit_asked = false;

    // The buttons and keys that closed it (the menu button, B, Esc) are not the game's too.
    if (platform::Input* input = frontend::input()) {
        input->hold_back_held();
    }

    s.drawer_controller = false;  // the drawer opens again with its own rows alone
    s.drawer_controller_at = 0.0f;

    // A screenshot asked for while the menu was open is taken now that it is gone.
    if (s.shot_when_shut) {
        s.shot_when_shut = false;
        s.shot_tick = s.tick;
    }
}

}  // namespace openrac::frontend::debug_overlay
