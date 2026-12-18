// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Notification cards (debug_overlay.h): they slide in at the top of the screen, stack, and slide
// away. Icons are drawn with lines, so no icon font is needed.

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <imgui.h>
#include <string>
#include <string_view>
#include <vector>

#include "debug/menu_ui.h"
#include "debug/overlay.h"

namespace openrac::frontend::debug_overlay {

namespace {

// One card on screen.
struct Slot {
    Notification n;       // what the card says
    double left = 0.0;    // seconds left on screen
    float in = 0.0f;      // 0 to 1 while sliding in
    float out = 0.0f;     // 0 to 1 while sliding out
    bool going = false;   // timed out, dismissed or pushed out by newer slots
    float y = 0.0f;       // drawn top; eases to its place when a card above leaves
    bool placed = false;  // y set at least once
    ImVec2 a{}, b{};      // where it was drawn last, for a press on it
    float alpha = 0.0f;   // how much it showed then; 0 hidden
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the overlay's free functions
// carry no state pointer; only the window thread touches these (11.4).
// The cards up or leaving, oldest first. Only the window thread, which draws the overlay, touches
// them.
std::vector<Slot> g_slots;
float g_stack_shown = 1.0f;  // 0 while the menu hides the slots
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

constexpr std::size_t kMost = 4;  // slots at once; a new one pushes out the oldest timed one
constexpr float kIn = 0.45f;      // seconds to slide in
constexpr float kOut = 0.32f;     // seconds to slide out

// Returns the colour of a card's tone: its icon and its line of time left.
ImU32 tone_colour(Tone tone) {
    // Each tone has its own colour; an unknown value falls back to the accent below.
    switch (tone) {
        case Tone::Info:
            return ui().amber;
        case Tone::Done:
            return ui_colors::rgba(0x8f, 0xd6, 0x94);  // green
        case Tone::Warning:
            return ui_colors::rgba(0xff, 0xc8, 0x57);  // yellow
        case Tone::Error:
            return ui().err;
        case Tone::Live:
            return ui_colors::rgba(0xff, 0x5f, 0x5f);  // red
        case Tone::Bolt:
            return ui_colors::rgba(0xb3, 0x8c, 0xff);  // violet
    }

    return ui().amber;
}

// Draws the Error icon's cross around `c`, its arms `k` long, in `ink`, `w` thick.
void draw_cross(ImDrawList* list, ImVec2 c, float k, ImU32 ink, float w) {
    list->AddLine(
        ImVec2(c.x - k * 0.75f, c.y - k * 0.75f), ImVec2(c.x + k * 0.75f, c.y + k * 0.75f), ink, w
    );
    list->AddLine(
        ImVec2(c.x + k * 0.75f, c.y - k * 0.75f), ImVec2(c.x - k * 0.75f, c.y + k * 0.75f), ink, w
    );
}

// The icon inside the circle at the card's left: centre `c`, circle radius `r`.
void mark(ImDrawList* list, ImVec2 c, float r, Tone tone, ImU32 ink) {
    const float w = dp(2.0f);
    const float k = r * 0.42f;

    // Each tone has its own icon, drawn with lines.
    switch (tone) {
        case Tone::Info:  // the menu's three bars
            // Three bars, one a step above and one a step below the middle.
            for (int i = -1; i <= 1; ++i) {
                const float y = c.y + static_cast<float>(i) * k * 0.7f;

                list->AddLine(ImVec2(c.x - k, y), ImVec2(c.x + k, y), ink, w);
            }

            break;
        // A tick.
        case Tone::Done: {
            const ImVec2 tick[] = {
                ImVec2(c.x - k, c.y + k * 0.05f),
                ImVec2(c.x - k * 0.3f, c.y + k * 0.7f),
                ImVec2(c.x + k, c.y - k * 0.6f),
            };
            list->AddPolyline(tick, 3, ink, ImDrawFlags_None, w);
            break;
        }
        // An exclamation mark.
        case Tone::Warning:
            list->AddLine(ImVec2(c.x, c.y - k), ImVec2(c.x, c.y + k * 0.25f), ink, w);
            list->AddCircleFilled(ImVec2(c.x, c.y + k * 0.8f), w * 0.75f, ink);
            break;
        // A cross.
        case Tone::Error:
            draw_cross(list, c, k, ink, w);
            break;
        // A dot.
        case Tone::Live: {
            // Pulses like a camera's recording light.
            // Its alpha swings between 0.2 and 1, four radians a second.
            const float beat = 0.6f + 0.4f * std::sin(static_cast<float>(ImGui::GetTime()) * 4.0f);
            list->AddCircleFilled(c, k * 0.85f, ui_colors::fade(ink, beat));
            break;
        }
        // A bolt.
        case Tone::Bolt: {
            // A lightning bolt: down from the top right, a step left, down to the bottom left.
            const ImVec2 bolt[] = {
                ImVec2(c.x + k * 0.35f, c.y - k),
                ImVec2(c.x - k * 0.45f, c.y + k * 0.1f),
                ImVec2(c.x + k * 0.45f, c.y - k * 0.1f),
                ImVec2(c.x - k * 0.35f, c.y + k),
            };
            list->AddPolyline(bolt, 4, ink, ImDrawFlags_None, w);
            break;
        }
    }
}

// A card's measured content, used for its size and when drawing it.
struct Layout {
    float width = 0.0f;    // the content's, right of the mark
    float height = 0.0f;   // the content's
    float title_h = 0.0f;  // the title's
    float keys_w = 0.0f;   // the caps' line, 0 without keys
    float text_h = 0.0f;   // the second line's, caps or text
    std::string title;     // the lines as drawn: wrapped, and cut with "..." past their limit
    std::string text;      // the second line's text, as drawn
    std::string where;     // where a file went, as drawn
};

constexpr float kOrWidth = 22.0f;  // the "or" between two ways, in dp
// The most lines each part of a card takes; more ends in "...".
constexpr int kTitleLines = 2;
constexpr int kTextLines = 3;

// Returns the width of `text` in `font` at its own size.
float text_width(ImFont* font, std::string_view text) {
    return font
        ->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, text.data(), text.data() + text.size())
        .x;
}

// The byte where the UTF-8 character after `at` starts.
std::size_t next_char(std::string_view text, std::size_t at) {
    ++at;

    // UTF-8 continuation bytes (10xxxxxx) belong to the character before.
    while (at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80) {
        ++at;
    }

    return at;
}

// Shortens `last` one character at a time until it and "..." fit in `width`, then adds "...".
void end_with_dots(ImFont* font, std::string& last, float width) {
    // One character off the end at a time until the line and "..." fit.
    while (!last.empty() && text_width(font, last + "...") > width) {
        std::size_t back = last.size() - 1;

        // Back over UTF-8 continuation bytes to the start of the last character.
        while (back > 0 && (static_cast<unsigned char>(last[back]) & 0xC0) == 0x80) {
            --back;
        }

        last.resize(back);
    }

    last += "...";
}

// Returns `lines` joined with newlines.
std::string join_lines(const std::vector<std::string>& lines) {
    std::string out;

    // The lines joined with newlines.
    for (std::size_t k = 0; k < lines.size(); ++k) {
        out += (k > 0 ? "\n" : "") + lines[k];
    }

    return out;
}

// `text` in lines no wider than `width`, broken at spaces where it can (a long file name or path
// anywhere), and at most `most` of them: the last one kept ends in "..." when more was left.
std::string fit_lines(ImFont* font, std::string_view text, float width, int most) {
    std::vector<std::string> lines;
    std::string line;
    bool cut = false;

    // One UTF-8 character at a time, so a line never ends inside one.
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t next = next_char(text, i);
        const std::string_view ch = text.substr(i, next - i);

        // A newline ends the line. A character that would overflow it breaks it; any other joins it.
        if (ch == "\n") {
            lines.push_back(std::move(line));
            line.clear();
            i = next;
        } else if (!line.empty() && text_width(font, line + std::string(ch)) > width) {
            // Back to the last space when the line has one; the rest starts the next line.
            const std::size_t space = line.rfind(' ');
            std::string rest;

            // A space after the line's first character is where it breaks.
            if (space != std::string::npos && space > 0) {
                rest = line.substr(space + 1);
                line.resize(space);
            }

            lines.push_back(std::move(line));
            line = std::move(rest);

            // A space that broke the line does not start the next one.
            if (ch == " " && line.empty()) {
                i = next;
            }
        } else {
            line += ch;
            i = next;
        }

        // Enough lines: whatever is left is cut.
        if (static_cast<int>(lines.size()) >= most) {
            cut = i < text.size() || !line.empty();
            break;
        }
    }

    // The line being built is the last one, when there is room for it.
    if (static_cast<int>(lines.size()) < most && !line.empty()) {
        lines.push_back(std::move(line));
    }

    // A cut text's last line ends in "...", shortened until it fits.
    if (cut && !lines.empty()) {
        end_with_dots(font, lines.back(), width);
    }

    return join_lines(lines);
}

// Lays out `n`'s lines in at most `most` pixels across, the room right of the icon.
Layout measure(const Notification& n, float most) {
    Layout l;
    ImFont* title = menu_fonts.strong;
    ImFont* body = menu_fonts.body;

    l.title = fit_lines(title, n.title, most, kTitleLines);
    const ImVec2 t = title->CalcTextSizeA(title->FontSize, FLT_MAX, 0.0f, l.title.c_str());

    l.title_h = t.y;
    l.width = t.x;

    // The key caps side by side, with an "or" between each two.
    for (std::size_t i = 0; i < n.keys.size(); ++i) {
        l.keys_w += key_caps(nullptr, 0.0f, 0.0f, n.keys[i], 1.0f) + (i > 0 ? dp(kOrWidth) : 0.0f);
    }

    float second_w = l.keys_w;
    float second_h = n.keys.empty() ? 0.0f : key_cap_height();

    // The text goes beside the caps, wrapped in the room they leave, but never narrower than 120 dp.
    if (!n.text.empty()) {
        const float gap = n.keys.empty() ? 0.0f : dp(8.0f);
        const float wrap = std::max(most - l.keys_w - gap, dp(120.0f));

        l.text = fit_lines(body, n.text, wrap, kTextLines);
        const ImVec2 b = body->CalcTextSizeA(body->FontSize, FLT_MAX, 0.0f, l.text.c_str());

        second_w += gap + b.x;
        second_h = std::max(second_h, b.y);
    }

    l.text_h = second_h;
    l.width = std::max(l.width, second_w);
    l.height = l.title_h + (second_h > 0.0f ? dp(4.0f) + second_h : 0.0f);

    // The hint of where a file went, on one line of its own under the rest.
    if (!n.where.empty()) {
        ImFont* small = menu_fonts.small;

        l.where = fit_lines(small, n.where, most, 1);
        const ImVec2 w = small->CalcTextSizeA(small->FontSize, FLT_MAX, 0.0f, l.where.c_str());

        l.width = std::max(l.width, w.x);
        l.height += dp(4.0f) + w.y;
    }

    return l;
}

// Where a card is drawn: its top left, its width and how much it shows (0 hidden).
struct CardPlace {
    ImVec2 a;     // the top left corner
    float width;  // across, in pixels
    float alpha;  // 0 to 1
};

// A drawn card's box: its corners, the rounding of its corners and how much it shows.
struct CardFrame {
    ImVec2 a;     // the top left corner
    ImVec2 b;     // the bottom right corner
    float round;  // the corners' radius
    float alpha;  // 0 to 1
};

// Draws `n`'s key caps from `at` (the left end, at the caps' middle height), with an "or" between
// each two, faded by `alpha`. Returns the x after the last cap.
float draw_keys(ImDrawList* list, const Notification& n, ImVec2 at, float alpha) {
    float cx = at.x;
    const float middle = at.y;

    // Each key's caps, after an "or" from the second on.
    for (std::size_t i = 0; i < n.keys.size(); ++i) {
        // An "or" between this way and the one before.
        if (i > 0) {
            ImFont* small = menu_fonts.small;
            const float ow = small->CalcTextSizeA(small->FontSize, FLT_MAX, 0.0f, "or").x;

            list->AddText(
                small,
                small->FontSize,
                ImVec2(cx + (dp(kOrWidth) - ow) * 0.5f, beside_caps(small, middle)),
                ui_colors::fade(ui().dim, alpha),
                "or"
            );
            cx += dp(kOrWidth);
        }

        cx += key_caps(list, cx, middle, n.keys[i], alpha);
    }

    return cx;
}

// Draws the time `card` has left as a line along the bottom of `frame` that shrinks, in `tone`:
// the caller's progress when it gives one, else the card's own time.
void draw_time_left(ImDrawList* list, const Slot& card, const CardFrame& frame, ImU32 tone) {
    const Notification& n = card.n;
    const ImVec2 a = frame.a;
    const ImVec2 b = frame.b;
    const float round = frame.round;
    const float alpha = frame.alpha;

    const float t = n.progress >= 0.0f
                        ? std::min(n.progress, 1.0f)
                        : static_cast<float>(std::clamp(card.left / n.seconds, 0.0, 1.0));
    const float x0 = a.x + round + dp(4.0f);
    const float x1 = b.x - round - dp(4.0f);
    const float line_y = b.y - dp(4.0f);

    list->AddLine(
        ImVec2(x0, line_y), ImVec2(x1, line_y), ui_colors::fade(ui().line, alpha), dp(1.5f)
    );
    list->AddLine(
        ImVec2(x0, line_y),
        ImVec2(x0 + (x1 - x0) * t, line_y),
        ui_colors::fade(tone, 0.7f * alpha),
        dp(1.5f)
    );
}

// Draws one card at `place`, with its icon, lines and time left, laid out as `l`.
void draw_card(ImDrawList* list, const Slot& card, const Layout& l, const CardPlace& place) {
    const ImVec2 a = place.a;
    const float width = place.width;
    const float alpha = place.alpha;
    const Notification& n = card.n;
    const float pad = dp(14.0f);
    const float circle = dp(34.0f);
    const float h = std::max(circle, l.height) + pad * 2.0f;
    const ImVec2 b(a.x + width, a.y + h);
    const float round = std::min(h * 0.5f, dp(12.0f));
    const ImU32 tone = tone_colour(n.tone);

    soft_shadow(list, a, b, round, dp(18.0f), dp(6.0f), 12, 0.035f * alpha);
    // A card: its fill, no border.
    list->AddRectFilled(a, b, ui_colors::fade(ui().panel, 0.97f * alpha), round);
    // Icon on a tint of its tone.
    const ImVec2 c(a.x + pad + circle * 0.5f, a.y + h * 0.5f);

    list->AddCircleFilled(c, circle * 0.5f, ui_colors::fade(tone, 0.16f * alpha));
    mark(list, c, circle * 0.5f, n.tone, ui_colors::fade(tone, alpha));
    // Text.
    const float x = a.x + pad + circle + dp(12.0f);
    float y = a.y + (h - l.height) * 0.5f;
    ImFont* title = menu_fonts.strong;
    ImFont* body = menu_fonts.body;

    list->AddText(
        title, title->FontSize, ImVec2(x, y), ui_colors::fade(ui().text, alpha), l.title.c_str()
    );
    y += l.title_h + dp(4.0f);
    const float middle = y + key_cap_height() * 0.5f;
    const float cx = draw_keys(list, n, ImVec2(x, middle), alpha);

    // The text, beside the caps or on its own line.
    if (!n.text.empty()) {
        const float tx = n.keys.empty() ? x : cx + dp(8.0f);
        const float ty = n.keys.empty() ? y : beside_caps(body, middle);

        list->AddText(
            body, body->FontSize, ImVec2(tx, ty), ui_colors::fade(ui().soft, alpha), l.text.c_str()
        );
    }

    // The hint of where a file went, under the second line.
    if (!l.where.empty()) {
        ImFont* small = menu_fonts.small;

        list->AddText(
            small,
            small->FontSize,
            ImVec2(x, l.text_h > 0.0f ? y + l.text_h + dp(4.0f) : y),
            ui_colors::fade(ui().dim, alpha),
            l.where.c_str()
        );
    }

    // Time left, as a line along the bottom that shrinks: the caller's, else the card's own.
    if (n.progress >= 0.0f || n.seconds > 0.0) {
        draw_time_left(list, card, CardFrame{a, b, round, alpha}, tone);
    }
}

// Returns the card with `id`, or null when none has it.
Slot* find(std::string_view id) {
    // A card with no id is never found: each such notify adds a new card.
    if (id.empty()) {
        return nullptr;
    }

    // The first card with the id.
    for (Slot& card : g_slots) {
        // This card has the id.
        if (card.n.id == id) {
            return &card;
        }
    }

    return nullptr;
}

// Runs each card's timer, then its slide in or out, `dt` seconds on; a card that has slid out is
// gone. `hidden` pauses the timers and the slides in.
void step_cards(float dt, bool hidden) {
    // Each card's timer, then its slide in or out.
    for (Slot& card : g_slots) {
        // A timed card counts down only while the cards are shown, and leaves when its time is up.
        if (!hidden && !card.going && card.n.seconds > 0.0) {
            card.left -= dt;
            card.going = card.left <= 0.0;
        }

        // A leaving card slides out; a staying one slides in while the cards are shown.
        if (card.going) {
            card.out = std::min(card.out + dt / kOut, 1.0f);
        } else if (!hidden) {
            card.in = std::min(card.in + dt / kIn, 1.0f);
        }
    }

    std::erase_if(g_slots, [](const Slot& card) { return card.going && card.out >= 1.0f; });
}

// Returns the y of the first card's top in `viewport`: below a phone's notch.
float cards_top(const ImGuiViewport* viewport) {
    // Below a phone's notch.
    float top = viewport->Pos.y + dp(14.0f);
    SDL_Rect safe{};

    // A notch or rounded corner at the top pushes the cards down.
    if (s.window != nullptr && SDL_GetWindowSafeArea(s.window, &safe)) {
        top += static_cast<float>(safe.y);
    }

    return top;
}

}  // namespace

void notify(Notification n) {
    // A card with the same id is updated rather than added.
    if (Slot* card = find(n.id)) {
        // Same id: update in place, and restart its timer if the title or time changed.
        const bool restart =
            card->going || n.title != card->n.title || n.seconds != card->n.seconds;
        card->n = std::move(n);

        // A card on its way out comes back.
        if (card->going) {
            card->going = false;
            card->in = 1.0f - card->out;  // comes back from where it was going
            card->out = 0.0f;
        }

        // A changed title or length, or a card brought back, starts its time again.
        if (restart) {
            card->left = card->n.seconds;
        }

        return;
    }

    Slot card;

    card.left = n.seconds;
    card.n = std::move(n);
    g_slots.push_back(std::move(card));
    // Too many cards: the oldest timed one leaves first.
    std::size_t staying = 0;

    // The cards not already on their way out.
    for (const Slot& c : g_slots) {
        // A leaving card no longer counts.
        staying += c.going ? 0 : 1;
    }

    // The oldest timed cards leave until at most kMost stay.
    for (Slot& c : g_slots) {
        // Few enough cards stay now.
        if (staying <= kMost) {
            break;
        }

        // A card with no time stays until it is dismissed, so it is passed over.
        if (!c.going && c.n.seconds > 0.0) {
            c.going = true;
            --staying;
        }
    }
}

void dismiss(std::string_view id) {
    // An unknown id dismisses nothing.
    if (Slot* card = find(id)) {
        card->going = true;
    }
}

bool press_notification(ImVec2 at) {
    // The first card under the press takes it.
    for (Slot& card : g_slots) {
        // A card leaving, faded under half, or not under the press does not take it.
        if (card.going || card.alpha < 0.5f || at.x < card.a.x || at.x > card.b.x || at.y < card.a.y
            || at.y > card.b.y) {
            continue;
        }

        // A press only puts a timed card away: a saved file is found in the menu's Storage tab.
        if (card.n.seconds > 0.0) {
            card.going = true;
        }

        return true;
    }

    return false;
}

void notify_menu_hint() {
    // The desktop's menu key or Android's Back, and the controller's menu button.
    std::vector<std::string> keys;

    keys.push_back(drawer_possible() ? std::string("Back") : menu_key_label());

    // The controller's menu button, when one is set.
    if (menu_bar_chord() || menu_bar_button() != SDL_GAMEPAD_BUTTON_INVALID) {
        keys.push_back(menu_bar_button_label());
    }

    notify({
        .id = "menu.hint",
        .title = "Open the menu any time",
        .keys = std::move(keys),
        .tone = Tone::Info,
        .seconds = 7.0,
    });
}

bool notifications_pending() {
    return !g_slots.empty();
}

void draw_notifications() {
    const float dt = ImGui::GetIO().DeltaTime;
    // The menu and the touch pad editor hide the cards and pause their timers.
    const bool hidden = s.menu_open || s.menu_at > 0.0f || s.touch_editing;

    g_stack_shown = slide(g_stack_shown, !hidden);

    step_cards(dt, hidden);

    // No card was drawn yet this frame: none takes a press until it is.
    for (Slot& card : g_slots) {
        card.alpha = 0.0f;
    }

    // Nothing to draw: no cards, or all hidden.
    if (g_slots.empty() || g_stack_shown <= 0.0f) {
        return;
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float top = cards_top(viewport);

    const float most = std::min(viewport->Size.x - dp(32.0f), dp(560.0f));
    ImDrawList* list = ImGui::GetForegroundDrawList();
    const float glide = 1.0f - std::exp(-dt * 14.0f);
    float y = top;

    // Each card in order, top to bottom.
    for (Slot& card : g_slots) {
        const Layout l = measure(card.n, most - dp(14.0f) * 2.0f - dp(46.0f));
        const float h = std::max(dp(34.0f), l.height) + dp(14.0f) * 2.0f;

        const float width =
            std::clamp(l.width + dp(14.0f) * 2.0f + dp(46.0f) + dp(8.0f), dp(260.0f), most);
        const float come = ease_out(card.in);
        const float go = ease_out(card.out);

        card.y = card.placed ? card.y + (y - card.y) * glide : y;
        card.placed = true;
        // Slides down and grows a little on the way in; slides up on the way out.
        const float drop = -dp(28.0f) * (1.0f - come) - dp(18.0f) * go;
        const float scale = 0.94f + 0.06f * come;
        const float alpha = come * (1.0f - go) * ease_out(g_stack_shown);
        const float w = width * scale;
        const ImVec2 a(viewport->Pos.x + (viewport->Size.x - w) * 0.5f, card.y + drop);

        // A card faded out entirely is not drawn, though its place is kept.
        if (alpha > 0.0f) {
            draw_card(list, card, l, CardPlace{a, w, alpha});
        }

        card.a = a;
        card.b = ImVec2(a.x + w, a.y + h);
        card.alpha = alpha;
        // The next card goes below; a leaving card gives up its space as it fades.
        y += (h + dp(10.0f)) * (1.0f - go);
    }
}

}  // namespace openrac::frontend::debug_overlay
