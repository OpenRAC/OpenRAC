// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's drawer (debug/overlay.h): the menu on a touch screen, a panel that slides out
// from the left with the menu's entries (menu_catalog.h) on cards, drawn by debug/menu_ui.h as the
// desktop's menu draws them, with rows as high as a thumb; and the panel shown while the
// on-screen pad's layout is edited.

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <format>
#include <imgui.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>

#include "debug/menu_ui.h"
#include "debug/tab_strip.h"
#include "platform/touch_pad.h"
#include "renderer/gl/gl.h"
#include "settings.h"

namespace openrac::frontend::debug_overlay {

namespace {

// The drawer's ground, as the desktop help pane's (user): the panel under the deep ink at 55 %.
void drawer_ground(ImDrawList* list, ImVec2 a, ImVec2 b, ImDrawFlags corners) {
    list->AddRectFilled(a, b, ui().panel, dp(12.0f), corners);
    list->AddRectFilled(a, b, ui_colors::fade(ui().ink_deep, 0.55f), dp(12.0f), corners);
}

// Where the drawer's faint stripes end: 300 dp across at most, and down to the header's foot, so
// they fade out above the line under it (user).
ImVec2 stripes_end(ImVec2 top, float width, float header) {
    return ImVec2(top.x + std::min(width - 1.0f, dp(300.0f)), top.y + header);
}

// Returns the name of the graphics API the picture is drawn with.
const char* api_name() {
    // Vulkan first; the GL renderer runs on OpenGL ES or on OpenGL.
    if (gl::is_vulkan()) {
        return "Vulkan";
    }

    return gl::is_es() ? "OpenGL ES" : "OpenGL";
}

// What the picture is drawn with: the launcher's renderer choice takes effect only when the game
// starts, and here the player sees which one this run has.
const std::string& graphics_line() {
    static const std::string graphics = [] {
        const auto* name =
            reinterpret_cast<const char*>(openrac::gl::glGetString(openrac::gl::GL_RENDERER));
        const char* api = api_name();
        std::string gpu = name != nullptr ? name : "unknown GPU";

        // On Vulkan the renderer's GL names the GPU "<name> (Vulkan)": the API is said already.
        if (constexpr std::string_view kVulkan = " (Vulkan)"; gpu.ends_with(kVulkan)) {
            gpu.resize(gpu.size() - kVulkan.size());
        }

        return std::format("{} · {}", api, gpu);
    }();

    return graphics;
}

// Style shared by the drawer's windows while this object lives: no ImGui background, border or
// focus frame (the drawer draws its own), no item spacing, a thin scrollbar.
class PanelStyle {
public:
    // Pushes the style, with `padding` inside the window.
    explicit PanelStyle(ImVec2 padding) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(12.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, dp(4.0f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(
            ImGuiCol_ScrollbarGrab, ImGui::ColorConvertU32ToFloat4(ui().line_strong)
        );
        ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
    }

    // Pops the five colours and five variables the constructor pushed.
    ~PanelStyle() {
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(5);
    }

    PanelStyle(const PanelStyle&) = delete;
    PanelStyle& operator=(const PanelStyle&) = delete;
};

// Draws the controller panel's header: its title, and a close button that shuts the panel (B also
// closes it). `a` and `b` are the panel's corners, `header` the header's height.
void controller_header(ImDrawList* list, ImVec2 a, ImVec2 b, float header, float ease) {
    // Header: title and a close button (B also closes it).
    ImFont* head = menu_fonts.head;

    list->AddText(
        head,
        head->FontSize,
        ImVec2(a.x + dp(22.0f), a.y + (header - head->FontSize) * 0.5f),
        ui_colors::fade(ui().gold, ease),
        "Controller settings"
    );
    const float close = dp(40.0f);

    ImGui::SetCursorScreenPos(ImVec2(b.x - close - dp(10.0f), a.y + (header - close) * 0.5f));

    // The cross shuts the panel and the drawer gets the gamepad's focus back.
    if (ImGui::InvisibleButton("close", ImVec2(close, close))) {
        s.drawer_controller = false;
        s.menu_focus = true;  // the gamepad's focus goes back to the drawer
    }

    const ImVec2 c(b.x - close * 0.5f - dp(10.0f), a.y + header * 0.5f);
    const float held = tween(item_part("held"), ImGui::IsItemActive() ? 1.0f : 0.0f, kFast);

    list->AddCircleFilled(c, close * 0.5f, ui_colors::mix(ui().panel_hi, pressed_fill(), held));
    const float k = dp(6.0f);

    list->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), ui().soft, dp(1.6f));
    list->AddLine(ImVec2(c.x + k, c.y - k), ImVec2(c.x - k, c.y + k), ui().soft, dp(1.6f));
    list->AddLine(
        ImVec2(a.x + dp(1.0f), a.y + header), ImVec2(b.x - dp(1.0f), a.y + header), ui().line
    );
}

// Draws the controller panel's rows under its header: `a` and `size` are the panel's corner and
// size, `out` whether the panel is coming out.
void controller_rows(ImVec2 a, ImVec2 size, float header, bool out) {
    const ImVec2 b(a.x + size.x, a.y + size.y);
    // Rows in a column of readable width at the panel's right, near the thumb, scrolling
    // under the header. A little padding keeps the cards' outlines inside the child's clip,
    // and no scrollbar takes their right edge (a finger drags the rows).
    const float column = std::min(size.x - dp(28.0f), dp(720.0f));

    ImGui::SetCursorScreenPos(ImVec2(b.x - dp(14.0f) - column, a.y + header + dp(1.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(2.0f), dp(6.0f)));

    // ImGui skips a child window it has clipped away.
    if (ImGui::BeginChild(
            "rows",
            ImVec2(column, size.y - header - dp(2.0f)),
            ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened,
            ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar
        )) {
        drag_scroll(s.drawer_controller_scroll);

        // The panel was opened this frame.
        if (s.drawer_controller_focus && out) {
            s.menu_focus_first = true;  // a gamepad starts at its first row
        }

        draw_tab(menu::Tab::Controls, menu::kTouch, controller_section);
        ImGui::Dummy(ImVec2(0.0f, dp(16.0f)));
    }

    ImGui::EndChild();
    ImGui::PopStyleVar();
}

// Controller settings in a panel right of the drawer, filling the rest of the screen: the list is
// too long for the drawer itself. `left` is the drawer's right edge, `right_inset` the notch's.
void controller_panel(float left, float right_inset) {
    const bool out = s.drawer_controller && s.menu_open;

    s.drawer_controller_at = slide(s.drawer_controller_at, out);

    // Fully slid back in: nothing to draw until it comes out again.
    if (s.drawer_controller_at <= 0.0f) {
        return;
    }

    const float ease = ease_out(s.drawer_controller_at);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float gap = dp(12.0f);
    // Slides in from the left and fades in.
    const float x = left + gap + dp(40.0f) * (1.0f - ease);
    const float width = viewport->Pos.x + viewport->Size.x - right_inset - gap - (left + gap);
    const ImVec2 a(x, viewport->Pos.y + gap);
    const ImVec2 size(width, viewport->Size.y - gap * 2.0f);

    ImGui::SetNextWindowPos(a);
    ImGui::SetNextWindowSize(size);

    // The panel takes the gamepad's focus on the frame it is opened.
    if (s.drawer_controller_focus && out) {
        ImGui::SetNextWindowFocus();
    }

    const float header = dp(56.0f);
    const PanelStyle style(ImVec2(0.0f, 0.0f));

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ease);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                                   | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings
                                   | ImGuiWindowFlags_NoScrollbar
                                   | ImGuiWindowFlags_NoScrollWithMouse;

    // ImGui skips a window it has collapsed or clipped away.
    if (ImGui::Begin("OpenRAC controller settings", nullptr, flags)) {
        ImDrawList* list = ImGui::GetWindowDrawList();
        const ImVec2 b(a.x + size.x, a.y + size.y);

        // The drawer's ground: its coal, lit along the top in the game's colour.
        panel_fill(
            list,
            a,
            b,
            ui_colors::fade(ui().panel, ease),
            ui_colors::fade(ui().panel, ease),
            ui_colors::fade(panel_glow(), ease),
            dp(160.0f),
            dp(12.0f)
        );
        controller_header(list, a, b, header, ease);
        controller_rows(a, size, header, out);
    }

    s.drawer_controller_focus = false;
    ImGui::End();
    ImGui::PopStyleVar();
}

}  // namespace

const std::string& menu_graphics_line() {
    return graphics_line();
}

namespace {

// The pad's buttons as the launcher draws them: a round one, or a rounded pill for a long name
// (LB, Cross); A filled in the accent. The name is centred by its letters, not its line box.
// `at` is the glyph's left end at its middle height. Returns the glyph's width; with no `list` it
// only measures.
float pad_glyph(ImDrawList* list, ImVec2 at, const std::string& name, bool primary, float alpha) {
    const float x = at.x;
    const float middle = at.y;
    ImFont* font = menu_fonts.strong;
    const float size = std::round(menu_fonts.body->FontSize * 0.8f);
    const float h = std::round(dp(22.0f));
    const float text = font->CalcTextSizeA(size, FLT_MAX, 0.0f, name.c_str()).x;
    const float w = name.size() > 1 ? std::round(std::max(h, text + dp(12.0f))) : h;

    // With no list, the glyph is only measured.
    if (list == nullptr) {
        return w;
    }

    const ImVec2 a(std::round(x), std::round(middle - h * 0.5f));
    const ImVec2 b(a.x + w, a.y + h);

    list->AddRectFilled(
        a,
        b,
        ui_colors::fade(primary ? ui().amber : ui().control_card, alpha),
        name.size() > 1 ? dp(6.0f) : h * 0.5f
    );
    const ImVec2 text_at =
        centred_text(font, size, name, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f));
    list->AddText(
        font,
        size,
        text_at,
        ui_colors::fade(primary ? ui().bar_ink : ui().text, alpha),
        name.c_str()
    );

    return w;
}

// One hint at the screen's foot: the pad's buttons it names and what they do.
struct PadHint {
    std::vector<std::string> keys;  // the buttons' names, as the pad calls them
    const char* does;               // what the buttons do
};

// Returns the width of the row of `hints` in `body`: each hint's glyphs, `gap` before its words,
// and `between` from one hint to the next.
float hints_width(const std::vector<PadHint>& hints, ImFont* body, float gap, float between) {
    // Measured first (drawn nowhere), then drawn from the left so the last ends at the edge.
    float total = 0.0f;

    // Each hint is its buttons' glyphs, then the words.
    for (const PadHint& hint : hints) {
        // One glyph per button the hint names.
        for (const std::string& key : hint.keys) {
            total += pad_glyph(nullptr, ImVec2(0.0f, 0.0f), key, false, 0.0f) + dp(4.0f);
        }

        total += gap - dp(4.0f) + body->CalcTextSizeA(body->FontSize, FLT_MAX, 0.0f, hint.does).x
                 + between;
    }

    total -= between;

    return total;
}

// What the pad's buttons do, at the screen's foot on the right as in the launcher: shown while
// the pad was the last thing used.
void pad_hints(const ImGuiViewport* viewport, const SDL_Rect& safe, float ease) {
    const float shown =
        ease * tween(ImGui::GetID("pad hints"), s.menu_motion.pad ? 1.0f : 0.0f, kFast);

    // Faded out: the pad was not the last thing used.
    if (shown <= 0.0f) {
        return;
    }

    const SDL_GamepadType type = pad_type();
    const std::string south = pad_name(type, SDL_GAMEPAD_BUTTON_SOUTH);

    const std::vector<PadHint> list = {
        {{pad_name(type, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER),
          pad_name(type, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)},
         "Sections"},
        {{south}, "Select"},
        {{pad_name(type, SDL_GAMEPAD_BUTTON_EAST)}, "Back to the game"},
    };
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    ImFont* body = menu_fonts.body;
    const float gap = dp(6.0f);
    const float between = dp(16.0f);
    const float total = hints_width(list, body, gap, between);
    float right = viewport->Pos.x + viewport->Size.x;

    // A notch or rounded corner may keep the right edge; no safe area (w of 0) keeps none.
    if (safe.w > 0) {
        right = std::min(right, viewport->Pos.x + static_cast<float>(safe.x + safe.w));
    }

    const float edge = dp(18.0f);
    float x = right - edge - total;
    const float middle = viewport->Pos.y + viewport->Size.y - edge - dp(11.0f);

    // The same walk as the measure above, now drawing; the accent marks the South button.
    for (const PadHint& hint : list) {
        // One glyph per button, each followed by a 4 dp gap.
        for (const std::string& key : hint.keys) {
            x += pad_glyph(draw, ImVec2(x, middle), key, key == south, shown) + dp(4.0f);
        }

        x += gap - dp(4.0f);
        draw->AddText(
            body,
            body->FontSize,
            ImVec2(std::round(x), beside_caps(body, middle)),
            ui_colors::fade(ui().text, shown),
            hint.does
        );
        x += body->CalcTextSizeA(body->FontSize, FLT_MAX, 0.0f, hint.does).x + between;
    }
}

// The sections' row: the menu's tabs, then the developer tools' sections. The row scrolls sideways
// when they do not all fit.
// The menu's tabs are its first five.
constexpr int kMainJumps = 5;
constexpr const char* kMainJumpLabels[kMainJumps] =
    {"Graphics", "Enhanced", "Game", "Controls", "Storage"};
// The room a section's label has around it in the sections' row: at least this, and the drawer
// widens for the menu's tabs where the screen allows.
constexpr float kJumpPad = 14.0f;
constexpr float kJumpPadWanted = 22.0f;
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the overlay's free functions
// carry no state pointer; only the window thread, which draws the drawer, touches these (11.4).
// Every section's label, the main ones first; filled each frame the drawer is out.
std::vector<std::string_view> g_jumps;
// The drawer's sections for its jumps: where each starts, and where a jump is gliding to.
std::vector<float> g_jump_marks;
float g_jump_to = -1.0f;
// How far the sections' row is scrolled, where it glides to (negative: nowhere), whether a finger
// drags it, and the section it last brought into view.
float g_strip_scroll = 0.0f;
float g_strip_want = -1.0f;
bool g_strip_drag = false;
int g_strip_shown = -1;
// The section a jump goes to, and how long after it lands the view stays on its heading: the
// rows above can still change height then (a fold opening, rows laid out for the first time), and
// a target taken once at the tap then landed a little above the heading.
int g_jump_section = -1;
float g_jump_hold = 0.0f;
// The section LB or RB jumped to: the pad's focus goes to its first row as it is drawn.
int g_jump_focus = -1;
// The section a jump landed on and the scroll it left: that section stays lit while the rows stay
// there. The last sections are short, so the rows cannot scroll their headings to the top and
// the section under the top would light an earlier one (and LB or RB would step from it).
int g_jump_landed = -1;
float g_jump_landed_at = 0.0f;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Where the drawer is drawn this frame, as its steps share it.
struct DrawerFrame {
    const ImGuiViewport* viewport = nullptr;  // the screen; ImGui owns it
    float x = 0.0f;                           // the drawer's left edge, sliding in and out
    float width = 0.0f;                       // the drawer's width, the notch's inset included
    float inset = 0.0f;                       // the room a notch keeps on the left
    float head = 0.0f;                        // the logo's row's height
    float header = 0.0f;                      // the logo's row and the sections' row together
    float right = 0.0f;                       // where the rows end, left of the scrollbar
};

// The sections' row as it is laid out this frame.
struct StripRow {
    float left = 0.0f;         // the row's left edge on the screen
    float right = 0.0f;        // the row's right edge on the screen
    float y0 = 0.0f;           // the row's top
    float y1 = 0.0f;           // the row's bottom
    float most_scroll = 0.0f;  // how far the row can scroll; 0 when it fits
    float tap_top = 0.0f;      // the top of a cell's tap area: the foot of the logo's row
    float tap_bottom = 0.0f;   // the bottom of a cell's tap area: the header's foot
};

// Returns the drawer's width for the main sections' labels to sit with room around them.
float wanted_drawer_width() {
    // 360 dp, or wider when the sections' labels need it to sit with room around them (a large menu
    // size); at most 60 % of the screen, so the game stays in sight, but on a narrow screen up to
    // 340 dp or 88 % of it, so the rows and sections are not squeezed.
    float labels = 0.0f;

    // The widest the drawer wants is set by the main sections' labels.
    for (const char* label : kMainJumpLabels) {
        labels += menu_fonts.bar->CalcTextSizeA(menu_fonts.bar->FontSize, FLT_MAX, 0.0f, label).x;
    }

    return std::max(dp(360.0f), labels + kMainJumps * dp(kJumpPadWanted) + dp(36.0f));
}

// Fills the sections' row: the main sections, then `developer_sections`.
void collect_jumps(const std::vector<std::string_view>& developer_sections) {
    g_jumps.assign(std::begin(kMainJumpLabels), std::end(kMainJumpLabels));
    if (tab_shown(menu::Tab::Multiplayer, menu::kTouch)) {
        g_jumps.emplace_back("Multiplayer");
    }
    g_jumps.insert(g_jumps.end(), developer_sections.begin(), developer_sections.end());
    const int jump_count = static_cast<int>(g_jumps.size());

    g_jump_marks.resize(g_jumps.size(), 0.0f);

    // The developer sections may have shrunk since the jump began: a jump past the end is dropped.
    if (g_jump_section >= jump_count) {
        g_jump_section = -1;
    }
}

// Shuts the drawer, or the controller panel first, on a tap right of the drawer (whose right
// edge is at `right`) or on B.
void close_on_tap_or_b(const ImGuiIO& io, float right) {
    // A tap right of the drawer or B closes it. With the controller panel open, B closes the panel
    // first and taps go to the panel.
    if (s.menu_open && ImGui::IsMouseReleased(0) && !s.menu_scroll.dragged
        && io.MouseClickedPos[0].x > right && !s.drawer_controller) {
        set_menu(false);
    }

    // B, the gamepad's east face button, closes the panel or the drawer.
    if (s.menu_open && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
        // The controller panel is open: B closes it and hands the focus back.
        if (s.drawer_controller) {
            s.drawer_controller = false;
            s.menu_focus = true;
        } else {
            set_menu(false);
        }
    }
}

// Moves the rows on toward the section a jump goes to, under a header `header` high.
void step_jump(const ImGuiIO& io, float header) {
    // A jump is under way to a section.
    if (g_jump_section >= 0 && g_jump_marks[g_jump_section] <= 0.0f) {
        // A section not laid out yet (the drawer's first frame): its heading is known from
        // the next.
        if (ImGui::IsMouseDown(0)) {
            g_jump_section = -1;
        }
    } else if (g_jump_section >= 0) {
        // A jump glides there in a few frames, to where the section's heading is now (the
        // last frame's layout), and stays on it a moment after; a finger on the rows stops it.
        const int i = g_jump_section;

        g_jump_to =
            i == 0 ? 0.0f : std::min(g_jump_marks[i] - header - dp(4.0f), ImGui::GetScrollMaxY());
        const float now = ImGui::GetScrollY();
        // Each frame covers 14 times its seconds of the distance left, at most all of it.
        const float next = now + (g_jump_to - now) * std::min(1.0f, io.DeltaTime * 14.0f);
        const bool there = std::abs(g_jump_to - next) < 1.0f;

        ImGui::SetScrollY(there ? g_jump_to : next);

        // The rows reached the heading: the hold counts down.
        if (there) {
            g_jump_hold -= io.DeltaTime;
        }

        // Landed and held: the section stays lit from where the rows now rest.
        if (there && g_jump_hold <= 0.0f) {
            g_jump_landed = i;
            g_jump_landed_at = g_jump_to;
        }

        // A jump ends once it has landed and held, or a finger takes the rows.
        if ((there && g_jump_hold <= 0.0f) || ImGui::IsMouseDown(0)) {
            g_jump_section = -1;
            g_jump_to = -1.0f;
        }
    }
}

// Draws the header's ground, its faint stripes, the hairline under it and the logo, between
// `top` and `bottom`.
void draw_header_ground(ImDrawList* front, ImVec2 top, ImVec2 bottom, const DrawerFrame& frame) {
    // The same ground as the panel under it, so the header does not cut it off.
    drawer_ground(front, top, bottom, ImDrawFlags_RoundCornersTopRight);
    // The desktop help pane's faint stripes, in the drawer's top left, gone by its foot.
    faint_stripes(front, top, stripes_end(top, frame.width, frame.header), ui().amber, 0.05f);
    // A hairline under it once rows have scrolled beneath, fading in as they do.
    const float under = std::min(ImGui::GetScrollY() / dp(24.0f), 1.0f);

    // No hairline before anything has scrolled under the header.
    if (under > 0.0f) {
        front->AddLine(ImVec2(top.x, bottom.y), bottom, ui_colors::fade(ui().line, under));
    }

    draw_logo(
        front,
        ImVec2(top.x + frame.inset + dp(18.0f), top.y + frame.head * 0.5f),
        ui().amber,
        ui().text
    );
}

// Draws the "Paused" badge at the header's right, fading out as Resume (`resume`, 0 to 1) takes
// its place.
void draw_paused_badge(ImDrawList* front, ImVec2 top, const DrawerFrame& frame, float resume) {
    const ImGuiIO& io = ImGui::GetIO();
    const float right = frame.right;
    const char* state = s.keep_paused ? "Paused" : "Paused while open";

    // Where the logo ends: a long badge that would reach it says only "Paused".
    const float logo_end =
        top.x + frame.inset + dp(18.0f)
        + (s.logo_rect >= 0 ? io.Fonts->GetCustomRectByIndex(s.logo_rect)->Width : dp(120.0f));

    // The long text would run into the logo.
    if (right - ImGui::CalcTextSize(state).x - dp(20.0f) < logo_end + dp(12.0f)) {
        state = "Paused";
    }

    const ImVec2 state_size = ImGui::CalcTextSize(state);
    // As tall as the sections' bar under it, its right edge on the bar's.
    const ImVec2 pill_b(right, top.y + frame.head * 0.5f + dp(15.0f));
    const ImVec2 pill_a(pill_b.x - state_size.x - dp(20.0f), pill_b.y - dp(30.0f));
    // A badge on the launcher's control fill (as the sections under it), soft text.
    // Gone before Resume shows, so the two never read over each other.
    const float shown_badge = std::clamp(1.0f - resume * 2.0f, 0.0f, 1.0f);

    front->AddRectFilled(pill_a, pill_b, ui_colors::fade(ui().control_card, shown_badge), dp(6.0f));
    front->AddText(
        ImVec2(pill_a.x + dp(10.0f), std::round((pill_a.y + pill_b.y - state_size.y) * 0.5f)),
        ui_colors::fade(ui().soft, shown_badge),
        state
    );
}

// Draws Resume at the header's right, faded in by `resume` (0 to 1), and resumes the game on a tap
// on it. `top` and `bottom` are the header's corners.
void draw_resume(
    ImDrawList* front, ImVec2 top, ImVec2 bottom, const DrawerFrame& frame, float resume
) {
    const ImGuiIO& io = ImGui::GetIO();
    ImFont* font = menu_fonts.bar;
    const char* label = "Resume";
    const ImVec2 size = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, label);
    // The badge's place and height, the sections' bar's under it.
    const ImVec2 pill_b(frame.right, top.y + frame.head * 0.5f + dp(15.0f));
    const ImVec2 pill_a(pill_b.x - size.x - dp(32.0f), pill_b.y - dp(30.0f));
    const float shown_resume = std::clamp(resume * 2.0f - 1.0f, 0.0f, 1.0f);

    front->AddRectFilled(pill_a, pill_b, ui_colors::fade(ui().amber, shown_resume), dp(6.0f));
    front->AddText(
        font,
        font->FontSize,
        ImVec2(pill_a.x + dp(16.0f), std::round((pill_a.y + pill_b.y - size.y) * 0.5f)),
        ui_colors::fade(ui().bar_ink, shown_resume),
        label
    );
    // A tap on it (not the end of a drag) resumes; the pill is 30 dp tall, its tap
    // area the header's full height.
    const ImVec2 at = io.MouseClickedPos[0];

    // Only once Resume is fully shown, for a tap on the open drawer that did not drag.
    if (resume >= 1.0f && s.menu_open && ImGui::IsMouseReleased(0) && !s.menu_scroll.dragged
        && at.x >= pill_a.x - dp(6.0f) && at.x <= bottom.x && at.y >= top.y
        && at.y <= top.y + frame.head) {
        menu_sound(MenuSound::Confirm);
        set_menu(false);
    }
}

// Returns the section in view: the last whose heading has passed under the header (`header`
// high), the one a jump left the rows on, or the one a jump goes to.
int section_in_view(float header) {
    const int jump_count = static_cast<int>(g_jumps.size());
    // The sections, as a segmented control: the one in view in the accent; a tap scrolls
    // to its heading. Where each starts is from the last frame's layout (marks).
    const float scroll = ImGui::GetScrollY();
    int in_view = 0;

    // The last section whose heading has passed under the header is the one in view.
    for (int i = 0; i < jump_count; ++i) {
        // A section laid out (mark above 0) and scrolled to within 8 dp of the header.
        if (g_jump_marks[i] > 0.0f && scroll >= g_jump_marks[i] - header - dp(8.0f)) {
            in_view = i;
        }
    }

    // The rows still where a jump left them: its section stays lit.
    if (g_jump_landed >= 0 && g_jump_landed < jump_count
        && std::abs(scroll - g_jump_landed_at) < 1.0f) {
        in_view = g_jump_landed;
    } else {
        g_jump_landed = -1;  // the rows moved on: the section under the top is lit
    }

    // A section tapped is lit at once, while the list still glides to it.
    if (g_jump_section >= 0) {
        in_view = g_jump_section;
    }

    return in_view;
}

// Lays out the sections' cells in `room` across, in `font`.
TabStrip lay_out_jumps(ImFont* font, float room) {
    const int jump_count = static_cast<int>(g_jumps.size());
    // Equal cells when the labels fit so; else each as wide as its label with the room
    // shared out. When even that does not fit, the row keeps whole labels and scrolls
    // sideways, its edges fading where more cells lie past them.
    std::vector<float> sizes(g_jumps.size());
    float natural = 0.0f;

    // Each label's width, and the room the labels want with their padding.
    for (int i = 0; i < jump_count; ++i) {
        const std::string_view label = g_jumps[i];

        sizes[i] = font->CalcTextSizeA(
                           font->FontSize, FLT_MAX, 0.0f, label.data(), label.data() + label.size()
        )
                       .x;
        natural += sizes[i] + dp(kJumpPad);
    }

    TabStrip strip;

    // The labels fit: the tab strip lays out the cells. Else each is as wide as its label.
    if (natural <= room) {
        strip = lay_out_tabs(sizes, room, 0.0f, dp(kJumpPad), FLT_MAX, true);
    } else {
        strip.x.resize(sizes.size());
        strip.w.resize(sizes.size());
        float at = 0.0f;

        // Each cell starts where the one before ends.
        for (int i = 0; i < jump_count; ++i) {
            strip.x[i] = at;
            strip.w[i] = sizes[i] + dp(kJumpPad) * 2.0f;
            at += strip.w[i];
        }

        strip.total = at;
    }

    return strip;
}

// Scrolls the sections' row: a finger held on it (`strip_press`) drags it sideways, and a new
// section in view (`in_view`) makes it glide until that cell sits in the middle of `room`.
void scroll_strip(const TabStrip& strip, const StripRow& row, int in_view, bool strip_press) {
    const ImGuiIO& io = ImGui::GetIO();
    const float most_scroll = row.most_scroll;
    const float room = row.right - row.left;

    // A new press starts no drag yet.
    if (ImGui::IsMouseClicked(0)) {
        g_strip_drag = false;
    }

    // A finger held on the row drags it sideways, when the row is wider than its room.
    if (s.menu_open && most_scroll > 0.0f && strip_press && ImGui::IsMouseDown(0)) {
        // A finger that moved 8 dp sideways starts the drag.
        if (!g_strip_drag && std::abs(ImGui::GetMouseDragDelta(0).x) > dp(8.0f)) {
            g_strip_drag = true;
        }

        // While dragging, the row follows the finger and stops gliding.
        if (g_strip_drag) {
            g_strip_scroll -= io.MouseDelta.x;
            g_strip_want = -1.0f;
        }
    }

    // The section in view changed (a tap, LB or RB, the rows scrolled): the row glides
    // until its cell sits in the middle, so the lit one is never past an edge.
    // The section in view changed since the last frame.
    if (in_view != g_strip_shown) {
        g_strip_shown = in_view;
        g_strip_want = centred_scroll(strip, static_cast<std::size_t>(in_view), room);
    }

    // The row glides toward its wanted scroll, unless a finger drags it.
    if (g_strip_want >= 0.0f && !g_strip_drag) {
        const float want = std::clamp(g_strip_want, 0.0f, most_scroll);

        g_strip_scroll += (want - g_strip_scroll) * std::min(1.0f, io.DeltaTime * 14.0f);

        // Within half a pixel the glide ends.
        if (std::abs(want - g_strip_scroll) < 0.5f) {
            g_strip_scroll = want;
            g_strip_want = -1.0f;
        }
    }

    g_strip_scroll = std::clamp(g_strip_scroll, 0.0f, most_scroll);
}

// Draws section `i`'s label centred on `centre` at `text_scale` of the font's size, in the
// accent's ink by `on` (0 to 1).
void draw_cell_label(ImDrawList* front, int i, ImVec2 centre, float on, float text_scale) {
    ImFont* font = menu_fonts.bar;
    const std::string_view label = g_jumps[i];
    const std::string text_label(label);
    const float text = font->FontSize * text_scale;

    front->AddText(
        font,
        text,
        centred_text(font, text, text_label.c_str(), centre),
        ui_colors::mix(ui().soft, ui().bar_ink, on),
        text_label.c_str()
    );
}

// Draws one cell per section where the row is scrolled to, the one `in_view` lit, and starts a
// jump on a tap on a cell.
void draw_cells(ImDrawList* front, const TabStrip& strip, const StripRow& row, int in_view) {
    const ImGuiIO& io = ImGui::GetIO();
    const int jump_count = static_cast<int>(g_jumps.size());
    const ImVec2 at = io.MouseClickedPos[0];

    // One cell per section, drawn where the row is scrolled to.
    for (int i = 0; i < jump_count; ++i) {
        const float cell_left = strip.x[i] - g_strip_scroll;
        const float cell_right = cell_left + strip.w[i];
        const ImVec2 ca(row.left + cell_left, row.y0);
        const ImVec2 cb(row.left + cell_right, row.y1);

        ImGui::PushID(i);
        const float on = tween(ImGui::GetID("jump"), i == in_view ? 1.0f : 0.0f, kFast);

        ImGui::PopID();

        // A cell scrolled wholly out of the row is not drawn.
        if (cb.x < row.left || ca.x > row.right) {
            continue;
        }

        // A cell lit or fading has the accent behind it.
        if (on > 0.0f) {
            // The whole cell, as tall as Resume above it.
            front->AddRectFilled(ca, cb, ui_colors::fade(ui().amber, on), dp(6.0f));
        }

        draw_cell_label(
            front, i, ImVec2((ca.x + cb.x) * 0.5f, (ca.y + cb.y) * 0.5f), on, strip.text_scale
        );

        // The tap area: the cell (within the row), the header's full height under Resume.
        if (s.menu_open && ImGui::IsMouseReleased(0) && !s.menu_scroll.dragged && !g_strip_drag
            && at.x >= std::max(ca.x, row.left) && at.x < std::min(cb.x, row.right)
            && at.y >= row.tap_top && at.y <= row.tap_bottom && g_jump_marks[i] > 0.0f) {
            menu_sound(MenuSound::Page);
            g_jump_section = i;
            g_jump_hold = 0.3f;  // seconds the view stays on the heading
            s.menu_scroll.velocity = 0.0f;
        }
    }
}

// Fades the row's ends out where more sections lie past them, so it reads as one that scrolls: the
// vertices `front` gained from `first_vertex` on, by their distance from a scrolled edge.
void fade_strip_ends(ImDrawList* front, int first_vertex, const StripRow& row) {
    const float left = row.left;
    const float right = row.right;
    const float most_scroll = row.most_scroll;
    // How far in from a scrolled edge the row fades: 36 dp, or a fifth of a narrow row.
    const float fade = std::min(dp(36.0f), (right - left) * 0.2f);

    // Each vertex of the row fades by its distance from a scrolled edge.
    for (int v = first_vertex; v < front->VtxBuffer.Size; ++v) {
        ImDrawVert& vertex = front->VtxBuffer[v];
        float k = 1.0f;

        // Cells lie past the left edge: the left end fades.
        if (g_strip_scroll > 0.5f) {
            k = std::min(k, (vertex.pos.x - left) / fade);
        }

        // Cells lie past the right edge: the right end fades.
        if (g_strip_scroll < most_scroll - 0.5f) {
            k = std::min(k, (right - vertex.pos.x) / fade);
        }

        k = std::clamp(k, 0.0f, 1.0f);
        // NOLINTBEGIN(bugprone-incorrect-roundings): never negative, so +0.5 and a cut round it
        const auto alpha = static_cast<ImU32>(
            static_cast<float>((vertex.col >> IM_COL32_A_SHIFT) & 0xFF) * k + 0.5f
        );
        // NOLINTEND(bugprone-incorrect-roundings)
        vertex.col = (vertex.col & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
    }
}

// Steps from section `in_view` to the one before or after on LB or RB.
void step_sections(int in_view) {
    const int jump_count = static_cast<int>(g_jumps.size());
    // LB and RB step through the sections as a tap would, held for one after another,
    // and the pad's focus goes along.
    const int step = tab_step();

    // LB or RB asked for a step, on the open drawer with no controller panel.
    if (s.menu_open && !s.drawer_controller && step != 0) {
        const int to = std::clamp(in_view + step, 0, jump_count - 1);

        // A step past either end, or to a section not laid out yet, does nothing.
        if (to != in_view && g_jump_marks[to] > 0.0f) {
            menu_sound(MenuSound::Page);
            g_jump_section = to;
            g_jump_hold = 0.3f;  // seconds the view stays on the heading
            g_jump_focus = to;
            s.menu_scroll.velocity = 0.0f;
        }
    }
}

// Draws the sections' row under the logo's row: the cells, the one in view lit, scrolled and
// faded at its ends when they do not all fit. `top` is the header's top left.
void draw_sections_row(ImDrawList* front, ImVec2 top, const DrawerFrame& frame) {
    const ImGuiIO& io = ImGui::GetIO();
    const int in_view = section_in_view(frame.header);
    ImFont* font = menu_fonts.bar;
    StripRow row;

    row.left = top.x + frame.inset + dp(14.0f);
    row.right = frame.right;
    row.y0 = top.y + frame.head + dp(2.0f);
    row.y1 = row.y0 + dp(30.0f);
    row.tap_top = top.y + frame.head;
    row.tap_bottom = top.y + frame.header;
    const float room = row.right - row.left;
    const TabStrip strip = lay_out_jumps(font, room);

    row.most_scroll = std::max(0.0f, strip.total - room);
    const ImVec2 at = io.MouseClickedPos[0];

    const bool strip_press =
        at.x >= row.left && at.x <= row.right && at.y >= row.tap_top && at.y <= row.tap_bottom;

    scroll_strip(strip, row, in_view, strip_press);
    front->AddRectFilled(
        ImVec2(row.left, row.y0), ImVec2(row.right, row.y1), ui().control_card, dp(6.0f)
    );
    front->PushClipRect(ImVec2(row.left, row.y0), ImVec2(row.right, row.y1), true);
    const int first_vertex = front->VtxBuffer.Size;

    draw_cells(front, strip, row, in_view);

    // The row's ends fade out where more sections lie past them, so it reads as one that
    // scrolls.
    if (row.most_scroll > 0.0f) {
        fade_strip_ends(front, first_vertex, row);
    }

    front->PopClipRect();

    // A drag ends with the finger lifted (after its release was seen above, so the lift
    // is not a tap): the row may glide again when LB, RB or the rows pick a section.
    if (!ImGui::IsMouseDown(0)) {
        g_strip_drag = false;
    }

    step_sections(in_view);
}

// Draws the drawer's header over its rows: the logo, the "Paused" badge or Resume, the sections'
// row, and the pad's hints at the screen's foot.
void draw_header(const DrawerFrame& frame, const SDL_Rect& safe, float ease) {
    // The header: the logo, and what the game is doing while the drawer is out.
    ImDrawList* front = ImGui::GetForegroundDrawList();
    const ImVec2 top(frame.x, frame.viewport->Pos.y);
    const ImVec2 bottom(frame.x + frame.width, frame.viewport->Pos.y + frame.header);

    draw_header_ground(front, top, bottom, frame);
    // Once Resume has scrolled away, the badge becomes it: the way back to the game
    // stays one tap away however far down the rows are.
    const float resume = std::clamp((ImGui::GetScrollY() - dp(30.0f)) / dp(24.0f), 0.0f, 1.0f);

    // The "Paused" badge shows until Resume has fully taken its place.
    if (resume < 1.0f) {
        draw_paused_badge(front, top, frame, resume);
    }

    // Resume fades in as the rows scroll down past it.
    if (resume > 0.0f) {
        draw_resume(front, top, bottom, frame, resume);
    }

    draw_sections_row(front, top, frame);
    pad_hints(frame.viewport, safe, ease);
}

// Notes where section `i` starts, for the jumps of the sections' row (content's own y, as the
// scroll counts), and gives its first row the pad's focus when LB or RB jumped to it.
void mark_section(int i) {
    g_jump_marks[i] = ImGui::GetCursorPosY();

    // The section LB or RB jumped to takes the pad's focus on its first row.
    if (g_jump_focus == i) {
        ImGui::SetKeyboardFocusHere();
        g_jump_focus = -1;
    }
}

// Draws the Controls section: the row that opens the controller panel, then the touch settings,
// which stay in the drawer.
void draw_controls_rows() {
    // Controller settings open in their own panel; touch settings stay in the drawer.
    mark_section(3);
    menu_heading("Controls");
    card_begin();
    const bool controller = s.drawer_controller;

    // The controller settings row opens or shuts its panel; focus returns to the drawer.
    if (menu_row("Controller settings", ui().text, [controller](ImDrawList* list, ImVec2 right) {
            const float k = tween(item_part("open"), controller ? 1.0f : 0.0f, kMedium);
            arrow(
                list,
                ImVec2(right.x - dp(2.0f) + dp(3.0f) * k, right.y),
                1.0f,
                0.0f,
                ui_colors::mix(ui().soft, ui().amber, k)
            );
        })) {
        s.drawer_controller = !s.drawer_controller;
        s.drawer_controller_focus = s.drawer_controller;
        s.menu_focus = !s.drawer_controller;
    }

    card_end();
    draw_tab(menu::Tab::Controls, menu::kTouch, [](std::string_view section) {
        return !controller_section(section);
    });
}

// Draws the drawer's foot: Quit on its card, then which graphics API and GPU draw the picture.
void draw_drawer_foot() {
    ImGui::Dummy(ImVec2(0.0f, dp(16.0f)));
    card_begin();
    draw_entry(menu::Id::Quit, menu::kTouch);
    card_end();

    ImGui::Dummy(ImVec2(0.0f, dp(14.0f)));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(ui().dim));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + dp(6.0f));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(graphics_line().c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0.0f, dp(12.0f)));
}

// Draws the drawer's rows below its header: Resume, the menu's tabs with a heading and a card for
// each of their sections, the mods' menus, the developer's sections and the foot.
void draw_rows(const DrawerFrame& frame, const std::vector<std::string_view>& developer_sections) {
    const ImGuiViewport* viewport = frame.viewport;

    // The rows are drawn and touched only below the header: a row scrolled under it is
    // hidden there, so a tap on Resume or a section never also presses the row beneath.
    ImGui::PushClipRect(
        ImVec2(frame.x, viewport->Pos.y + frame.header),
        ImVec2(frame.x + frame.width, viewport->Pos.y + viewport->Size.y),
        true
    );

    // Resume shuts the drawer.
    if (menu_button("Resume")) {
        set_menu(false);
    }

    ImGui::SetItemDefaultFocus();  // where a gamepad starts

    // The menu's tabs one after another, a heading and a card for each of their sections,
    // then the mods' own menus.
    using menu::Tab;
    mark_section(0);
    draw_tab(Tab::Graphics, menu::kTouch);
    mark_section(1);
    draw_tab(Tab::Enhanced, menu::kTouch);
    mark_section(2);
    draw_tab(Tab::Game, menu::kTouch);
    draw_controls_rows();

    // Each mod's menu, after the game's own.
    for (int i = 0; i < mod_menu_count(); ++i) {
        ImGui::PushID(i);
        draw_mod_menu(i);
        ImGui::PopID();
    }

    // The player's files, each folder opened in the Files app.
    mark_section(4);
    draw_tab(Tab::Files, menu::kTouch);
    const bool multiplayer = tab_shown(Tab::Multiplayer, menu::kTouch);
    if (multiplayer) {
        mark_section(kMainJumps);
        draw_tab(Tab::Multiplayer, menu::kTouch);
    }

    // The developer's tools, each section with its mark for the sections' row. Shown, not
    // folded: the row above lists them anyway.
    for (std::size_t k = 0; k < developer_sections.size(); ++k) {
        mark_section(kMainJumps + static_cast<int>(multiplayer) + static_cast<int>(k));
        draw_tab(Tab::Developer, menu::kTouch, [&](std::string_view section) {
            return section == developer_sections[k];
        });
    }

    draw_drawer_foot();
    ImGui::PopClipRect();
}

// Draws the drawer's window: its ground, header and rows, with the notch's indent. `frame` is
// completed here with where the rows end.
void draw_drawer_window(
    DrawerFrame frame,
    const std::vector<std::string_view>& developer_sections,
    const SDL_Rect& safe,
    float ease
) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImGuiViewport* viewport = frame.viewport;
    const float x = frame.x;
    const float width = frame.width;
    const float header = frame.header;

    // Where the rows end (left of the scrollbar): the header's bar and pills end there too.
    frame.right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;

    // A notch on the left pushes the rows right.
    if (frame.inset > 0.0f) {
        ImGui::Indent(frame.inset);
    }

    // A finger that lands on the header taps or drags the header, never the rows under it.
    const ImVec2 pressed = io.MouseClickedPos[0];

    const bool header_press = pressed.x >= x && pressed.x <= x + width
                              && pressed.y >= viewport->Pos.y
                              && pressed.y <= viewport->Pos.y + header;

    // A finger on the header drags the header; anywhere else, or on its press frame, the rows.
    if (ImGui::IsMouseClicked(0) || !ImGui::IsMouseDown(0) || !header_press) {
        drag_scroll(s.menu_scroll);
    }

    step_jump(io, header);

    {
        ImDrawList* back = ImGui::GetWindowDrawList();
        const ImVec2 top(x, viewport->Pos.y);
        const ImVec2 bottom(x + width, viewport->Pos.y + viewport->Size.y);
        back->PushClipRect(top, bottom, false);
        // The desktop help pane's ground: the panel darkened, no light from above.
        drawer_ground(back, top, bottom, ImDrawFlags_RoundCornersRight);
        back->PopClipRect();
    }

    draw_header(frame, safe, ease);
    draw_rows(frame, developer_sections);

    // The indent for the notch is undone before the window ends.
    if (frame.inset > 0.0f) {
        ImGui::Unindent(frame.inset);
    }
}

// Slides the drawer in or out a step toward whether the menu is open. True once it is fully shut,
// with the menu's closing done on the frame it shuts.
bool slide_drawer() {
    // Out in the launcher's --medium, back in a little quicker, as its pages come and go.
    const bool was_out = s.menu_at > 0.0f;

    s.menu_at = slide(s.menu_at, s.menu_open);

    // Fully shut: nothing more to draw.
    if (s.menu_at <= 0.0f) {
        // Once, as it shuts. The overlay also draws while the menu is shut (a notification is up),
        // and holding back every frame then ate the game's presses.
        if (was_out) {
            menu_closed();
        }

        return true;
    }

    return false;
}

// Sets the drawer's width, left edge and header in `frame`: `wanted` wide, or less on a narrow
// screen, slid out by `ease` (0 to 1).
void place_drawer(DrawerFrame& frame, float wanted, float ease) {
    const ImGuiViewport* viewport = frame.viewport;
    const float screen = viewport->Size.x - frame.inset;
    const float most = std::max(screen * 0.6f, std::min(screen * 0.88f, dp(340.0f)));

    frame.width = std::min(wanted, most) + frame.inset;
    frame.x = viewport->Pos.x - frame.width * (1.0f - ease);
    // The launcher's panel: its ink, a thin border, 16-pixel corners on the open side; a header
    // above the rows, which scroll under it.
    // The logo's row, then the sections' row: a tap jumps to one.
    frame.head = dp(52.0f);
    const float jumps_h = dp(40.0f);

    frame.header = frame.head + jumps_h;
}

// Returns the room a notch or rounded corner keeps on the right of `window`; 0 without one.
float right_notch(SDL_Window* window, SDL_Rect& safe) {
    float right_inset = 0.0f;

    // A notch or rounded corner on the right keeps room from the controller panel.
    if (window != nullptr && SDL_GetWindowSafeArea(window, &safe)) {
        int w = 0;
        int h = 0;

        SDL_GetWindowSize(window, &w, &h);
        right_inset = static_cast<float>(w - safe.x - safe.w);
    }

    return right_inset;
}

}  // namespace

void drawer_chat_controls() {
    g_jump_section = 3;
    g_jump_focus = 3;
    g_jump_hold = 0.3f;
    s.menu_scroll.velocity = 0.0f;
}

void drawer(const Shown& shown) {
    const ImGuiIO& io = ImGui::GetIO();

    // Fully shut: nothing more to draw.
    if (slide_drawer()) {
        return;
    }

    // The drawer's rows are 48 dp, as high as a thumb.
    s.menu_row_height = 48.0f;
    const float ease = ease_out(s.menu_at);
    DrawerFrame frame;

    frame.viewport = ImGui::GetMainViewport();
    const ImGuiViewport* viewport = frame.viewport;
    SDL_Rect safe{};

    // A window with a safe area insets the drawer by its left edge.
    if (shown.window != nullptr && SDL_GetWindowSafeArea(shown.window, &safe)) {
        frame.inset = static_cast<float>(safe.x);
    }

    const float wanted = wanted_drawer_width();

    const std::vector<std::string_view> developer_sections =
        shown_sections(menu::Tab::Developer, menu::kTouch);

    collect_jumps(developer_sections);
    place_drawer(frame, wanted, ease);
    // The game blurred and dimmed under it, as under the desktop's menu.
    game_backdrop(viewport, shown, ease);
    close_on_tap_or_b(io, frame.x + frame.width);
    ImGui::SetNextWindowPos(ImVec2(frame.x, viewport->Pos.y));
    ImGui::SetNextWindowSize(ImVec2(frame.width, viewport->Size.y));

    // The drawer takes the gamepad's focus once, when asked.
    if (s.menu_focus) {
        ImGui::SetNextWindowFocus();
        s.menu_focus = false;
    }

    // ImGui pads both sides alike, so the notch's inset is an indent on the left only.
    std::optional<PanelStyle> style(std::in_place, ImVec2(dp(14.0f), frame.header + dp(4.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                                   | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings;

    // ImGui skips a window it has collapsed or clipped away.
    if (ImGui::Begin("OpenRAC options", nullptr, flags)) {
        draw_drawer_window(frame, developer_sections, safe, ease);
    }

    ImGui::End();
    style.reset();
    controller_panel(frame.x + frame.width, right_notch(shown.window, safe));
}

namespace {

// The editing panel's measures, in dp: its padding, the gap between its parts, the height of its
// title row's buttons and their width, and a stepper's size with its minus and plus.
constexpr float kEditPadding = 16.0f;
constexpr float kEditGap = 10.0f;
constexpr float kEditButtonHeight = 42.0f;
constexpr float kEditButtonWidth = 86.0f;
constexpr float kStepperWidth = 196.0f;
constexpr float kStepperHeight = 54.0f;
constexpr float kStepWidth = 54.0f;

// Draws `text` in `font` (ImGui's own while it is missing), its ink centred on `centre`.
void text_at(ImDrawList* list, ImFont* font, std::string_view text, ImVec2 centre, ImU32 ink) {
    ImFont* face = font != nullptr ? font : ImGui::GetFont();

    list->AddText(
        face,
        face->FontSize,
        centred_text(face, face->FontSize, text, centre),
        ink,
        text.data(),
        text.data() + text.size()
    );
}

// A button of the editing panel at `a`, the launcher's main one or a plain one: true when pressed.
bool edit_button(const char* label, ImVec2 a, bool primary) {
    const ImVec2 size(dp(kEditButtonWidth), dp(kEditButtonHeight));
    const ImVec2 b(a.x + size.x, a.y + size.y);

    ImGui::SetCursorScreenPos(a);
    const bool pressed = ImGui::InvisibleButton(label, size, ImGuiButtonFlags_EnableNav);
    ImDrawList* list = ImGui::GetWindowDrawList();
    const float round = dp(8.0f);
    const float held = tween(item_part("held"), ImGui::IsItemActive() ? 1.0f : 0.0f, kFast);

    // The main button has the launcher's accent fill; a plain one the control fill.
    if (primary) {
        primary_fill(list, a, b, round, held);
    } else {
        list->AddRectFilled(a, b, ui_colors::mix(control_fill(), pressed_fill(), held), round);
    }

    // The ring stands 3 dp off the button.
    focus_ring(
        list,
        ImVec2(a.x - dp(3.0f), a.y - dp(3.0f)),
        ImVec2(b.x + dp(3.0f), b.y + dp(3.0f)),
        round + dp(3.0f)
    );
    text_at(
        list,
        menu_fonts.strong,
        label,
        ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f),
        primary ? ui().bar_ink : ui().text
    );

    return pressed;
}

// Draws one end of a stepper at `a`: a minus (`by` -1) or a plus (1) on its rounded side, dim and
// without a press when not `enabled`. True when pressed.
bool step_button(const char* id, ImVec2 a, int by, bool enabled) {
    const ImVec2 size(dp(kStepWidth), dp(kStepperHeight));
    const ImVec2 b(a.x + size.x, a.y + size.y);

    ImGui::SetCursorScreenPos(a);
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav);

    ImGui::EndDisabled();
    ImDrawList* list = ImGui::GetWindowDrawList();
    const float held = tween(item_part("held"), ImGui::IsItemActive() ? 1.0f : 0.0f, kFast);
    const float lit = tween(item_part("lit"), enabled ? 1.0f : 0.0f, kFast);

    // A held end lights up in the accent, faintly, inside the stepper's own corners.
    list->AddRectFilled(
        a,
        b,
        ui_colors::fade(ui().amber, 0.22f * held),
        dp(10.0f),
        by < 0 ? ImDrawFlags_RoundCornersLeft : ImDrawFlags_RoundCornersRight
    );
    focus_ring(list, a, b, dp(10.0f));

    // The sign is drawn, not typed: arms of 7 dp, 2 dp wide, on whole pixels so both stay sharp.
    const ImU32 ink = ui_colors::mix(ui_colors::fade(ui().dim, 0.5f), ui().amber, lit);
    const float arm = std::round(dp(7.0f));
    const float half = std::max(std::round(dp(1.0f)), 1.0f);
    const ImVec2 middle(std::round((a.x + b.x) * 0.5f), std::round((a.y + b.y) * 0.5f));

    list->AddRectFilled(
        ImVec2(middle.x - arm, middle.y - half), ImVec2(middle.x + arm, middle.y + half), ink, half
    );

    // A plus is the minus with an upright arm above and below it.
    if (by > 0) {
        list->AddRectFilled(
            ImVec2(middle.x - half, middle.y - arm), ImVec2(middle.x + half, middle.y - half), ink
        );
        list->AddRectFilled(
            ImVec2(middle.x - half, middle.y + half), ImVec2(middle.x + half, middle.y + arm), ink
        );
    }

    return pressed;
}

// What a stepper of the editing panel shows.
struct Stepper {
    const char* id;         // Its ImGui id.
    const char* label;      // What it sizes, small under the value.
    std::string value;      // The size now.
    bool can_lower = true;  // False: the minus is dim.
    bool can_raise = true;  // False: the plus is dim.
};

// Draws `stepper` at `a`, a minus, the value over its label and a plus on one ground. Returns -1 or
// 1 when an end was pressed, else 0.
int draw_stepper(const Stepper& stepper, ImVec2 a) {
    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImVec2 b(a.x + dp(kStepperWidth), a.y + dp(kStepperHeight));
    const float middle = (a.x + b.x) * 0.5f;
    // With neither end to press there is nothing to size yet: the value is a hint, in grey.
    const bool usable = stepper.can_lower || stepper.can_raise;
    int by = 0;

    list->AddRectFilled(a, b, control_fill(), dp(10.0f));
    // The value's middle is 20 dp down, the label's 38.
    text_at(
        list,
        menu_fonts.strong,
        stepper.value,
        ImVec2(middle, a.y + dp(20.0f)),
        usable ? ui().text : ui().soft
    );
    text_at(list, menu_fonts.small, stepper.label, ImVec2(middle, a.y + dp(38.0f)), ui().dim);
    ImGui::PushID(stepper.id);

    // Minus is the left end.
    if (step_button("smaller", a, -1, stepper.can_lower)) {
        by = -1;
    }

    // Plus is the right end.
    if (step_button("larger", ImVec2(b.x - dp(kStepWidth), a.y), 1, stepper.can_raise)) {
        by = 1;
    }

    ImGui::PopID();

    return by;
}

// Draws the lines the dragged group of controls snapped to across `viewport`, under the panel.
void draw_snap_guides(const ImGuiViewport* viewport) {
    // The lines the dragged group snapped to, in the accent, under the panel.
    ImDrawList* guides = ImGui::GetBackgroundDrawList();
    const ImU32 guide = ui_colors::fade(ui().amber, 0.7f);

    // A group dragged snapped to a vertical line (negative: none).
    if (s.touch_guides.x >= 0.0f) {
        const float x = viewport->Pos.x + viewport->Size.x * s.touch_guides.x;

        guides->AddLine(
            ImVec2(x, viewport->Pos.y),
            ImVec2(x, viewport->Pos.y + viewport->Size.y),
            guide,
            dp(1.5f)
        );
    }

    // A group dragged snapped to a horizontal line (negative: none).
    if (s.touch_guides.y >= 0.0f) {
        const float y = viewport->Pos.y + viewport->Size.y * s.touch_guides.y;

        guides->AddLine(
            ImVec2(viewport->Pos.x, y),
            ImVec2(viewport->Pos.x + viewport->Size.x, y),
            guide,
            dp(1.5f)
        );
    }
}

// Draws the panel's top row in the box from `a`, `width` wide: what to do at the left, Reset and
// Done at the right.
void edit_title_row(ImVec2 a, float width) {
    ImDrawList* list = ImGui::GetWindowDrawList();
    ImFont* head = menu_fonts.head != nullptr ? menu_fonts.head : ImGui::GetFont();
    ImFont* small = menu_fonts.small != nullptr ? menu_fonts.small : ImGui::GetFont();
    const float right = a.x + width;

    // The two lines fill the buttons' height: the title at its top, the hint at its foot.
    list->AddText(head, head->FontSize, ImVec2(a.x, a.y + dp(1.0f)), ui().gold, "Edit buttons");
    list->AddText(
        small,
        small->FontSize,
        ImVec2(a.x, a.y + dp(kEditButtonHeight) - small->FontSize - dp(2.0f)),
        ui().soft,
        "Drag to move, tap to resize"
    );

    // Reset puts every control back where it started.
    if (edit_button("Reset", ImVec2(right - dp(kEditButtonWidth * 2.0f + kEditGap), a.y), false)) {
        s.touch_reset = true;
    }

    // Done ends the editing.
    if (edit_button("Done", ImVec2(right - dp(kEditButtonWidth), a.y), true)) {
        edit_touch(false);
    }
}

// Draws the stepper of the whole pad's size at `a`; a new size is saved at once, so it is kept if
// the game ends now.
void all_buttons_stepper(ImVec2 a) {
    settings::Settings& set = settings::get();

    const int by = draw_stepper(
        {.id = "all",
         .label = "All buttons",
         .value = std::format("{}%", set.touch_scale),
         .can_lower = set.touch_scale > std::ranges::min(settings::kTouchScales),
         .can_raise = set.touch_scale < std::ranges::max(settings::kTouchScales)},
        a
    );

    // Only a press changes the size.
    if (by != 0) {
        set.touch_scale = settings::step_listed(settings::kTouchScales, set.touch_scale, by);
        settings::save();
    }
}

// Draws the stepper of the control a finger last took hold of at `a`, apart from the rest's size;
// with none chosen it says how to choose one, in the same place, so nothing moves.
void one_button_stepper(ImVec2 a) {
    using platform::TouchPad;
    // Below 0: no control is chosen.
    const bool chosen = s.touch_selected >= 0.0f;
    // Half a step, so that a size a rounding away from its limit counts as there.
    constexpr float kNear = TouchPad::kSizeStep * 0.5f;

    s.touch_size_steps += draw_stepper(
        {.id = "one",
         .label = "This button",
         .value = chosen ? std::format("{}%", std::lround(s.touch_selected * 100.0f))
                         : std::string("Tap a button"),
         .can_lower = chosen && s.touch_selected > TouchPad::kMinSize + kNear,
         .can_raise = chosen && s.touch_selected < TouchPad::kMaxSize - kNear},
        a
    );
}

}  // namespace

// While the on-screen pad's layout is edited: a panel in the middle of the screen, clear of the
// controls' places, to make them smaller or larger, put them back, and finish.
void touch_edit_bar() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = dp(kEditPadding);
    const float inner = dp(kStepperWidth * 2.0f + kEditGap);
    // The top row, 14 dp, and the steppers' row, in the padding.
    const float steppers = dp(kEditButtonHeight + 14.0f);
    const ImVec2 size(inner + pad * 2.0f, steppers + dp(kStepperHeight) + pad * 2.0f);

    // Centred across, a little above the middle (42 % down), clear of the controls.
    const ImVec2 a(
        std::round(viewport->Pos.x + (viewport->Size.x - size.x) * 0.5f),
        std::round(viewport->Pos.y + viewport->Size.y * 0.42f - size.y * 0.5f)
    );
    const ImVec2 b(a.x + size.x, a.y + size.y);

    draw_snap_guides(viewport);
    // The shadow lies outside the window, so it is drawn under it.
    soft_shadow(ImGui::GetBackgroundDrawList(), a, b, dp(12.0f), dp(14.0f), dp(4.0f), 7, 0.06f);
    ImGui::SetNextWindowPos(a);
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
                                   | ImGuiWindowFlags_NoSavedSettings
                                   | ImGuiWindowFlags_NoBackground;

    // ImGui skips a window it has collapsed or clipped away.
    if (ImGui::Begin("Move the controls", nullptr, flags)) {
        const float row = a.y + pad + steppers;

        drawer_ground(ImGui::GetWindowDrawList(), a, b, ImDrawFlags_RoundCornersAll);
        edit_title_row(ImVec2(a.x + pad, a.y + pad), inner);
        all_buttons_stepper(ImVec2(a.x + pad, row));
        one_button_stepper(ImVec2(a.x + pad + dp(kStepperWidth + kEditGap), row));

        s.bar_min = a;
        s.bar_max = b;
    }

    ImGui::End();
    ImGui::PopStyleVar(2);
}

}  // namespace openrac::frontend::debug_overlay
