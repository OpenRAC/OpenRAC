// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay (debug_overlay.h): what the environment asks of it, its initialisation, the
// scripted keys, the panel, the window's screenshots and the entry points, which draw the rest from
// debug/ (debug/overlay.h). Its frame-time window, with its plot, its pause and its single step,
// follows OpenGOAL's (game/graphics/opengl_renderer/debug_gui.cpp, FrameTimeRecorder; ISC License,
// Copyright (c) 2020-2026 OpenGOAL Team), and the per-pass table its profiler's (Profiler.cpp):
// name, time, draw calls, triangles; the panel's sections are in debug/frame.cpp and
// debug/renderer.cpp.

#include "debug_overlay.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "common/env.h"
#include "common/log.h"
#include "common/stats.h"
#include "debug/menu_ui.h"
#include "debug/overlay.h"
#ifdef OPENRAC_VOICE
#include "debug/voice.h"
#endif
#include "debug/ui_scale.h"
#include "frontend.h"
#include "frontend/shortcuts.h"
#include "game/common/frontend/step_glide.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "platform/input.h"
#include "platform/shortcut_keys.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/features/scene/screenshot.h"
#include "polaris/features/ui/backdrop_blur.h"
#include "polaris/features/ui/imgui_draw.h"
#include "polaris/features/ui/logo.h"
#include "polaris/features/ui/menu_icons.h"
#include "polaris/features/ui/photo_look.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/framebuffer.h"
#include "polaris/gpu/stats.h"
#include "polaris/gpu/target.h"
#include "program/control.h"
#include "program/file_places.h"
#include "settings.h"

namespace openrac::frontend::debug_overlay {

namespace {

// ---- The environment ----

// Returns the value `var` was set to as a string of its own, or nothing when it is unset. For the
// reads below that walk the value as the C library does, up to its NUL, which env::value's view
// need not have.
std::optional<std::string> env_string(env::Var var) {
    const std::optional<std::string_view> found = env::value(var);

    // An unset variable stays nothing, which differs from the empty string.
    if (!found) {
        return std::nullopt;
    }

    return std::string(*found);
}

// Returns whether `word` is one of `list`'s comma-separated names.
bool listed(const std::string& list, const char* word) {
    std::size_t at = 0;
    const std::size_t n = std::strlen(word);

    // A hit counts only as a whole name between commas or the list's ends.
    while ((at = list.find(word, at)) != std::string::npos) {
        const bool starts = at == 0 || list[at - 1] == ',';
        const bool ends = at + n == list.size() || list[at + n] == ',';

        // A part of a longer name is passed over.
        if (starts && ends) {
            return true;
        }

        at += n;
    }

    return false;
}

// Reads OPENRAC_MENU into the menu's tab and the tick it opens at.
void read_menu_env() {
    // OPENRAC_MENU=TAB[@TICK]: the menu's tab when it opens, and the tick of the game it opens at
    // (screenshots, checks of it); without a tick, its key opens it. A name none of the port's
    // tabs has is a mod's tab's title (menu_window.cpp finds it when the menu opens).
    if (const std::optional<std::string_view> v = env::value(env::Var::Menu); v && !v->empty()) {
        const std::string_view tab = v->substr(0, v->find('@'));

        s.menu_want_mod_tab = tab;
        std::transform(
            s.menu_want_mod_tab.begin(),
            s.menu_want_mod_tab.end(),
            s.menu_want_mod_tab.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); }
        );

        // The tab is found by name, case ignored, among the port's own tabs.
        for (int t = 0; t < static_cast<int>(menu::Tab::Program); ++t) {
            std::string name = menu::tab_name(static_cast<menu::Tab>(t));

            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });

            // A port tab of that name wins: no mod tab is looked for.
            if (name == tab) {
                s.menu_tab = t;
                s.menu_want_mod_tab.clear();
            }
        }

        // A tick after the `@` opens the menu at that tick.
        if (const std::size_t at = v->find('@'); at != std::string_view::npos) {
            s.menu_open_at = std::atoll(std::string(v->substr(at + 1)).c_str());
        }
    } else {
        notify_menu_hint();  // what opens the menu, at the start
    }
}

// Reads OPENRAC_OVERLAY into the sections and tools open from the start.
void read_overlay_env() {
    // OPENRAC_OVERLAY: shown from the start; a list of names opens those sections ("all": every
    // one), "inspect" selects the hero and opens the inspector, "labels" names the mobys in view,
    // "memview" opens the memory viewer.
    if (const std::optional<std::string_view> v = env::value(env::Var::Overlay); v && *v != "0") {
        const std::string list(*v);

        s.wanted = list != "meat-proxy-review";
        // Returns whether `word` is one of the list's comma-separated names; called only below.
        const auto has = [&](const char* word) {
            return listed(list, word);
        };
        bool any = false;
        std::array<bool, kSectionCount> open{};

        // Each section named opens, and every one with "all".
        for (std::size_t i = 0; i < kSectionCount; ++i) {
            open[i] = has(kSectionNames[i]) || has("all");
            any = any || open[i];
        }

        // With no section named, the sections keep their default.
        if (any) {
            s.open_at_start = open;
        }

        s.labels = has("labels");
        s.object_viewer.open = s.developer && has("object-viewer");
        s.meat_proxy_review = s.developer && has("meat-proxy-review");
        set_picker_enabled(has("picker") || s.object_viewer.open);
        s.wireframe = has("wireframe");
        s.memory_viewer = has("memview");

        // The inspector opens on the hero and follows him.
        if (has("inspect")) {
            s.inspector = true;
            s.follow_hero = true;
        }
    }
}

// Reads OPENRAC_HIDE_PASSES into the renderer's passes not drawn.
void read_hidden_passes() {
    // OPENRAC_HIDE_PASSES=NAME,...: the renderer's passes of those names are not drawn (the names
    // of the Renderer section's rows: sky, terrain, ties, shrubs, mobys, effects, hud).
    const std::optional<std::string> v = env_string(env::Var::HidePasses);

    // Unset, no pass is hidden.
    if (!v) {
        return;
    }

    std::string name;

    // The names are read a character at a time; the loop ends at the value's NUL.
    for (const char* at = v->c_str();; ++at) {
        // A comma or the end closes a name; other characters add to it.
        if (*at == ',' || *at == '\0') {
            // Two commas in a row leave an empty name, which hides nothing.
            if (!name.empty()) {
                s.hidden.insert(name);
            }

            name.clear();

            // The end of the value ends the list.
            if (*at == '\0') {
                break;
            }
        } else {
            name += *at;
        }
    }
}

// Reads OPENRAC_OVERLAY_SHOT and OPENRAC_SHOT_FROM into the scripted shots of the window.
void read_overlay_shot() {
    // OPENRAC_OVERLAY_SHOT=N:PREFIX: every N ticks the window, overlay included, to
    // PREFIX<tick>.png (from OPENRAC_SHOT_FROM on, as OPENRAC_SHOT's).
    if (const std::optional<std::string> v = env_string(env::Var::OverlayShot)) {
        const char* colon = std::strchr(v->c_str(), ':');

        // Base 10; the prefix after the colon, or a default one.
        s.shot_every = std::strtoull(v->c_str(), nullptr, 10);
        s.shot_prefix = colon != nullptr ? colon + 1 : "overlay_";

        // Read with strtoull, as OPENRAC_SHOT's is (frontend.cpp), not env::integer's strtoll.
        if (const std::optional<std::string> from = env_string(env::Var::ShotFrom)) {
            s.shot_from = std::strtoull(from->c_str(), nullptr, 10);
        }
    }
}

// Reads the overlay's environment variables into its state, once.
void configure() {
    // The environment is read once; later calls find it done.
    if (s.configured) {
        return;
    }

    s.configured = true;
    s.developer = env::flag(env::Var::Developer);

    read_menu_env();
    read_overlay_env();
    read_hidden_passes();

    // OPENRAC_KEYS=FRAME[+HELD]:KEY,...: keys pressed by script at those window frames, as
    // OPENRAC_PRESS presses pad buttons: KEY is SDL's name of a key (F3, F5, Return, ...), or
    // click@X,Y for a left click at that place of the window (in its own units, not pixels).
    // +HELD: that many pictures later while the game is paused at FRAME, where frames do not count.
    // The scripted keys are parsed once, here.
    if (const auto value = env::value(env::Var::Keys)) {
        configure_scripted_input(*value);
    }

    read_overlay_shot();

    // OPENRAC_PAUSE_AT=TICK[:FRAMES]: the game pauses at that tick, and goes on by itself after
    // FRAMES pictures of it when given (for scripted checks of the pause).
    if (const std::optional<std::string> v = env_string(env::Var::PauseAt)) {
        s.pause_at = std::atoll(v->c_str());
        const char* colon = std::strchr(v->c_str(), ':');

        // Without FRAMES the pause holds until the player lets it go.
        s.held_frames = colon != nullptr ? std::atoi(colon + 1) : 0;
    }

    // OPENRAC_TIME_SCALE=X: the game's speed (0.25: quarter speed), from 1/64 to 1.
    {
        // Unset reads as 0, which, as any value not above 0, leaves the speed as it is.
        const double scale = env::number(env::Var::TimeScale, 0.0);

        // The stretch is the inverse of the speed, 1 to 64.
        if (scale > 0.0) {
            s.stretch = std::clamp(1.0 / scale, 1.0, 64.0);
        }
    }
}

// The overlay's scale for the window now (debug/ui_scale.h): 1 on a 1080p desktop, 2 on 4K.
float window_ui_scale(SDL_Window* window) {
    int height = 0;
#if !defined(__ANDROID__)
    // The display's height picks the scale; without a mode it stays unknown (0).
    if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window))) {
        height = mode->h;
    }

    constexpr bool kDesktop = true;
#else
    constexpr bool kDesktop = false;
#endif
    return ui_scale(
        SDL_GetWindowDisplayScale(window),
        SDL_GetWindowPixelDensity(window),
        height,
        kDesktop,
        settings::get().menu_size
    );
}

// The scale for a screen that fills the window. A phone is held close and its pixels are small, so
// its texts are never smaller than its menu's.
float window_screen_scale(SDL_Window* window) {
    int width = 0;
    int height = 0;

    SDL_GetWindowSize(window, &width, &height);
#if defined(__ANDROID__)
    const float least = window_ui_scale(window);
#else
    constexpr float least = 1.0f;
#endif
    return full_screen_scale(static_cast<float>(width), static_cast<float>(height), least);
}

// The overlay's windows (the panel, Enhanced Settings, the inspectors) in the
// launcher's colours, as the menu wears them (debug/menu_ui.h): its panels, hairlines and accent.
// NOLINTNEXTLINE(readability-function-size): a flat table of ImGui's colours, one row each
void launcher_style(ImGuiStyle& style) {
    // Converts a colour for ImGui, its alpha times `alpha`; used by the rows below. The numbers
    // below are mix shares and alphas, 0 to 1, chosen by eye.
    const auto c = [](ui_colors::Color colour, float alpha = 1.0f) {
        ImVec4 v = ImGui::ColorConvertU32ToFloat4(colour);
        v.w *= alpha;
        return v;
    };
    const ui_colors::Colors& u = ui();
    // Keep developer windows darker and their controls distinct from the surrounding panels.
    const auto panel = ui_colors::mix(u.panel, u.ink_deep, 0.3f);
    const auto panel_hi = ui_colors::mix(u.panel_hi, u.ink_deep, 0.35f);
    const auto control = ui_colors::mix(u.control_card, u.text, 0.07f);
    const auto control_hi = ui_colors::mix(u.control_card_hi, u.text, 0.12f);
    ImVec4* colors = style.Colors;

    colors[ImGuiCol_Text] = c(u.text);
    colors[ImGuiCol_TextDisabled] = c(u.dim);
    colors[ImGuiCol_WindowBg] = c(panel, 0.98f);
    colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    colors[ImGuiCol_PopupBg] = c(panel, 0.99f);
    colors[ImGuiCol_Border] = c(u.line);
    colors[ImGuiCol_FrameBg] = c(control);
    colors[ImGuiCol_FrameBgHovered] = c(control_hi);
    colors[ImGuiCol_FrameBgActive] = c(ui_colors::mix(u.panel, u.amber, 0.18f));
    colors[ImGuiCol_TitleBg] = c(u.ink_deep);
    colors[ImGuiCol_TitleBgActive] = c(panel_hi);
    colors[ImGuiCol_TitleBgCollapsed] = c(u.ink_deep, 0.8f);
    colors[ImGuiCol_MenuBarBg] = c(panel_hi);
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    colors[ImGuiCol_ScrollbarGrab] = c(u.line_strong);
    colors[ImGuiCol_ScrollbarGrabHovered] = c(u.dim);
    colors[ImGuiCol_ScrollbarGrabActive] = c(u.soft);
    colors[ImGuiCol_CheckMark] = c(u.amber);
    colors[ImGuiCol_SliderGrab] = c(u.amber);
    colors[ImGuiCol_SliderGrabActive] = c(u.gold);
    colors[ImGuiCol_Button] = c(ui_colors::mix(u.control_card, u.text, 0.1f));
    colors[ImGuiCol_ButtonHovered] = c(control_hi);
    colors[ImGuiCol_ButtonActive] = c(ui_colors::mix(control, u.amber, 0.3f));
    colors[ImGuiCol_Header] = c(ui_colors::mix(u.panel_hi, u.amber, 0.14f));
    colors[ImGuiCol_HeaderHovered] = c(ui_colors::mix(u.panel_hi, u.amber, 0.26f));
    colors[ImGuiCol_HeaderActive] = c(ui_colors::mix(u.panel_hi, u.amber, 0.38f));
    colors[ImGuiCol_Separator] = c(u.line);
    colors[ImGuiCol_SeparatorHovered] = c(u.amber, 0.6f);
    colors[ImGuiCol_SeparatorActive] = c(u.amber);
    colors[ImGuiCol_ResizeGrip] = c(u.line);
    colors[ImGuiCol_ResizeGripHovered] = c(u.amber, 0.6f);
    colors[ImGuiCol_ResizeGripActive] = c(u.amber);
    colors[ImGuiCol_Tab] = c(control);
    colors[ImGuiCol_TabHovered] = c(ui_colors::mix(u.panel_hi, u.amber, 0.26f));
    colors[ImGuiCol_TabSelected] = c(ui_colors::mix(u.panel, u.amber, 0.15f));
    colors[ImGuiCol_TabSelectedOverline] = c(u.amber, 0.0f);
    colors[ImGuiCol_TabDimmed] = c(control);
    colors[ImGuiCol_TabDimmedSelected] = c(ui_colors::mix(u.panel, u.amber, 0.10f));
    colors[ImGuiCol_PlotLines] = c(u.soft);
    colors[ImGuiCol_PlotLinesHovered] = c(u.amber);
    colors[ImGuiCol_PlotHistogram] = c(u.brand);
    colors[ImGuiCol_PlotHistogramHovered] = c(u.amber);
    colors[ImGuiCol_TableHeaderBg] = c(panel_hi);
    colors[ImGuiCol_TableBorderStrong] = c(u.line_strong);
    colors[ImGuiCol_TableBorderLight] = c(u.line);
    colors[ImGuiCol_TableRowBgAlt] = c(u.text, 0.03f);
    colors[ImGuiCol_TextSelectedBg] = c(u.amber, 0.3f);
    colors[ImGuiCol_DragDropTarget] = c(u.amber);
    colors[ImGuiCol_NavCursor] = c(u.amber);
    colors[ImGuiCol_ModalWindowDimBg] = c(u.ink_deep, 0.6f);
}

// The style and the font at s.ui_scale, from ImGui's defaults each time (a scale change rebuilds
// them). The overlay's windows wear the menu's look: Inter, rounded frames, roomy rows; on a touch
// screen larger still, for a finger.
void style_and_font() {
    ImGuiIO& io = ImGui::GetIO();
    ImGuiStyle& style = ImGui::GetStyle();

    style = ImGuiStyle();
    ImGui::StyleColorsDark();
    launcher_style(style);
    // The launcher's corners: 12 px for windows and panels, 6 px for frames, tabs and grabs. No
    // borders: a fill sets each apart (the site's STYLE.md).
    style.WindowRounding = 12.0f;
    style.ChildRounding = 12.0f;
    style.PopupRounding = 12.0f;
    style.FrameRounding = 6.0f;
    style.GrabRounding = 6.0f;
    style.ScrollbarRounding = 6.0f;
    style.TabRounding = 6.0f;
    // Paddings and spacings are pixels at scale 1, before ScaleAllSizes.
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 0.0f;
    style.PopupBorderSize = 0.0f;
    style.FrameBorderSize = 0.0f;
    style.TabBorderSize = 0.0f;
    style.WindowPadding = ImVec2(12.0f, 10.0f);
    style.FramePadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 5.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    style.CellPadding = ImVec2(6.0f, 3.0f);
    style.IndentSpacing = 16.0f;
    style.SeparatorTextBorderSize = 1.0f;
    const bool touch = drawer_possible();

    // A touch screen gets ImGui's touch handling and larger targets.
    if (touch) {
        io.ConfigFlags |= ImGuiConfigFlags_IsTouchScreen;
        // Buttons, boxes and headers roomy for a finger, and reached a little beyond.
        style.WindowPadding = ImVec2(16.0f, 14.0f);
        style.FramePadding = ImVec2(12.0f, 9.0f);
        style.ItemSpacing = ImVec2(10.0f, 8.0f);
        style.CellPadding = ImVec2(8.0f, 5.0f);
        style.TouchExtraPadding = ImVec2(6.0f, 6.0f);
        style.ScrollbarSize = 20.0f;
        style.GrabMinSize = 22.0f;
    }

    style.ScaleAllSizes(s.ui_scale);
    io.Fonts->Clear();
    // ImGui's own, kept only for a build without the menu's typefaces.
    ImFontConfig config;

    // ImGui's default font is 13 pixels high at scale 1.
    config.SizePixels = std::round(13.0f * s.ui_scale);
    io.Fonts->AddFontDefault(&config);
    add_menu_fonts(touch);
    io.FontDefault = menu_fonts.panel;
}

// The logo for the drawer's header, drawn once into ImGui's font atlas before the atlas goes to
// the GPU, so that ImGui draws it as it draws text, with no texture of its own.
void add_logo() {
    ImGuiIO& io = ImGui::GetIO();

    // The logo is 30 units high.
    const renderer::ui::logo::Mask mask =
        renderer::ui::logo::draw(static_cast<int>(std::lround(dp(30.0f))), true);
    const int rect = io.Fonts->AddCustomRectRegular(mask.width, mask.height);
    const int badges = reserve_badges();
    unsigned char* pixels = nullptr;
    int width = 0;
    int height = 0;

    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    fill_badges(badges, pixels, width);
    const ImFontAtlasCustomRect* at = io.Fonts->GetCustomRectByIndex(rect);

    // An atlas with no room for the logo leaves the header without it.
    if (pixels == nullptr || at == nullptr || !at->IsPacked()) {
        return;
    }

    // The mask goes into the atlas's rectangle as white RGBA pixels, 4 bytes each, with its alpha.
    for (int y = 0; y < mask.height; ++y) {
        // One row of the mask.
        for (int x = 0; x < mask.width; ++x) {
            unsigned char* p =
                pixels + (static_cast<std::size_t>(at->Y + y) * width + at->X + x) * 4;
            p[0] = p[1] = p[2] = 255;
            p[3] = mask.alpha[static_cast<std::size_t>(y) * mask.width + x];
        }
    }

    s.logo_rect = rect;
    s.logo_name_x = mask.name_x;
}

// A controller button and the ImGui key it presses.
struct PadButton {
    ImGuiKey key;
    SDL_GamepadButton button;
    bool arrow = false;                          // sent as a key of the keyboard
    SDL_Scancode key_of = SDL_SCANCODE_UNKNOWN;  // that key's, on a real keyboard
};

// The buttons passed on; the d-pad goes as the keyboard's arrows.
constexpr PadButton kButtons[] = {
    {ImGuiKey_GamepadStart, SDL_GAMEPAD_BUTTON_START},
    {ImGuiKey_GamepadBack, SDL_GAMEPAD_BUTTON_BACK},
    {ImGuiKey_GamepadFaceDown, SDL_GAMEPAD_BUTTON_SOUTH},
    {ImGuiKey_GamepadFaceRight, SDL_GAMEPAD_BUTTON_EAST},
    {ImGuiKey_GamepadFaceLeft, SDL_GAMEPAD_BUTTON_WEST},
    {ImGuiKey_GamepadFaceUp, SDL_GAMEPAD_BUTTON_NORTH},
    {ImGuiKey_UpArrow, SDL_GAMEPAD_BUTTON_DPAD_UP, true, SDL_SCANCODE_UP},
    {ImGuiKey_DownArrow, SDL_GAMEPAD_BUTTON_DPAD_DOWN, true, SDL_SCANCODE_DOWN},
    {ImGuiKey_LeftArrow, SDL_GAMEPAD_BUTTON_DPAD_LEFT, true, SDL_SCANCODE_LEFT},
    {ImGuiKey_RightArrow, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true, SDL_SCANCODE_RIGHT},
    {ImGuiKey_GamepadL1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {ImGuiKey_GamepadR1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
};
// A trigger counts as pressed past this, of SDL's axis range 0 to 32767.
constexpr Sint16 kTriggerDown = 8000;

// What the controllers hold, or-ed over all of them.
struct PadsHeld {
    std::array<bool, std::size(kButtons)> down{};  // each of kButtons
    bool l2 = false;                               // the left trigger, past kTriggerDown
    bool r2 = false;                               // the right trigger, past kTriggerDown
    bool any = false;                              // a controller is open
};

// Returns what the open controllers hold now.
PadsHeld read_pads() {
    PadsHeld pads;
    int count = 0;

    // A list SDL cannot make counts as no controllers.
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        // A button is down when any controller holds it.
        for (int i = 0; i < count; ++i) {
            SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);

            // A controller that is not open is skipped.
            if (pad == nullptr) {
                continue;
            }

            pads.any = true;

            // Each button is or-ed over the controllers.
            for (std::size_t b = 0; b < std::size(kButtons); ++b) {
                pads.down[b] = pads.down[b] || SDL_GetGamepadButton(pad, kButtons[b].button);
            }

            pads.l2 =
                pads.l2 || SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > kTriggerDown;
            pads.r2 =
                pads.r2 || SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > kTriggerDown;
        }

        SDL_free(ids);
    }

    return pads;
}

// Sends the buttons `pads` holds to ImGui, all as let go while the pad is locked; the d-pad as the
// arrows.
void send_pad_buttons(const PadsHeld& pads) {
    ImGuiIO& io = ImGui::GetIO();
    const bool* keyboard = SDL_GetKeyboardState(nullptr);

    // A locked pad sends every button as let go.
    for (std::size_t b = 0; b < std::size(kButtons); ++b) {
        const bool on = !s.pad_locked && pads.down[b];

        // Buttons other than the d-pad go to ImGui as they are.
        if (!kButtons[b].arrow) {
            io.AddKeyEvent(kButtons[b].key, on);
            continue;
        }

        // The d-pad as the arrows, which the keyboard also presses: held while either holds it,
        // and let go once neither does, whatever came between (a frame not drawn, the focus lost,
        // a release ImGui never saw). ImGui keeps a key held until told otherwise, so an arrow
        // told down and not up again went on moving the focus by itself.
        const bool held_key = keyboard != nullptr && keyboard[kButtons[b].key_of]
                              && SDL_GetKeyboardFocus() != nullptr;
        const bool want = on || held_key;

        // Only a change is sent, so the keyboard's own arrow events are left as they are.
        if (ImGui::IsKeyDown(kButtons[b].key) != want) {
            io.AddKeyEvent(kButtons[b].key, want);
        }
    }
}

// The controllers as ImGui's gamepad: buttons and d-pad only. The sticks move Ratchet and the
// camera and are too easy to nudge, so they do not move through the menus. While a button is
// being bound, and until every button is let go after it, ImGui gets nothing: the press that was
// bound must not also press a row or close the menu.
//
// The d-pad reaches ImGui as the arrow keys: a gamepad's move starts again from the window's
// visible area whenever the row in focus is outside it (ImGui's NavUpdateCreateMoveRequest), and
// then a held Down past the last row, while the rows still scroll, jumped back to the top. The
// keyboard's moves do not do that. Arrows are sent only as the d-pad changes, so the keyboard's
// own arrows still work.
void feed_gamepads() {
    const PadsHeld pads = read_pads();

    const bool held = pads.l2 || pads.r2
                      || std::find(pads.down.begin(), pads.down.end(), true) != pads.down.end();

    // A press awaited for a binding or for the menu's button belongs to the capture: the menu
    // ignores the controller until every button is let go after it.
    if (controls_capturing() || s.menu_button_capture) {
        s.pad_locked = true;
    } else if (!held) {
        s.pad_locked = false;
    }

    send_pad_buttons(pads);

    ImGuiIO& io = ImGui::GetIO();

    io.AddKeyEvent(ImGuiKey_GamepadL2, !s.pad_locked && pads.l2);
    io.AddKeyEvent(ImGuiKey_GamepadR2, !s.pad_locked && pads.r2);
    // ImGui moves by gamepad only while one is connected.
    io.BackendFlags = pads.any ? io.BackendFlags | ImGuiBackendFlags_HasGamepad
                               : io.BackendFlags & ~ImGuiBackendFlags_HasGamepad;
}

// Makes the ImGui context, its style, fonts and logo, and starts its SDL and graphics sides. False
// when Dear ImGui could not start, with a warning in the log.
bool initialise(SDL_Window* window) {
    // The context lives from the first show until release.
    if (s.initialised) {
        return true;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();

    io.IniFilename = nullptr;  // nothing of the overlay is written beside the game
    io.LogFilename = nullptr;
    s.ui_scale = window_ui_scale(window);
    style_and_font();
    add_logo();
    std::string error;
    bool started = false;
    const bool platform_ready = ImGui_ImplSDL3_InitForOther(window);

    // run_graphics runs the job on the graphics owner before it returns.
    if (platform_ready) {
        run_graphics([&] { started = renderer::ui::imgui_draw::init(error); });
    }

    // The controllers reach ImGui through feed_gamepads, not the backend.
    if (!started) {
        log::warn("debug overlay: Dear ImGui could not start{}", error.empty() ? "" : ": " + error);

        // Only an SDL side that started is shut down.
        if (platform_ready) {
            ImGui_ImplSDL3_Shutdown();
        }

        ImGui::DestroyContext();
        return false;
    }

    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);
    // macOS gives a touchpad's moves as fractions of a wheel notch (platform/wheel_steps.h).
    const char* video_driver = SDL_GetCurrentVideoDriver();

    s.wheel_steps =
        platform::WheelSteps(video_driver != nullptr && std::strcmp(video_driver, "cocoa") == 0);
    s.initialised = true;

    return true;
}

// Makes the style, the font and the logo again when `scale` is a new one, and the font's texture
// with them: the window moved to another display, the display changed its mode or scale, or a screen
// that fills the window came or went.
void follow_scale(float scale) {
    // A change under a hundredth keeps the style and spares the font's rebuild.
    if (std::abs(scale - s.ui_scale) < 0.01f) {
        return;
    }

    log::info("debug overlay: drawn at {:.2f}x (was {:.2f}x)", scale, s.ui_scale);
    s.ui_scale = scale;
    style_and_font();
    add_logo();
    // run_graphics runs the reload on the graphics owner before it returns.
    run_graphics([] { renderer::ui::imgui_draw::reload_font(); });
}

// ---- The panel ----

// The speed box's entries, the stretches 1 to 16.
constexpr const char* kSpeeds[] = {"1x", "1/2", "1/4", "1/8", "1/16"};

// Returns the pause button's label: resume while paused, pause otherwise, naming its key where
// there are `keys`.
const char* pause_label(bool keys) {
    // A paused game resumes.
    if (s.paused) {
        return keys ? "resume (F5)" : "resume";
    }

    return keys ? "pause (F5)" : "pause";
}

// Draws the panel's pause, step and speed controls and the paused mark, naming their keys where
// there are `keys`.
void pace_controls(bool keys) {
    // Pause or resume, naming its key where there are keys; a scripted hold ends with it.
    if (ImGui::Button(pause_label(keys))) {
        s.paused = !s.paused;
        s.held_frames = 0;
    }

    ImGui::SameLine();

    // A step pauses the game and lets one tick through.
    if (ImGui::Button(keys ? "step (F6)" : "step")) {
        s.paused = true;
        s.step = true;
    }

    ImGui::SameLine();
    // The speeds are the stretches 1 to 16, powers of two: the stretch's log2 is the entry, 0
    // to 4, of 5. The box is 70 units wide.
    ImGui::SetNextItemWidth(dp(70.0f));
    int speed = std::clamp(static_cast<int>(std::lround(std::log2(s.stretch))), 0, 4);

    // A choice sets the stretch to its power of two.
    if (ImGui::Combo("speed", &speed, kSpeeds, 5)) {
        s.stretch = static_cast<double>(1 << speed);
    }

    // A paused game is marked beside the speed.
    if (s.paused) {
        ImGui::SameLine();
        text_coloured(kRed, "PAUSED");
    }
}

// Draws the panel's screenshot, frame dump and recording controls, naming their keys where there
// are `keys`.
void capture_controls(bool keys) {
    // The window is written once this frame is drawn (finish_prepared_screenshot).
    if (ImGui::Button(keys ? "screenshot (F12)" : "screenshot")) {
        s.shot_tick = s.tick;
    }

    ImGui::SameLine();
    bool dumping = stats::dumping();

    // Ticking the box opens the frame dump; clearing it closes the dump.
    if (ImGui::Checkbox("dump frames", &dumping)) {
        // The box's new state says which.
        if (dumping) {
            std::string error;

            // The message says where the frames go, or why they cannot.
            s.message = stats::open_dump(s.dump_path, error)
                            ? "frames are written to " + s.dump_path
                            : error;
        } else {
            stats::close_dump();
            s.message = "frame dump closed";
        }
    }

    ImGui::SameLine();

    // Starts or stops a diagnostics recording.
    if (ImGui::Button(keys ? "record diagnostics (Ctrl+F3)" : "record diagnostics")) {
        toggle_capture(false);
    }
}

// Draws the panel's sections, each under its header; `a`: the frame's averages.
void panel_sections(const Shown& shown, const Averages& a) {
    // Draws a section's header, open at first when the environment asked; returns whether it is
    // open. Each section is drawn only while its header is open.
    const auto header = [](Section section, const char* label) {
        ImGui::SetNextItemOpen(s.open_at_start[section], ImGuiCond_Once);
        return ImGui::CollapsingHeader(label);
    };

    // The frame's times and its plot.
    if (header(kFrame, "Frame")) {
        frame_section(shown, a);
    }

    // The renderer's passes and buffers.
    if (header(kRenderer, "Renderer")) {
        renderer_section(shown);
    }

    // The game's memory.
    if (header(kMemory, "Memory")) {
        memory_section();
    }

    // The mobys and their inspector.
    if (header(kMobys, "Mobys")) {
        mobys_section();
    }

    // The game's state.
    if (header(kGame, "Game")) {
        game_section(shown);
    }

    // The shader programs and their reload.
    if (header(kShaders, "Shaders")) {
        shaders_section();
    }
}

// Draws the panel's line of keys.
void panel_keys_line() {
    using shortcuts::label;
    using SId = shortcuts::Id;
    text_coloured(
        kDim,
        "{} hide  {} pause  {} step  {}/{} slower/faster  {} screenshot",
        label(SId::StatsPanel),
        label(SId::Pause),
        label(SId::StepTick),
        label(SId::Slower),
        label(SId::Faster),
        label(SId::Screenshot)
    );
}

// Places the panel's window: 10 pixels in from the corner, no larger than the work area less that
// margin, and a little see-through.
void place_panel() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();

    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + 10.0f, viewport->WorkPos.y + 10.0f), ImGuiCond_Always
    );
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(0.0f, 0.0f), ImVec2(viewport->WorkSize.x - 20.0f, viewport->WorkSize.y - 20.0f)
    );
    ImGui::SetNextWindowBgAlpha(0.82f);
}

// Draws the debug panel: the summary line, the sections and the window's buttons.
void panel(const Shown& shown) {
    place_panel();
    // On a touch screen it has no keys to name, and a gamepad moves through it while the game is
    // paused (draw); a finger scrolls it.
    const bool keys = !drawer_possible();

    // With keys to name, the panel takes no gamepad or keyboard moves.
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing
        | (keys ? ImGuiWindowFlags_NoNav : ImGuiWindowFlags_None);

    // ImGui says whether the window shows anything to fill.
    if (ImGui::Begin("OpenRAC debug", nullptr, flags)) {
        // On a touch screen a finger drags the panel to scroll it.
        if (!keys) {
            drag_scroll(s.panel_scroll);
        }

        const Averages a = averages();
        const std::string where = openrac_game_level_name(s.level);

        text_coloured(
            kYellow,
            "OpenRAC {}  {}  tick {}  {:.0f} tps  {:.0f} fps",
            s.game,
            where,
            s.tick,
            a.tps,
            a.fps
        );

        pace_controls(keys);
        capture_controls(keys);

        // The last message stays under the buttons, wrapped at 420 units.
        if (!s.message.empty()) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + dp(420.0f));
            text_coloured(kDim, "{}", s.message);
            ImGui::PopTextWrapPos();
        }

        panel_sections(shown, a);

        // The line of keys, where there are keys.
        if (keys) {
            panel_keys_line();
        }
    }

    ImGui::End();
}

// A screenshot's file: in OpenRAC's screenshots folder (program/file_places.h), which the menu's
// Storage tab opens, ending in `extension`. A second one of the same tick (a held game, photo mode)
// gets _2, _3 and so on. A name given out is not given again in this run, even before its file is
// written (a large photo is written on a thread of its own, seconds later).
std::string shot_name(std::uint64_t tick, bool enhanced, const char* extension = ".png") {
    static std::set<std::filesystem::path> given;
    // A screenshot with enhanced graphics says so in its name.
    const char* kind = enhanced ? "_enhanced" : "";

    std::filesystem::path path =
        program::screenshots_dir() / std::format("openrac_window_{}{}{}", tick, kind, extension);
    std::error_code error;

    // Taken: the next free number after it.
    for (int n = 2; std::filesystem::exists(path, error) || given.contains(path); ++n) {
        path = program::screenshots_dir()
               / std::format("openrac_window_{}{}_{}{}", tick, kind, n, extension);
    }

    given.insert(path);
    const std::u8string text = path.u8string();

    return std::string(text.begin(), text.end());
}

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the overlay's free functions carry no state pointer (11.4)

// Photos written on the writer's thread that could not be: told on the next frame.
// Atomic: the writer's thread adds to it and the window thread's draw takes it.
std::atomic<int> g_photo_write_failures{0};

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Writes a photo on a thread of its own, in photo mode's file type, with its details
// (photo_details), and shows it as the last photo; a failure is told later.
void write_photo_later(
    std::uint64_t tick, bool enhanced, int width, int height, std::vector<std::uint8_t> rgba
) {
    const frontend::photo_output::Format& format = photo_format();
    const std::string path = shot_name(tick, enhanced, format.extension);

    photo_gallery_taken(path, width, height, rgba);
    s.message = "photo written to " + path;
    scene::write_image_later(
        path,
        format.file,
        width,
        height,
        std::move(rgba),
        s.message,
        // The writer's thread calls this once the file is written or has failed.
        [](bool ok) {
            // Only a failure is told; the last photo's print says it was taken.
            if (!ok) {
                g_photo_write_failures.fetch_add(1);
            }
        },
        std::exchange(s.photo.details, {})
    );
}

// The window as it is now, overlay included (the back buffer, before the swap), top row first.
std::vector<std::uint8_t> read_window(int width, int height) {
    // Four bytes a pixel, RGBA. run_graphics runs the read on the graphics owner before it returns.
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);

    run_graphics([&] {
        renderer::gpu::read(
            0, {.width = width, .height = height}, std::as_writable_bytes(std::span(pixels))
        );
    });
    // OpenGL's first row is the bottom one.
    std::vector<std::uint8_t> flipped(pixels.size());
    const std::size_t stride = static_cast<std::size_t>(width) * 4;

    // The rows are copied in reverse order.
    for (int y = 0; y < height; ++y) {
        std::memcpy(
            flipped.data() + static_cast<std::size_t>(y) * stride,
            pixels.data() + static_cast<std::size_t>(height - 1 - y) * stride,
            stride
        );
    }

    // Every pixel's alpha byte is set opaque, so the file has no see-through holes.
    for (std::size_t i = 3; i < flipped.size(); i += 4) {
        flipped[i] = 0xFF;
    }

    return flipped;
}

// Adds the window's frame, crop `left`, `top`, `w` by `h` of it, to the long exposure's sum.
void add_exposure_frame(const Shown& shown, int left, int top, int w, int h) {
    const std::vector<std::uint8_t> pixels = read_window(shown.window_width, shown.window_height);
    std::vector<float>& sum = s.photo.exposure_sum;

    // Three floats a pixel, RGB; the window's pixels are four bytes, RGBA.
    sum.resize(static_cast<std::size_t>(w) * h * 3, 0.0f);

    // Each pixel of the crop, in linear light, so bright lights leave bright trails.
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* row =
            pixels.data() + (static_cast<std::size_t>(top + y) * shown.window_width + left) * 4;
        float* into = sum.data() + static_cast<std::size_t>(y) * w * 3;

        // Each pixel's three channels.
        for (int x = 0; x < w * 3; ++x) {
            // Byte to 0..1, then squared as an approximate linear light; the channel's byte is in
            // pixel x / 3, at x % 3.
            const int at = x / 3 * 4 + x % 3;
            const float v = static_cast<float>(row[at]) / 255.0f;

            into[x] += v * v;
        }
    }
}

// Returns the long exposure's average, `w` by `h` RGBA pixels, back in display values.
std::vector<std::uint8_t> exposure_average(int w, int h) {
    const std::vector<float>& sum = s.photo.exposure_sum;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(w) * h * 4, 0xFF);
    const float share = 1.0f / static_cast<float>(s.photo.exposure_frames);

    // The average, back to display values.
    for (std::size_t i = 0, n = static_cast<std::size_t>(w) * h; i < n; ++i) {
        // Each channel.
        for (std::size_t c = 0; c < 3; ++c) {
            const float v = std::sqrt(sum[i * 3 + c] * share);

            // Back to a byte, 0 to 255, in an RGBA pixel whose alpha stays opaque.
            out[i * 4 + c] =
                static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
        }
    }

    return out;
}

// Adds the window's frame to the long exposure, and ends it once the game has run its ticks:
// the frames' average is written as the photo.
void gather_exposure(const Shown& shown) {
    const auto [left, top, w, h] = s.photo.exposure_crop;

    // A crop outside the window, or the window changed size: the frames no longer match.
    if (w <= 0 || h <= 0 || left < 0 || top < 0 || left + w > shown.window_width
        || top + h > shown.window_height
        || s.photo.exposure_window != std::array<int, 2>{shown.window_width, shown.window_height}) {
        stop_exposure();
        notify(
            {.title = "The long exposure stopped",
             .text = "The window changed size",
             .tone = Tone::Error,
             .seconds = 6.0}
        );
        return;
    }

    add_exposure_frame(shown, left, top, w, h);
    ++s.photo.exposure_frames;

    // Still running: more frames to come.
    if (s.photo.exposure_ticks > 0 || step_gliding()) {
        return;
    }

    s.photo.exposing = false;
    std::vector<std::uint8_t> out = exposure_average(w, h);

    stop_exposure();
    write_photo_later(s.tick, shown.enhanced_graphics, w, h, std::move(out));
}

// What goes with a picture of the window that write_window writes.
struct WindowShot {
    std::optional<std::array<int, 4>> crop;  // left, top, width, height in pixels, top row first
    std::function<void(int, int, std::span<const std::uint8_t>)> written;  // told the pixels
    std::span<const png_text::Entry> text;          // the file's text entries
    scene::ImageFile file = scene::ImageFile::Png;  // the file's type
};

// Keeps only `crop`'s rows and columns of `pixels` (`width` by `height`, RGBA), when the crop is
// inside the window; `width` and `height` become the crop's.
void crop_pixels(
    std::vector<std::uint8_t>& pixels, int& width, int& height, const std::array<int, 4>& crop
) {
    // A crop with no size keeps the whole window.
    if (crop[2] <= 0 || crop[3] <= 0) {
        return;
    }

    const int left = std::clamp(crop[0], 0, width - 1);
    const int top = std::clamp(crop[1], 0, height - 1);
    const int w = std::min(crop[2], width - left);
    const int h = std::min(crop[3], height - top);
    std::vector<std::uint8_t> cut(static_cast<std::size_t>(w) * h * 4);

    // Each kept row, from its first kept column.
    for (int y = 0; y < h; ++y) {
        std::memcpy(
            cut.data() + static_cast<std::size_t>(y) * w * 4,
            pixels.data() + (static_cast<std::size_t>(top + y) * width + left) * 4,
            static_cast<std::size_t>(w) * 4
        );
    }

    pixels = std::move(cut);
    width = w;
    height = h;
}

// The window to a picture file (a PNG unless `shot.file` says), or only `shot.crop` of it. False
// when it could not be written.
bool write_window(const std::string& path, int width, int height, const WindowShot& shot = {}) {
    // A window with no size has no picture to write.
    if (width <= 0 || height <= 0) {
        return false;
    }

    std::vector<std::uint8_t> pixels = read_window(width, height);

    // A crop: only its rows and columns are kept.
    if (shot.crop) {
        crop_pixels(pixels, width, height, *shot.crop);
    }

    // A file written is told in the panel and the log; a failure too, as a warning.
    if (scene::write_image(path, shot.file, width, height, pixels, shot.text)) {
        // Its pixels for whoever asked (photo mode's last photo).
        if (shot.written) {
            shot.written(width, height, pixels);
        }

        s.message = "window written to " + path;
        log::info("{}", s.message);
        return true;
    }

    s.message = "cannot write " + path;
    log::warn("{}", s.message);

    return false;
}

}  // namespace

void set_visible(bool on) {
    s.visible = on;
    stats::set_enabled(stats::Client::Overlay, on);
}

void request() {
    configure();
    s.wanted = true;
}

bool drawer_available() {
    return drawer_possible();
}

bool touch_editing() {
    return s.touch_editing;
}

bool take_touch_reset() {
    const bool reset = s.touch_reset;

    s.touch_reset = false;
    return reset;
}

void set_touch_guides(float x, float y) {
    s.touch_guides = ImVec2(x, y);
}

void set_touch_selected(float size) {
    s.touch_selected = size;
}

int take_touch_size_steps() {
    const int steps = s.touch_size_steps;

    s.touch_size_steps = 0;
    return steps;
}

void toggle_drawer() {
    // Where there is no drawer the menus stay as they are.
    if (drawer_possible()) {
        set_menu(!s.menu_open);
    }
}

bool visible() {
    return s.visible || s.enhanced_settings || s.meat_proxy_review || s.material_settings;
}

bool online_match() {
    return openrac_online.active && openrac_online.match;
}

bool takes_input() {
    return free_camera_enabled() || (online_match() && (s.menu_open || s.touch_editing));
}

bool wants_cursor() {
    return chat_captures() || s.menu_open || s.menu_at > 0.0f || visible() || s.object_viewer.open
           || picker_enabled() || s.touch_editing || (s.photo.on && !s.photo.hidden);
}

namespace {

// Returns whether a press awaited for a binding (the Controls tab) takes `e`: the controllers'
// presses are the capture's, not the menu's. The keyboard does nothing either (no menu key, no
// Enter on another row, no Android Back, which a controller's B may be), but Esc gives the capture
// up. Key releases still reach the menu, so a key held when the capture began is let go there; the
// mouse stays free for the Cancel row.
bool binding_capture_event(const SDL_Event& e) {
    // Nothing is awaited: the event goes on.
    if (!controls_capturing()) {
        return false;
    }

    // The controllers' input and typed text belong to the capture.
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP
        || e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION || e.type == SDL_EVENT_TEXT_INPUT) {
        return true;
    }

    // A key press belongs to the capture too, and Esc gives the capture up.
    if (e.type == SDL_EVENT_KEY_DOWN) {
        // A held Esc's repeats do not count.
        if (e.key.key == SDLK_ESCAPE && !e.key.repeat) {
            controls_cancel_capture();
        }

        s.alt_alone = false;
        return true;
    }

    return false;
}

// Returns whether the controls window, waiting for the menu's new controller button (the next one
// pressed; Escape keeps the old one), takes `e`.
bool menu_button_capture_event(const SDL_Event& e) {
    // Nothing is awaited: the event goes on.
    if (!s.menu_button_capture) {
        return false;
    }

    // The first controller button pressed becomes the menu's, saved at once.
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        s.menu_button_capture = false;
        settings::get().menu_bar_button =
            SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(e.gbutton.button));
        settings::save();
        return true;
    }

    // Escape gives the capture up.
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) {
        s.menu_button_capture = false;
        return true;
    }

    return false;
}

// Returns whether a shortcut being rebound takes `e`, the next key pressed.
bool shortcut_capture_event(const SDL_Event& e) {
    // No shortcut is being rebound, or `e` is no fresh key press.
    if (s.shortcut_capture < 0 || e.type != SDL_EVENT_KEY_DOWN || e.key.repeat) {
        return false;
    }

    // A modifier alone waits for the key it goes with.
    if (platform::shortcut_modifier(e.key.scancode)) {
        return true;
    }

    const auto id = static_cast<shortcuts::Id>(s.shortcut_capture);

    s.shortcut_capture = -1;

    // Delete or Backspace clears the shortcut, Escape keeps it, any other key becomes it.
    if (e.key.scancode == SDL_SCANCODE_DELETE || e.key.scancode == SDL_SCANCODE_BACKSPACE) {
        shortcuts::set(id, {});
    } else if (e.key.scancode != SDL_SCANCODE_ESCAPE) {
        shortcuts::set(id, {platform::shortcut_of(e.key)});
    }

    return true;
}

// Returns whether the menu's key being rebound takes `e`, the next key pressed.
bool menu_key_capture_event(const SDL_Event& e) {
    // The menu's key is not being rebound, or `e` is no fresh key press.
    if (!s.menu_key_capture || e.type != SDL_EVENT_KEY_DOWN || e.key.repeat) {
        return false;
    }

    s.menu_key_capture = false;

    // Escape keeps the old key.
    if (e.key.key != SDLK_ESCAPE) {
        // Either Alt is saved as "Alt", the name the setting reads.
        const bool alt = e.key.key == SDLK_LALT || e.key.key == SDLK_RALT;

        settings::get().menu_bar_key = alt ? "Alt" : SDL_GetScancodeName(e.key.scancode);
        settings::save();
    }

    return true;
}

// Watches `e` for Alt by itself, which opens and closes the menu when no menu key is set (Alt+Return
// is fullscreen: another key in between makes it not by itself).
void alt_alone_event(const SDL_Event& e) {
    const bool alt = e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP
                         ? e.key.key == SDLK_LALT || e.key.key == SDLK_RALT
                         : false;
    // An Alt pressed within 300 ms of the focus coming back came with the focus.
    constexpr Uint64 kFocusSettleNs = 300'000'000;

    // A click ends an Alt alone, a press starts one, its release opens or closes the menu.
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        s.alt_alone = false;  // Alt-drag navigation is not an Alt-only menu toggle.
    } else if (e.type == SDL_EVENT_KEY_DOWN) {
        s.alt_alone = alt && e.key.timestamp - s.focus_ns > kFocusSettleNs;
    } else if (e.type == SDL_EVENT_KEY_UP && alt && s.alt_alone) {
        s.alt_alone = false;
        toggle_menu();
    }
}

// Returns whether the menu's key (or Alt alone, with no key set) takes `e`, opening or closing the
// menu.
bool menu_toggle_key_event(const SDL_Event& e) {
    // Alt+Tab: the system takes the Tab, and SDL reports the Alt still held when the window has
    // the focus again. An Alt that comes with the focus is not one by itself.
    if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED || e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        s.alt_alone = false;
        s.focus_ns = e.window.timestamp;
    }

    const SDL_Scancode key = menu_bar_scancode();

    // Freecam owns Alt for mouse look instead of opening the menu.
    if (s.camera_tools.enabled) {
        s.alt_alone = false;
    }

    // With no menu key set, Alt alone works the menu; otherwise the menu's key does.
    if (key == SDL_SCANCODE_UNKNOWN && !s.camera_tools.enabled) {
        alt_alone_event(e);
    } else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == key
               && (e.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT)) == 0) {
        // The menu's own key, without Ctrl or Alt, which other shortcuts use.
        toggle_menu();
        return true;
    }

    return false;
}

// Returns whether the menu's keys and captures take `e`; they exist only where the window's menu
// does.
bool menu_keys_event(const SDL_Event& e) {
    // No window menu: no menu keys.
    if (!menu_window_possible()) {
        return false;
    }

    // The captures first (the menu's button, the Keyboard and mouse panel's key, button or wheel,
    // a shortcut, the menu's key), then the menu's key itself.
    return menu_button_capture_event(e) || keyboard_mouse_capture_event(e)
           || shortcut_capture_event(e) || menu_key_capture_event(e) || menu_toggle_key_event(e);
}

// Returns whether the menu's controller button takes `e`, and notes whose buttons the menu names.
// The menu's controller button (menu_bar_button), on a desktop and a touch screen alike, while the
// game's window has the focus. Not "...": a running Steam client opens its own panel on it.
// Start+Select, the default, opens the menu from the game's pad (menu_pad_chord) and closes it
// here: the second of the pair pressed while the first is held, on one controller. A press from
// before the menu opened is the one that opened it: the pad can be read before its event comes
// (responsive_controls reads it again right before a tick).
bool menu_pad_event(const SDL_Event& e) {
    MenuMotion& m = s.menu_motion;

    // Start or Select pressed while the menu is open, with nothing capturing the pad.
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && s.menu_open && menu_bar_chord()
        && e.gbutton.timestamp > s.menu_opened_ns
        && (e.gbutton.button == SDL_GAMEPAD_BUTTON_START
            || e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK)
        && SDL_GetKeyboardFocus() != nullptr && !s.pad_locked && !controls_capturing()) {
        SDL_Gamepad* pad = SDL_GetGamepadFromID(e.gbutton.which);

        // The other button of the pair.
        const SDL_GamepadButton other = e.gbutton.button == SDL_GAMEPAD_BUTTON_START
                                            ? SDL_GAMEPAD_BUTTON_BACK
                                            : SDL_GAMEPAD_BUTTON_START;

        // Both of the pair held on this controller close the menu.
        if (pad != nullptr && SDL_GetGamepadButton(pad, other)) {
            m.pad = true;
            toggle_menu();
            return true;
        }
    }

    // A single menu button set by the player opens and closes the menu by itself.
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && SDL_GetKeyboardFocus() != nullptr
        && menu_bar_button() != SDL_GAMEPAD_BUTTON_INVALID && e.gbutton.button == menu_bar_button()
        && !s.pad_locked && !controls_capturing()) {
        m.pad = true;
        toggle_menu();
        return true;
    }

    // Whose buttons the menu names at its foot: the controller's, or the keyboard's. Watched
    // while it is shut too, so a menu opened from a controller names the controller's.
    // A stick counts past 16000 of SDL's 32767, about half way, so a drifting stick does not.
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN
        || (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && std::abs(e.gaxis.value) > 16000)) {
        m.pad = true;
    } else if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN
               || (e.type == SDL_EVENT_MOUSE_WHEEL && e.wheel.which != SDL_TOUCH_MOUSEID)) {
        // A key, a click or a real wheel's turn (photo mode zooms with it): the keyboard's.
        m.pad = false;
    }

    return false;
}

// Returns whether the shortcuts for photo mode, a diagnostics recording or the panel take the
// fresh press `key`.
bool panel_shortcut_event(const SDL_KeyboardEvent& key) {
    using shortcuts::hit;
    using SId = shortcuts::Id;

    // Photo mode's key starts it, or ends it when it is on, as Esc does.
    if (hit(SId::PhotoMode, key)) {
        // A mod may have turned the entry off; the key is taken either way.
        if (s.photo.on) {
            leave_photo_mode();
        } else if (!option_off(menu::Id::PhotoMode)) {
            enter_photo_mode();
        }

        return true;
    }

    // Starts or stops a diagnostics recording.
    if (hit(SId::RecordDiagnostics, key)) {
        // A mod may have turned the entry off; the key is taken either way.
        if (!option_off(menu::Id::RecordGameplay)) {
            toggle_capture(false);
        }

        return true;
    }

    // Shows or hides the panel; a show asked for at the start is then done with.
    if (hit(SId::StatsPanel, key)) {
        // A mod may have turned the entry off; the key is taken either way.
        if (option_off(menu::Id::DebugOverlay)) {
            return true;
        }

        set_visible(!s.visible);
        s.wanted = false;
        return true;
    }

    return false;
}

// Returns whether the shortcuts for pause, step and speed take the fresh press `key`. They work
// with the panel hidden, and say so in the picture (status_badge). Their keys are the player's
// (Controls, Shortcuts).
bool pace_shortcut_event(const SDL_KeyboardEvent& key) {
    using shortcuts::hit;
    using SId = shortcuts::Id;

    // Pause keeps the game paused, or lets it run again.
    if (hit(SId::Pause, key)) {
        // A mod may have turned the entry off; the key is taken either way.
        if (!option_off(menu::Id::KeepPaused)) {
            s.paused = !s.paused;
            s.held_frames = 0;
        }

        return true;
    }

    // A step pauses the game and lets one tick through.
    if (hit(SId::StepTick, key)) {
        // A mod may have turned the entry off; the key is taken either way.
        if (!option_off(menu::Id::StepTick)) {
            s.paused = true;
            s.step = true;
        }

        return true;
    }

    // Slower doubles the stretch, to 16 at most (a sixteenth of the speed).
    if (hit(SId::Slower, key)) {
        // A mod may have turned the entry off; the key is taken either way.
        if (!option_off(menu::Id::Speed)) {
            s.stretch = std::min(s.stretch * 2.0, 16.0);
        }

        return true;
    }

    // Faster halves the stretch, back to full speed at most.
    if (hit(SId::Faster, key)) {
        // A mod may have turned the entry off; the key is taken either way.
        if (!option_off(menu::Id::Speed)) {
            s.stretch = std::max(s.stretch / 2.0, 1.0);
        }

        return true;
    }

    return false;
}

// Returns whether the screenshot shortcut or a key the port sends itself takes the fresh press
// `key`.
bool port_key_event(const SDL_KeyboardEvent& key) {
    // The window is written once this frame is drawn.
    if (shortcuts::hit(shortcuts::Id::Screenshot, key)) {
        // A mod may have turned the entry off; the key is taken either way.
        if (!option_off(menu::Id::Screenshot)) {
            s.shot_tick = s.tick;
        }

        return true;
    }

    // Keys the port sends itself, not the player's shortcuts.
    switch (key.key) {
        // The menu, open at its Controls tab (debug/menu_controls.cpp).
        case SDLK_F13:
            // Where there is no window menu the key is taken and does nothing.
            if (menu_window_possible()) {
                s.menu_want_tab = static_cast<int>(menu::Tab::Controls);
                set_menu(true);
            }

            return true;
        // Any other key goes on.
        default:
            return false;
    }
}

// Returns whether the overlay keeps `e`, passed to ImGui, from the game: what ImGui wants, and
// what an open tool keeps.
bool overlay_keeps(const SDL_Event& e) {
    // ImGui gets the wheel in notches, a touchpad's fine moves scaled down to them; the game
    // keeps SDL's own values.
    if (e.type == SDL_EVENT_MOUSE_WHEEL) {
        SDL_Event notches = e;

        s.wheel_steps.to_notches(notches.wheel.x, notches.wheel.y, e.wheel.timestamp);
        ImGui_ImplSDL3_ProcessEvent(&notches);
    } else {
        ImGui_ImplSDL3_ProcessEvent(&e);
    }

    const ImGuiIO& io = ImGui::GetIO();

    // While the desktop's menu is open the keyboard and the controller are its own (the game waits
    // under it); the port's function keys still reach the window, as the menu presses some.
    if (menu_window_possible() && s.menu_open) {
        // A key other than F1 to F24 stays with the menu.
        if (e.type == SDL_EVENT_KEY_DOWN && !(e.key.key >= SDLK_F1 && e.key.key <= SDLK_F24)) {
            return true;
        }

        // Controller input stays with the menu.
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
            return true;
        }
    }

    // Photo mode keeps presses, the wheel and the mouse's motion from the game, which would act
    // on them once it runs again; releases go on, so nothing stays held.
    if (s.photo.on && !s.menu_open) {
        // Presses and motion are kept.
        switch (e.type) {
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_TEXT_INPUT:
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_WHEEL:
            case SDL_EVENT_MOUSE_MOTION:
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                return true;
            // Releases and the rest go on.
            default:
                return false;
        }
    }

    // What ImGui wants, and what an open tool keeps, stays with the overlay.
    switch (e.type) {
        // The mouse over an overlay window, and the picker's left clicks.
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_MOUSE_MOTION:
            return io.WantCaptureMouse
                   || (picker_enabled()
                       && (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN
                           || e.type == SDL_EVENT_MOUSE_BUTTON_UP)
                       && e.button.button == SDL_BUTTON_LEFT);
        // Typing into a field, and the keys of the object viewer and the review.
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
        case SDL_EVENT_TEXT_INPUT:
            return io.WantTextInput
                   || ((s.object_viewer.open || s.meat_proxy_review) && io.WantCaptureKeyboard);
        // Anything else is the game's.
        default:
            return false;
    }
}

}  // namespace

bool event(const SDL_Event& e) {
    configure();
    release_scripted_pointer(e);

    if (chat_event(e)) {
        return true;
    }

    // A press awaited for a binding (the Controls tab) takes the controllers and the keyboard.
    if (binding_capture_event(e)) {
        return true;
    }

    // A click on a notification is the card's (a finger's tap: drawer_event).
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT
        && e.button.which != SDL_TOUCH_MOUSEID && s.initialised && !s.menu_open
        && press_notification(ImVec2(e.button.x, e.button.y))) {
        return true;
    }

    // Where there is a drawer, it sees the events before the menus.
    if (drawer_possible() && drawer_event(e)) {
        return true;
    }

    // The menu's keys and captures, then its controller button.
    if (menu_keys_event(e) || menu_pad_event(e)) {
        return true;
    }

    // Escape closes the desktop's menu, as B does (menu_window).
    if (menu_window_possible() && s.menu_open && e.type == SDL_EVENT_KEY_DOWN
        && e.key.key == SDLK_ESCAPE) {
        set_menu(false);
        return true;
    }

    // Photo mode's keys, buttons and mouse while the menu is shut (debug/photo_mode.cpp).
    if (s.photo.on && !s.menu_open && (photo_gallery_event(e) || photo_mode_event(e))) {
        return true;
    }

    // The port's shortcuts, on a fresh press; a held key's repeats do not count.
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat
        && (panel_shortcut_event(e.key) || pace_shortcut_event(e.key) || port_key_event(e.key))) {
        return true;
    }

    // With nothing of the overlay out, or no ImGui yet, the event is the game's.
    if (!(visible() || s.object_viewer.open || picker_enabled() || s.menu_open || s.photo.on)
        || !s.initialised) {
        return false;
    }

    return overlay_keeps(e);
}

namespace {

// Does what the environment asked for at tick `tick_number`, each once: the panel shown at the start,
// the menu opened (OPENRAC_MENU), the game paused.
void scripted_at(std::uint64_t tick_number) {
    // A show asked for at the start happens at the first tick.
    if (s.wanted && !s.visible) {
        s.wanted = false;
        set_visible(true);
    }

    // OPENRAC_MENU's tick opens the menu, once.
    if (s.menu_open_at >= 0 && tick_number >= static_cast<std::uint64_t>(s.menu_open_at)) {
        s.menu_open_at = -1;
        set_menu(true);
    }

    // OPENRAC_PAUSE_AT pauses the game at its tick, once.
    if (s.pause_at >= 0 && tick_number == static_cast<std::uint64_t>(s.pause_at)) {
        s.paused = true;
        s.pause_at = -1;
        log::info("debug overlay: paused at tick {}", tick_number);
    }
}

// Sends tick `t`'s counts to the stats, and keeps what a screenshot, a capture and photo mode
// read of it.
void gauge_tick(const Tick& t) {
    // A tick with no game state counts no mobys.
    stats::gauge("mobys", t.state != nullptr ? static_cast<double>(t.state->mobys.size()) : 0.0);
    stats::gauge("mobys_drawn", static_cast<double>(t.mobys_drawn));
    stats::gauge("ui_quads", static_cast<double>(t.ui_quads));
    stats::gauge("effect_quads", static_cast<double>(t.effect_quads));
    stats::gauge("packet_bytes", static_cast<double>(t.packet_bytes));
    stats::gauge("level", static_cast<double>(t.level));
    s.tick = t.tick;  // a screenshot is named after it, with the panel shown or not
    s.game = t.game;  // and a performance capture's report says where it was
    s.level = t.level;
    s.draws = t.draws;  // and photo mode whether the tick drew a level's world
}

}  // namespace

void tick(const Tick& t) {
    configure();
    scripted_at(t.tick);
    gauge_tick(t);

    // The panel's copies are kept only while it shows.
    if (!s.visible) {
        return;
    }

    s.game = t.game;
    s.ram = t.ram;
    s.level = t.level;

    // A tick with no state keeps the last one.
    if (t.state != nullptr) {
        s.state = *t.state;
    }

    s.tick = t.tick;
    s.counts = t;

    // The inspector follows the hero, while there is one (none on a loading screen).
    if (s.follow_hero) {
        // With no hero the selection stays as it is.
        if (const host::LiveMoby* h = hero()) {
            s.selected = h->address;
        }
    }
}

void begin(bool first, bool held, float alpha, std::uint64_t tick_number) {
    // Scripted keys run on the tick's own picture and on each held one; a new tick counts again.
    if ((!s.script.empty() || !s.script_file.empty()) && (first || held)) {
        s.held_pictures = held ? s.held_pictures + 1 : 0;
        run_script(tick_number, s.held_pictures);

        // The window is there by the first picture.
        if (platform::Input* device = input()) {
            device->set_scripted();
        }
    }

    // The tick's own picture goes into the frame the tick opened; any other opens its own.
    if (first) {
        // The tick's frame was opened where the tick ended (main.cpp); what came since read the
        // scene from the game's memory.
        stats::set_frame(tick_number, alpha);
        stats::lap("scene");
    } else {
        stats::begin_frame(
            held ? stats::FrameKind::Held : stats::FrameKind::Between, tick_number, alpha
        );
    }
}

void before_render(renderer::Renderer* renderer, std::uint64_t frame) {
    // OPENRAC_HIDE_PASSES_EVERY=N: the passes are hidden in every other N frames only, so a place
    // the hero is held at is shot with them and without them in one run (port/tools/regress/
    // survey.py). `frame` is the tick's window frame, the trace's and OPENRAC_SHOT's number.
    static const auto every = static_cast<std::uint64_t>(
        std::max<std::int64_t>(0, env::integer(env::Var::HidePassesEvery, 0))
    );

    // The passes OPENRAC_HIDE_PASSES names are turned off, in odd runs of `every` frames if set.
    if (renderer != nullptr && !s.hidden.empty()) {
        const bool hide = every == 0 || (frame / every) % 2 == 1;

        // Only the named passes change.
        for (const auto& r : renderer->renderers()) {
            // A pass not named keeps its state.
            if (s.hidden.contains(r->name())) {
                r->enabled = !hide;
            }
        }
    }

    // Photo mode hides the game's HUD; it comes back once photo mode no longer does, unless the
    // developer's switches hide it too.
    if (renderer != nullptr && (photo_hides_hud() || s.photo.hud_off)) {
        s.photo.hud_off = photo_hides_hud();

        // The HUD pass is found by name.
        for (const auto& r : renderer->renderers()) {
            // A HUD the developer hid stays hidden.
            if (r->name() == "hud" && !s.hidden.contains("hud")) {
                r->enabled = !s.photo.hud_off;
            }
        }
    }

    // Wireframe shows only with the panel; draw_prepared sets fill back after the frame.
    if (s.wireframe && s.visible) {
        renderer::gpu::set_wireframe(true);
        s.wireframe_set = true;
    }

    stats::lap("prepare");
}

namespace {

// Starts ImGui's frame, drawn at `scale`: the processor's load, the navigation and cursor flags, the
// clock, the gamepads and the scripted pointer.
void begin_ui_frame(float scale) {
    // The processor's load, each half second.
    if (const stats::Frame* f = stats::history(0);
        s.visible && f != nullptr && f->start_s - s.cpu_wall >= 0.5) {
        const double seconds = stats::process_cpu_seconds();

        // The first sample has nothing before it to compare.
        s.cpu_load = s.cpu_wall > 0.0 ? (seconds - s.cpu_seconds) / (f->start_s - s.cpu_wall) : 0.0;
        s.cpu_seconds = seconds;
        s.cpu_wall = f->start_s;
    }

    {
        // A gamepad and the keyboard move through the menu's rows while it is open (and on a
        // touch screen through the panel while the game stands still under it); they are the
        // game's otherwise. The d-pad comes as the arrow keys (feed_gamepads), so both flags.
        ImGuiIO& io = ImGui::GetIO();
        const bool moves = s.menu_open || (drawer_possible() && s.visible && s.paused);
        constexpr ImGuiConfigFlags kNav =
            ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;
        io.ConfigFlags = moves ? io.ConfigFlags | kNav : io.ConfigFlags & ~kNav;
        // The pointer hidden over the game (frontend's apply_mouse_capture): ImGui's backend
        // must not show it again while it draws only notifications.
        io.ConfigFlags = wants_cursor() ? io.ConfigFlags & ~ImGuiConfigFlags_NoMouseCursorChange
                                        : io.ConfigFlags | ImGuiConfigFlags_NoMouseCursorChange;
    }
    follow_scale(scale);
    ImGui_ImplSDL3_NewFrame();

    // After frames it skipped, ImGui's clock holds the whole gap: a menu opening then would end
    // in one frame. It starts again from one frame's time.
    if (!s.drew_last_frame) {
        // One frame at 60 frames a second.
        ImGui::GetIO().DeltaTime = std::min(ImGui::GetIO().DeltaTime, 1.0f / 60.0f);
    }

    s.drew_last_frame = true;
    feed_gamepads();
    refresh_scripted_pointer();
    ImGui::NewFrame();
}

// Draws the panel and its inspector and memory viewer, while the panel is shown.
void draw_panel(const Shown& shown) {
    // The inspector and memory viewer go with the panel.
    if (s.visible) {
        panel(shown);
        inspector_window();
        memory_viewer_window();
    }
}

// Draws ImGui's draw data into the bound frame buffer, then resets the bind counters.
void render_ui(const ImDrawData* data) {
    // The overlay needs no depth. Adreno could not draw it with the default depth image at 2x MSAA.
    vk::default_framebuffer_depth(false);
    renderer::ui::imgui_draw::render(data);
    // The game's frames need the depth image back.
    vk::default_framebuffer_depth(true);
    renderer::gpu::stats::reset_binds();
}

}  // namespace

std::shared_ptr<const ImDrawData> prepare(const Shown& shown) {
    // These tools require the current picture, scene geometry, a readback, or live GPU work.
    if (!s.visible || !s.initialised || shown.window == nullptr || shown.window_width <= 0
        || shown.window_height <= 0 || s.menu_open || s.menu_at > 0.0f || s.shot_when_shut
        || s.touch_editing || drawer_possible() || s.enhanced_settings || s.material_settings
        || s.meat_proxy_review || s.object_viewer.open || picker_enabled() || s.labels
        || s.selected != 0 || s.shot_tick || s.shot_every > 0 || capture_busy()
        || !program::control::take_shot().empty() || photo_mode_busy()) {
        return {};
    }

    const stats::Scope scope("overlay");

    s.window = shown.window;
    begin_ui_frame(window_ui_scale(shown.window));
    controls_frame();
    draw_panel(shown);
    menu_sounds_frame();
    status_notifications();

    // A screenshot shows no notifications.
    if (!s.shot_tick) {
        draw_notifications();
    }

    ImGui::Render();

    // The panel uses the overlay's font atlas, which stays live until the queued frame is drained.
    return renderer::ui::imgui_draw::copy_draw_data(*ImGui::GetDrawData());
}

void draw_prepared(const ImDrawData* data) {
    // The game's wireframe is undone before the panel is drawn.
    if (s.wireframe_set) {
        renderer::gpu::set_wireframe(false);
        s.wireframe_set = false;
    }

    renderer::gpu::set_target(
        0,
        {.width = static_cast<int>(data->DisplaySize.x * data->FramebufferScale.x),
         .height = static_cast<int>(data->DisplaySize.y * data->FramebufferScale.y)}
    );
    render_ui(data);
}

bool prepared_screenshot_pending() {
    return s.shot_tick.has_value();
}

void finish_prepared_screenshot(const Shown& shown) {
    // Nothing to write unless a screenshot is asked for.
    if (s.shot_tick) {
        const bool photo = s.photo.on;

        // Photo mode's photo in its file type; a plain screenshot is a PNG.
        const frontend::photo_output::Format& format =
            photo ? photo_format() : frontend::photo_output::kFormats[0];
        const std::string path = shot_name(*s.shot_tick, shown.enhanced_graphics, format.extension);
        const std::vector<png_text::Entry> details = std::exchange(s.photo.details, {});

        const bool saved = write_window(
            path,
            shown.window_width,
            shown.window_height,
            {
                .crop = std::exchange(s.shot_crop, {}),
                // write_window calls this with the written pixels, on this thread.
                .written =
                    [&](int w, int h, std::span<const std::uint8_t> rgba) {
                        // Photo mode shows it as its last photo.
                        if (photo) {
                            photo_gallery_taken(path, w, h, rgba);
                        }
                    },
                .text = details,
                .file = format.file,
            }
        );

        // Photo mode's own print says a photo was saved; a failure is still told.
        if (!photo || !saved) {
            // A saved shot names its file for 3 seconds; a failure gives the whole path, for 8.
            notify({
                .title = saved ? "Screenshot saved" : "The screenshot could not be saved",
                .text = saved ? path.substr(path.find_last_of("/\\") + 1) : path,
                .where = saved ? program::kFilesHint : std::string(),
                .tone = saved ? Tone::Done : Tone::Error,
                .seconds = saved ? 3.0 : 8.0,
            });
        }

        s.shot_tick.reset();
    }
}

bool needs_present(SDL_Window* window, const ImDrawData* prepared) {
    s.window = window;
    update_chat();
    const bool capture = capture_busy() || s.shot_tick || !program::control::take_shot().empty();

    const bool scene_tools = s.enhanced_settings || s.material_settings || s.meat_proxy_review
                             || s.object_viewer.open || picker_enabled() || s.labels
                             || s.selected != 0;
    const bool menu = s.menu_open || s.menu_at > 0.0f || s.shot_when_shut || s.touch_editing;

    // With a panel prepared, only tools that need this frame's picture or input want more.
    if (prepared) {
        return capture || scene_tools || menu || s.shot_every > 0;
    }

    const bool badge = s.paused || s.stretch != 1.0 || notifications_pending()
                       || !mods::play_notice().empty() || mods::mod_cards_pending();
    const bool wanted =
        visible() || picker_enabled() || badge || menu || capture || photo_mode_busy();

    // A frame not drawn makes the next one restart ImGui's clock (begin_ui_frame).
    if (!wanted) {
        s.drew_last_frame = false;
    }

    return wanted;
}

namespace {

// Draws the overlay's windows and tools into ImGui's frame: photo mode's look under them, the
// settings windows, the panel and its marks, the menus, photo mode and the notifications.
void draw_windows(const Shown& shown) {
    // Photo mode's look goes on the game's picture, under everything the port draws.
    photo_mode_look(shown);
    begin_ui_frame(window_ui_scale(shown.window));
#ifdef OPENRAC_VOICE
    voice_menu_tick();
#endif
    enhanced_settings_window(shown);
    meat_proxy_review_window(shown);
    material_settings_window(shown);
    controls_frame();
    draw_panel(shown);

    // The marks on the picture go with the panel.
    if (s.visible) {
        picture_marks(shown);
    }

    // A touch screen has the drawer in place of the window's menus.
    if (drawer_possible()) {
        drawer(shown);
    } else {
        menu_window(shown);
    }

    menu_sounds_frame();

    // The bar that resizes the on-screen pad, while it is edited.
    if (s.touch_editing) {
        touch_edit_bar();
    }

    picker_overlay(shown);
    object_viewer_window(shown);
    photo_mode_frame(shown);
    photo_gallery_frame(shown);
    status_notifications();
}

// Returns the name of the window's picture OPENRAC_OVERLAY_SHOT asks for this frame, or an empty
// name when it asks for none; `tick_frame`: the frame shows a tick of its own.
std::string overlay_shot_name(const Shown& shown, bool tick_frame) {
    std::string name;

    // OPENRAC_OVERLAY_SHOT writes the window every N ticks, 10000 shots at most.
    if (s.shot_every > 0 && tick_frame && s.tick % s.shot_every == 0 && s.tick >= s.shot_from
        && s.shots < 10000) {
        // Once a tick; and once more while paused, a few pictures in ("_held").
        // No tick written yet.
        static std::uint64_t written = ~0ull;
        static int held = 0;

        held = s.paused ? held + 1 : 0;

        // The held shot is the fifth picture of a pause; its name and an enhanced one's say so.
        if (written != s.tick || held == 5) {
            written = s.tick;
            name = std::format(
                "{}{}{}{}.png",
                s.shot_prefix,
                s.tick,
                held == 5 ? "_held" : "",
                shown.enhanced_graphics ? "_enhanced" : ""
            );
            s.shots++;
        }
    }

    return name;
}

// Writes the window to `shot` on a thread of its own, and tells the control when the shot is its
// picture (`control_shot`).
void write_shot(const Shown& shown, const std::string& shot, bool control_shot) {
    // A shot asked for this frame is written on a thread of its own.
    if (!shot.empty()) {
        s.message = "window written to " + shot;
        scene::write_png_later(
            shot,
            shown.window_width,
            shown.window_height,
            read_window(shown.window_width, shown.window_height),
            s.message
        );

        // The control is told whether the window had a picture to write.
        if (control_shot) {
            program::control::shot_taken(shown.window_width > 0 && shown.window_height > 0);
        }
    }
}

// Finishes photo mode's work of the frame: a long exposure's frame gathered, a large photo
// written, a failed write told.
void finish_photos(const Shown& shown) {
    // A long exposure: each frame added up; once its ticks are run and the last has glided in,
    // the average is the photo.
    if (s.photo.exposing) {
        gather_exposure(shown);
    }

    // Photo mode's large photo, back from the render worker: written on a thread of its own.
    if (std::optional<PhotoCapture> capture = take_photo_capture()) {
        write_photo_later(
            s.tick,
            shown.enhanced_graphics,
            capture->width,
            capture->height,
            std::move(capture->rgba)
        );
        s.photo.shot_frame = {};
        s.photo.shot_frames = 0;
    }

    // A photo the writer could not write.
    if (g_photo_write_failures.exchange(0) > 0) {
        notify({
            .title = "The photo could not be saved",
            .where = program::kFilesHint,
            .tone = Tone::Error,
            .seconds = 8.0,
        });
    }
}

}  // namespace

void draw(const Shown& shown) {
    // The game's wireframe is undone, on the graphics owner, before the overlay draws.
    if (s.wireframe_set) {
        run_graphics([] { renderer::gpu::set_wireframe(false); });
        s.wireframe_set = false;
    }

    stats::lap("present");

    // Nothing to draw, no window, or no ImGui: the next drawn frame restarts ImGui's clock.
    if (!needs_present(shown.window, nullptr) || shown.window == nullptr
        || !initialise(shown.window)) {
        s.drew_last_frame = false;
        return;
    }

    const stats::Scope scope("overlay");

    capture_frame(shown);
    // run_graphics binds the window's frame buffer on the graphics owner before it returns.
    run_graphics([&] {
        renderer::gpu::set_target(0, {.width = shown.window_width, .height = shown.window_height});
    });
    const bool studio_was_open = s.material_settings;
    draw_windows(shown);

    const stats::Frame* last = stats::history(0);
    const bool tick_frame = last == nullptr || last->kind != stats::FrameKind::Between;
    std::string scripted_shot = overlay_shot_name(shown, tick_frame);

    // --control's picture (program/control.h): the window as the player sees it, subtitles and
    // the mods' drawing included, once.
    bool control_shot = false;

    // It waits for a tick's frame with no scripted shot of its own.
    if (scripted_shot.empty() && tick_frame) {
        scripted_shot = program::control::take_shot();
        control_shot = !scripted_shot.empty();
    }

    // Nothing over a photo or a long exposure's frames.
    if (!s.shot_tick && !s.photo.exposing && scripted_shot.empty()) {
        draw_notifications();
    }

    ImGui::Render();
    // run_graphics draws ImGui's frame on the graphics owner before it returns.
    run_graphics([close_studio = studio_was_open && !s.material_settings] {
        render_ui(ImGui::GetDrawData());
        // The closing frame can still reference the Studio's preview texture.
        if (close_studio) {
            release_material_preview();
        }
    });

    write_shot(shown, scripted_shot, control_shot);
    finish_photos(shown);
    finish_prepared_screenshot(shown);
}

void draw_compile_screen(const Shown& shown, const CompileScreen& screen) {
    run_graphics([&] {
        renderer::gpu::set_target(0, {.width = shown.window_width, .height = shown.window_height});
        renderer::gpu::clear({.colour = {{0.0f, 0.0f, 0.0f, 1.0f}}});
    });

    // No window or no ImGui: the window stays black.
    if (shown.window == nullptr || !initialise(shown.window)) {
        return;
    }

    begin_ui_frame(window_screen_scale(shown.window));
    compile_screen(screen, shown.window);
    ImGui::Render();
    run_graphics([] { render_ui(ImGui::GetDrawData()); });

    // OPENRAC_OVERLAY_SHOT writes it too, each tenth of it once.
    if (s.shot_every > 0) {
        static int written = -1;
        const int tenth = static_cast<int>(screen.done * 10.0f);

        // A share not written yet, once the screen is out of black.
        if (tenth != written && screen.light >= 1.0f) {
            written = tenth;
            write_shot(shown, std::format("{}compile_{}.png", s.shot_prefix, tenth), false);
        }
    }
}

void pad(std::uint16_t buttons, const std::uint8_t analog[4]) {
    s.buttons = buttons;
    // The four stick bytes: right then left stick.
    std::memcpy(s.analog, analog, 4);
}

namespace {

// Returns whether photo mode holds the game this frame: as long as it is on, no scripted resume;
// only Live, its Next tick and its slow motion let ticks through, a step or a slow tick shown as a
// glide.
bool photo_holding() {
    // The last tick still gliding: the next waits.
    if (step_gliding()) {
        return true;
    }

    // A long exposure: its ticks one after another, each a quarter of the game's pace.
    if (photo_exposure_tick()) {
        // Four frames of a 60 a second game for each tick (assumed: the game's pace is 60).
        start_step_glide(4.0 / 60.0, true);
        return false;
    }

    // Its ticks all run: the game waits while its last frame is gathered (draw()).
    if (s.photo.exposing) {
        return true;
    }

    // Live: the game runs as it does without photo mode, each tick at its pace.
    if (photo_live()) {
        stop_step_glide();
        return false;
    }

    // Next tick: one smooth step.
    if (s.step) {
        s.step = false;
        start_step_glide(step_glide::kStepSeconds, false);
        return false;
    }

    // Slow motion: tick after tick, each glide joining the next.
    if (const std::optional<double> seconds = photo_slow_seconds()) {
        start_step_glide(*seconds, true);
        return false;
    }

    return true;
}

}  // namespace

bool holding() {
    // The other players' game goes on, so an online match never stops or slows down here.
    if (online_match()) {
        leave_photo_mode();
        stop_step_glide();
        s.step = false;
        s.stretch = 1.0;

        // The menu keeps its own mark until it closes, and then nothing is paused.
        s.keep_paused = false;
        s.paused = s.menu_open || s.touch_editing;
        return false;
    }

    // Photo mode holds the game for as long as it is on, no scripted resume; only Live, its Next
    // tick and its slow motion let ticks through, a step or a slow tick shown as a glide.
    if (s.photo.on) {
        return photo_holding();
    }

    // Running: a glide left from a step or from photo mode ends, and ticks show at their pace.
    if (!s.paused) {
        stop_step_glide();
        return false;
    }

    // Step one tick, shown as a glide (shared with photo mode); a step waits for the last glide.
    if (s.step) {
        // The last step still gliding.
        if (step_gliding()) {
            return true;
        }

        s.step = false;
        start_step_glide(step_glide::kStepSeconds, false);
        return false;
    }

    // OPENRAC_PAUSE_AT's FRAMES: the pause ends by itself after that many pictures.
    if (s.held_frames > 0) {
        --s.held_frames;

        // The last of those pictures resumes the game.
        if (s.held_frames == 0) {
            s.paused = false;
            log::info("debug overlay: resumed");
            return false;
        }
    }

    return true;
}

double tick_stretch() {
    configure();
    return s.stretch;
}

bool take_settings_changed() {
    return std::exchange(s.settings_changed, false);
}

void release() {
    release_object_viewer();
    renderer::ui::backdrop_blur::release();
    renderer::ui::photo_look::release();
    photo_gallery_release();
    release_material_preview();
    renderer::ui::menu_icons::release();

    // ImGui exists only once the overlay was first shown.
    if (s.initialised) {
        renderer::ui::imgui_draw::shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        s.initialised = false;
    }
}

}  // namespace openrac::frontend::debug_overlay
