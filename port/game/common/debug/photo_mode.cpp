// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode: the game held still and the freecam given to the player to frame a picture, with a
// small bar of settings at the foot of the screen (docs/port/PHOTO_MODE.md). Nothing here writes
// the game's memory: the game stays held (s.paused) for as long as photo mode is on, and the
// camera, its lens and the hidden HUD change only what the renderer draws.
#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <string>

#include "debug/menu_ui.h"
#include "debug/overlay.h"
#include "frontend.h"
#include "openrac/game_host.h"
#include "platform/input.h"

namespace openrac::frontend::debug_overlay {

namespace {

// What the controllers and the keyboard hold now reaches the game only once let go: the key that
// started or ended photo mode, and a stick or key still held then, do not play.
void hold_back_input() {
    // No input yet (a test, the first frame): nothing is held.
    if (platform::Input* input = frontend::input()) {
        input->hold_back_held();
    }
}

constexpr float kChest = 1.0f;         // game units above the hero's feet the orbit turns round
constexpr float kNearLimit = 6.0f;     // game units: Limit "Near"
constexpr float kFarLimit = 20.0f;     // game units: Limit "Far"
constexpr float kMinFov = 10.0f;       // degrees across, the narrowest lens
constexpr float kMaxFov = 120.0f;      // degrees across, the widest lens
constexpr float kFovStep = 2.0f;       // degrees for a wheel notch or an up or down press
constexpr float kMaxRoll = 45.0f;      // degrees either way
constexpr float kRollStep = 1.0f;      // degrees for an up or down press
constexpr float kRollRate = 30.0f;     // degrees a second while Z or C is held
constexpr float kPinchUnits = 0.02f;   // game units the eye moves for a pixel of pinch
constexpr float kTouchLook = 1.5f;     // look pixels for a pixel a finger drags
constexpr double kHintSeconds = 3.0;   // the hint with the bar hidden, before it fades
constexpr double kHintFade = 0.5;      // seconds it fades over
constexpr float kTrackWidth = 120.0f;  // dp: the slider of the picked chip

// The fly speeds of the Speed chip: game units a second.
constexpr float kSpeeds[] = {4.0f, 10.0f, 25.0f};
constexpr const char* kSpeedNames[] = {"Slow", "Normal", "Fast"};
constexpr const char* kLimitNames[] = {"Near", "Far", "Off"};

// The bar's chips, in their order.
enum Chip : int {
    kMode,
    kFov,
    kRoll,
    kSpeed,
    kLimit,
    kWalls,
    kGrid,
    kReset,
    kChipCount
};

// The line above the bar for the picked chip.
constexpr const char* kTips[kChipCount] = {
    "Orbit turns round Ratchet; Free fly goes anywhere near him",
    "How wide the lens sees. The wheel changes it too",
    "Tilts the picture. Z and C turn it too",
    "How fast the camera moves",
    "How far the camera may go from Ratchet",
    "Keeps the camera out of the level's walls",
    "Lines that split the picture in thirds, to place what matters",
    "Puts the camera back where the game's was",
};

float degrees(float radians) {
    return radians * 180.0f / std::numbers::pi_v<float>;
}

float radians(float degrees) {
    return degrees * std::numbers::pi_v<float> / 180.0f;
}

// The lens's field across in degrees: the game's own lens (its last tick's), narrowed by the zoom.
float lens_fov() {
    return degrees(2.0f * std::atan(s.state.tan_half_fov_x / s.photo.zoom));
}

// Sets the zoom so the lens sees `fov` degrees across.
void set_fov(float fov) {
    fov = std::clamp(fov, kMinFov, kMaxFov);
    s.photo.zoom = s.state.tan_half_fov_x / std::tan(radians(fov) * 0.5f);
}

void step_roll(float by) {
    s.photo.roll = std::clamp(s.photo.roll + by, -kMaxRoll, kMaxRoll);
}

// Moves chip `chip` on by `by` (-1 back, 1 on): a choice to its next value, a slider by a step.
void step_chip(int chip, int by) {
    // Each chip moves its own setting.
    switch (chip) {
        case kMode:
            s.photo.orbit = !s.photo.orbit;
            break;
        case kFov:
            set_fov(lens_fov() - static_cast<float>(by) * kFovStep);
            break;
        case kRoll:
            step_roll(static_cast<float>(by) * kRollStep);
            break;
        case kSpeed:
            s.photo.speed = std::clamp(s.photo.speed + by, 0, 2);
            break;
        case kLimit:
            s.photo.limit = (s.photo.limit + 3 + by) % 3;  // three choices, round
            break;
        case kWalls:
            s.photo.walls = !s.photo.walls;
            break;
        case kGrid:
            s.photo.grid = !s.photo.grid;
            break;
        case kReset:
            s.camera_reset = true;
            s.photo.zoom = 1.0f;
            s.photo.roll = 0.0f;
            ++s.photo.serial;  // aims the camera at Ratchet again
            break;
        default:
            break;
    }
}

// The value a chip shows after its name.
std::string chip_value(int chip) {
    // Each chip shows its own setting.
    switch (chip) {
        case kMode:
            return s.photo.orbit ? "Orbit" : "Free fly";
        case kFov:
            return std::format("{:.0f}°", lens_fov());
        case kRoll:
            return std::format("{:+.0f}°", s.photo.roll);
        case kSpeed:
            return kSpeedNames[s.photo.speed];
        case kLimit:
            return kLimitNames[s.photo.limit];
        case kWalls:
            return s.photo.walls ? "On" : "Off";
        case kGrid:
            return s.photo.grid ? "Thirds" : "Off";
        default:
            return "";
    }
}

constexpr const char* kChipNames[kChipCount] =
    {"Mode", "Field of view", "Roll", "Speed", "Limit", "Walls", "Grid", "Reset"};

// Lines that split the picture in thirds, under the bar.
void draw_grid(const Shown& shown) {
    ImDrawList* list = ImGui::GetBackgroundDrawList();
    // The picture's box is in pixels; ImGui draws in the window's units.
    const ImVec2 scale = ImGui::GetIO().DisplayFramebufferScale;
    const float sx = scale.x > 0.0f ? scale.x : 1.0f;
    const float sy = scale.y > 0.0f ? scale.y : 1.0f;
    const float x = static_cast<float>(shown.box_x) / sx;
    // The box counts rows from the window's bottom, as OpenGL does.
    const float y = static_cast<float>(shown.window_height - shown.box_y - shown.box_height) / sy;
    const float w = static_cast<float>(shown.box_width) / sx;
    const float h = static_cast<float>(shown.box_height) / sy;
    const ImU32 ink = IM_COL32(255, 255, 255, 56);  // faint, as a camera's guide

    // The two lines across and the two down, at a third and two thirds.
    for (int i = 1; i < 3; ++i) {
        const float t = static_cast<float>(i) / 3.0f;
        list->AddLine(ImVec2(x + w * t, y), ImVec2(x + w * t, y + h), ink, 1.0f);
        list->AddLine(ImVec2(x, y + h * t), ImVec2(x + w, y + h * t), ink, 1.0f);
    }
}

// The key or button that does something, as the device in hand names it.
std::string key_for(const char* key, SDL_GamepadButton button) {
    // A touch screen has no keys to name: the chips are tapped.
    if (drawer_possible() && !s.menu_motion.pad) {
        return "";
    }

    return s.menu_motion.pad ? pad_name(pad_type(), button) : key;
}

// A chip of the bar: a filled box with a name and a value; true when pressed. `on`: picked.
bool chip(ImDrawList* list, const char* id, ImVec2 at, float width, float height, bool on) {
    ImGui::SetCursorScreenPos(at);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    const ImU32 fill = on        ? ui_colors::mix(ui().ink, ui().amber, 0.22f)
                       : hovered ? ui().control_card_hi
                                 : ui().control_card;
    list->AddRectFilled(at, ImVec2(at.x + width, at.y + height), fill, dp(6.0f));
    return pressed;
}

// The text of a chip: its name, then its value in the strong face.
void chip_text(
    ImDrawList* list, ImVec2 at, float height, const char* name, const std::string& value, bool on
) {
    ImFont* body = menu_fonts.bar;
    ImFont* strong = menu_fonts.strong;
    const float middle = at.y + height * 0.5f;
    float x = at.x + dp(12.0f);
    const ImU32 ink = on ? ui().gold : ui().text;
    list->AddText(
        body, body->FontSize, ImVec2(x, beside_caps(body, middle)), on ? ui().gold : ui().soft, name
    );
    x += body->CalcTextSizeA(body->FontSize, FLT_MAX, 0.0f, name).x;

    // A chip with no value (Reset) is its name alone.
    if (!value.empty()) {
        x += dp(6.0f);
        list->AddText(
            strong, strong->FontSize, ImVec2(x, beside_caps(strong, middle)), ink, value.c_str()
        );
    }
}

float text_width(ImFont* font, const std::string& text) {
    return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, text.c_str()).x;
}

// The slider of the picked Field of view or Roll chip: its track from `at`, `width` wide. A drag or
// a press on it sets the value.
void chip_slider(ImDrawList* list, int which, ImVec2 at, float width, float height) {
    const float lo = which == kFov ? kMinFov : -kMaxRoll;
    const float hi = which == kFov ? kMaxFov : kMaxRoll;
    const float value = which == kFov ? lens_fov() : s.photo.roll;
    ImGui::SetCursorScreenPos(at);
    ImGui::InvisibleButton("##photo_slider", ImVec2(width, height));

    // A press or a drag on the track puts the value under the pointer.
    if (ImGui::IsItemActive()) {
        const float t = std::clamp((ImGui::GetIO().MousePos.x - at.x) / width, 0.0f, 1.0f);
        const float set = lo + (hi - lo) * t;
        which == kFov ? set_fov(set) : void(s.photo.roll = set);
    }

    const float middle = at.y + height * 0.5f;
    const float t = std::clamp((value - lo) / (hi - lo), 0.0f, 1.0f);
    const float knob = at.x + width * t;
    // Roll fills from its middle (0), the lens from its left.
    const float from = which == kRoll ? at.x + width * 0.5f : at.x;
    const float track = dp(2.0f);
    list->AddRectFilled(
        ImVec2(at.x, middle - track), ImVec2(at.x + width, middle + track), ui().ink_deep, track
    );
    list->AddRectFilled(
        ImVec2(std::min(from, knob), middle - track),
        ImVec2(std::max(from, knob), middle + track),
        ui().amber,
        track
    );
    list->AddCircleFilled(ImVec2(knob, middle), dp(7.0f), ui().gold);
}

// The bar's first line: the title, then what the keys do (each pressable): the game's HUD, hiding
// the bar, leaving. Returns the line's width; draws it only when `list` is set.
float top_line(ImDrawList* list, ImVec2 at, float height) {
    ImFont* small = menu_fonts.small;
    ImFont* bar = menu_fonts.bar;
    const float middle = at.y + height * 0.5f;
    float x = at.x + dp(4.0f);

    // The mode's name, as a kicker.
    if (list != nullptr) {
        list->AddText(
            small, small->FontSize, ImVec2(x, beside_caps(small, middle)), ui().brand, "PHOTO MODE"
        );
    }

    x += text_width(small, "PHOTO MODE") + dp(20.0f);

    struct Action {
        const char* id;
        std::string key;
        std::string label;
    };

    const Action actions[] = {
        {"##photo_hud",
         key_for("U", SDL_GAMEPAD_BUTTON_NORTH),
         s.photo.hud ? "Game HUD: On" : "Game HUD: Off"},
        {"##photo_hide", key_for("H", SDL_GAMEPAD_BUTTON_WEST), "Hide"},
        {"##photo_leave", key_for("Esc", SDL_GAMEPAD_BUTTON_EAST), "Leave"},
    };

    // Each action: its key's cap, then its name.
    for (const Action& a : actions) {
        const float caps = a.key.empty() ? 0.0f : key_cap_width(a.key) + dp(6.0f);
        const float w = caps + text_width(bar, a.label) + dp(20.0f);

        // Measured only: the caller centres the line first.
        if (list == nullptr) {
            x += w + dp(6.0f);
            continue;
        }

        const ImVec2 a0(x, at.y);
        ImGui::SetCursorScreenPos(a0);
        const bool pressed = ImGui::InvisibleButton(a.id, ImVec2(w, height));

        // Hovered, the action shows it can be pressed.
        if (ImGui::IsItemHovered()) {
            list->AddRectFilled(a0, ImVec2(x + w, at.y + height), ui().control_card, dp(6.0f));
        }

        float tx = x + dp(10.0f);

        // The key's cap comes first, where the device has one.
        if (!a.key.empty()) {
            tx += key_cap(list, tx, middle, a.key, 1.0f) + dp(6.0f);
        }

        list->AddText(
            bar, bar->FontSize, ImVec2(tx, beside_caps(bar, middle)), ui().text, a.label.c_str()
        );

        // Each action does what its key does.
        if (pressed) {
            // The HUD's switch, Hide, then Leave, in the order of `actions`.
            if (a.id == actions[0].id) {
                s.photo.hud = !s.photo.hud;
            } else if (a.id == actions[1].id) {
                s.photo.hidden = true;
                s.photo.hidden_at = ImGui::GetTime();
            } else {
                leave_photo_mode();
            }
        }

        x += w + dp(6.0f);
    }

    return x - at.x;
}

// The bar at the foot of the picture: its first line, then the chips and Take photo; the picked
// chip's tip above it.
void draw_bar() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float touch = drawer_possible() ? 1.2f : 1.0f;  // a thumb's rows on a touch screen
    const float chip_h = dp(36.0f) * touch;
    const float line_h = dp(30.0f) * touch;
    const float pad = dp(10.0f);
    const float gap = dp(6.0f);
    const float margin = dp(20.0f);
    ImFont* bar = menu_fonts.bar;
    ImFont* strong = menu_fonts.strong;

    // The chips' widths, then the whole bar's, to centre it.
    float widths[kChipCount];
    float chips = 0.0f;

    // Each chip is its name and value wide, plus the picked slider's track.
    for (int i = 0; i < kChipCount; ++i) {
        const std::string value = chip_value(i);
        widths[i] = dp(24.0f) + text_width(bar, kChipNames[i])
                    + (value.empty() ? 0.0f : dp(6.0f) + text_width(strong, value));

        // The picked slider chip carries its track.
        if (i == s.photo.chip && (i == kFov || i == kRoll)) {
            widths[i] += dp(kTrackWidth) + dp(12.0f);
        }

        chips += widths[i] + gap;
    }

    const std::string shoot_key = key_for("Enter", SDL_GAMEPAD_BUTTON_SOUTH);
    const float shoot_w = dp(28.0f) + text_width(strong, "Take photo")
                          + (shoot_key.empty() ? 0.0f : dp(8.0f) + key_cap_width(shoot_key));
    const float inner = std::max(chips + shoot_w, top_line(nullptr, ImVec2(), line_h));
    const float width = std::min(inner + pad * 2.0f, viewport->Size.x - margin * 2.0f);
    const float height = pad * 2.0f + line_h + gap + chip_h;
    const ImVec2 a(
        viewport->Pos.x + (viewport->Size.x - width) * 0.5f,
        viewport->Pos.y + viewport->Size.y - margin - height
    );

    ImGui::SetNextWindowPos(ImVec2(a.x, a.y - line_h - gap));
    ImGui::SetNextWindowSize(ImVec2(width, height + line_h + gap));
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoDecoration
                                        | ImGuiWindowFlags_NoBackground
                                        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav
                                        | ImGuiWindowFlags_NoFocusOnAppearing;
    ImGui::Begin("##photo_bar", nullptr, kFlags);
    ImDrawList* list = ImGui::GetWindowDrawList();

    // The tip of the picked chip, on a small plate of its own above the bar.
    const char* tip = kTips[s.photo.chip];
    const float tip_w = text_width(bar, tip) + dp(24.0f);
    const ImVec2 t0(viewport->Pos.x + (viewport->Size.x - tip_w) * 0.5f, a.y - line_h - gap);
    list->AddRectFilled(
        t0, ImVec2(t0.x + tip_w, t0.y + line_h), ui_colors::fade(ui().panel, 0.94f), dp(6.0f)
    );
    list->AddText(
        bar,
        bar->FontSize,
        ImVec2(t0.x + dp(12.0f), beside_caps(bar, t0.y + line_h * 0.5f)),
        ui().text,
        tip
    );

    // The bar's ground: the panel coal, a little see-through, as the launcher's title box.
    list->AddRectFilled(
        a, ImVec2(a.x + width, a.y + height), ui_colors::fade(ui().panel, 0.94f), dp(12.0f)
    );
    top_line(list, ImVec2(a.x + pad, a.y + pad), line_h);

    // The chips, then Take photo at the end.
    float x = a.x + pad;
    const float y = a.y + pad + line_h + gap;

    // Each chip in a row, with its text and, when picked and a slider, its track.
    for (int i = 0; i < kChipCount; ++i) {
        const bool on = i == s.photo.chip;
        const std::string id = std::format("##photo_chip{}", i);

        // A press picks the chip; on a choice it also moves it on.
        if (chip(list, id.c_str(), ImVec2(x, y), widths[i], chip_h, on)) {
            // A slider chip is moved on its track, not by the press.
            if (i != kFov && i != kRoll) {
                step_chip(i, 1);
            }

            s.photo.chip = i;
        }

        chip_text(list, ImVec2(x, y), chip_h, kChipNames[i], chip_value(i), on);

        // The picked slider chip's track, after its value.
        if (on && (i == kFov || i == kRoll)) {
            const float track = dp(kTrackWidth);
            chip_slider(list, i, ImVec2(x + widths[i] - track - dp(12.0f), y), track, chip_h);
        }

        x += widths[i] + gap;
    }

    ImGui::SetCursorScreenPos(ImVec2(x, y));

    // Take photo: the main button, flat gold with dark text.
    if (ImGui::InvisibleButton("##photo_take", ImVec2(shoot_w, chip_h))) {
        s.photo.shoot = true;
    }

    primary_fill(
        list,
        ImVec2(x, y),
        ImVec2(x + shoot_w, y + chip_h),
        dp(6.0f),
        ImGui::IsItemActive() ? 1.0f : 0.0f
    );
    const float middle = y + chip_h * 0.5f;
    list->AddText(
        strong,
        strong->FontSize,
        ImVec2(x + dp(14.0f), beside_caps(strong, middle)),
        ui().bar_ink,
        "Take photo"
    );

    // The key that takes it, where the device has one.
    if (!shoot_key.empty()) {
        key_cap(
            list,
            x + dp(14.0f) + text_width(strong, "Take photo") + dp(8.0f),
            middle,
            shoot_key,
            1.0f
        );
    }

    ImGui::End();
}

// With the bar hidden: what brings it back and what takes the photo, fading after a while.
void draw_hint() {
    const double since = ImGui::GetTime() - s.photo.hidden_at;
    const float alpha =
        static_cast<float>(std::clamp(1.0 - (since - kHintSeconds) / kHintFade, 0.0, 1.0));

    // Faded out: nothing left to draw.
    if (alpha <= 0.0f) {
        return;
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* list = ImGui::GetForegroundDrawList();
    ImFont* bar = menu_fonts.bar;
    const std::string show = key_for("H", SDL_GAMEPAD_BUTTON_WEST);
    const std::string take = key_for("Enter", SDL_GAMEPAD_BUTTON_SOUTH);
    const char* line = show.empty() ? "Tap to show the bar" : "Show the bar";
    const float h = dp(36.0f);
    const float w = dp(24.0f) + text_width(bar, line)
                    + (show.empty() ? 0.0f
                                    : key_cap_width(show) + dp(20.0f) + key_cap_width(take)
                                          + text_width(bar, "Take photo") + dp(12.0f));
    const ImVec2 a(
        viewport->Pos.x + (viewport->Size.x - w) * 0.5f,
        viewport->Pos.y + viewport->Size.y - dp(20.0f) - h
    );
    const float middle = a.y + h * 0.5f;
    list->AddRectFilled(
        a, ImVec2(a.x + w, a.y + h), ui_colors::fade(ui().panel, 0.94f * alpha), dp(12.0f)
    );
    float x = a.x + dp(12.0f);

    // A key's cap first, where the device has keys.
    if (!show.empty()) {
        x += key_cap(list, x, middle, show, alpha) + dp(6.0f);
    }

    list->AddText(
        bar,
        bar->FontSize,
        ImVec2(x, beside_caps(bar, middle)),
        ui_colors::fade(ui().text, alpha),
        line
    );
    x += text_width(bar, line) + dp(14.0f);

    // Then how to take the photo without the bar.
    if (!show.empty()) {
        x += key_cap(list, x, middle, take, alpha) + dp(6.0f);
        list->AddText(
            bar,
            bar->FontSize,
            ImVec2(x, beside_caps(bar, middle)),
            ui_colors::fade(ui().text, alpha),
            "Take photo"
        );
    }
}

}  // namespace

bool photo_mode_on() {
    return s.photo.on;
}

bool photo_hides_hud() {
    return s.photo.on && !s.photo.hud;
}

// Holds the game, turns the freecam on and aims it at the hero's chest. Needs a hero: in a menu or
// a loading screen there is nothing to frame.
void enter_photo_mode() {
    float position[3]{};
    float rotation[3]{};
    std::int32_t state = 0;

    // No hero now (a menu, a loading screen, a movie): photo mode has nothing to frame.
    if (s.photo.on || openrac_game_hero == nullptr
        || openrac_game_hero(position, rotation, &state) == 0) {
        notify({.id = "photo", .title = "Photo mode works in a level", .seconds = 3.0});
        return;
    }

    // The menu gives the pause back as it closes (set_menu): the pause it keeps is photo mode's.
    s.photo.paused_before = s.menu_open ? s.keep_paused : s.paused;
    s.keep_paused = true;
    s.paused = true;
    s.held_frames = 0;
    s.photo.on = true;
    s.photo.level = s.level;
    s.photo.pivot = scene::Vec3{position[0], position[1], position[2] + kChest};
    s.photo.hidden = false;
    s.photo.zoom = 1.0f;
    s.photo.roll = 0.0f;
    ++s.photo.serial;
    set_freecam_enabled(true);
    s.camera_tools.mode = CameraDebugMode::FreeLook;
    hold_back_input();
    dismiss("status.speed");
}

// Gives the view back to the game (as the freecam's Exit does) and the pause as it was.
void leave_photo_mode() {
    // Not on: nothing to give back.
    if (!s.photo.on) {
        return;
    }

    s.photo.on = false;
    s.photo.shoot = false;
    s.photo.fingers.clear();
    exit_freecam();
    hold_back_input();
    s.paused = s.photo.paused_before;
    s.keep_paused = s.photo.paused_before;
}

std::optional<PhotoView> photo_view() {
    // Off: the freecam flies as it does for a developer.
    if (!s.photo.on) {
        return std::nullopt;
    }

    PhotoView view;
    view.orbit = s.photo.orbit;
    view.pivot = s.photo.pivot;
    view.limit = s.photo.limit == 0 ? kNearLimit : s.photo.limit == 1 ? kFarLimit : 0.0f;
    view.walls = s.photo.walls;
    view.zoom = s.photo.zoom;
    view.roll = radians(s.photo.roll);
    view.nearer = std::exchange(s.photo.nearer, 0.0f);
    view.serial = s.photo.serial;
    s.camera_tools.speed = kSpeeds[s.photo.speed];
    return view;
}

// Keys and buttons while photo mode is on and the menu is shut. True when the event was its own.
bool photo_mode_event(const SDL_Event& e) {
    const bool down = e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat;
    const bool button = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;

    // A key or a button: what photo mode does with it.
    if (down || button) {
        s.menu_motion.pad = button;
        const SDL_Keycode key = down ? e.key.key : SDLK_UNKNOWN;
        const int b = button ? e.gbutton.button : -1;

        // Leave: Esc or the east button.
        if (key == SDLK_ESCAPE || b == SDL_GAMEPAD_BUTTON_EAST) {
            leave_photo_mode();
            return true;
        }

        // Take the photo: Enter or the south button.
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER || b == SDL_GAMEPAD_BUTTON_SOUTH) {
            s.photo.shoot = true;
            return true;
        }

        // Hide or show the bar: H or the west button.
        if (key == SDLK_H || b == SDL_GAMEPAD_BUTTON_WEST) {
            s.photo.hidden = !s.photo.hidden;
            s.photo.hidden_at = ImGui::GetTime();
            return true;
        }

        // The game's HUD: U or the north button.
        if (key == SDLK_U || b == SDL_GAMEPAD_BUTTON_NORTH) {
            s.photo.hud = !s.photo.hud;
            return true;
        }

        // The mode between orbit and free flight: F.
        if (key == SDLK_F) {
            s.photo.orbit = !s.photo.orbit;
            return true;
        }

        const int across = key == SDLK_LEFT || b == SDL_GAMEPAD_BUTTON_DPAD_LEFT     ? -1
                           : key == SDLK_RIGHT || b == SDL_GAMEPAD_BUTTON_DPAD_RIGHT ? 1
                                                                                     : 0;
        const int up = key == SDLK_UP || b == SDL_GAMEPAD_BUTTON_DPAD_UP       ? 1
                       : key == SDLK_DOWN || b == SDL_GAMEPAD_BUTTON_DPAD_DOWN ? -1
                                                                               : 0;

        // Left and right pick a chip, up and down move it (with the bar shown).
        if ((across != 0 || up != 0) && !s.photo.hidden) {
            // Across moves the pick, round the bar's ends.
            if (across != 0) {
                s.photo.chip = (s.photo.chip + kChipCount + across) % kChipCount;
            } else {
                step_chip(s.photo.chip, up);
            }

            return true;
        }

        return false;
    }

    const ImGuiIO* io = s.initialised ? &ImGui::GetIO() : nullptr;
    const bool over_bar = io != nullptr && io->WantCaptureMouse;

    // The wheel over the picture zooms the lens, as a camera's ring does.
    if (e.type == SDL_EVENT_MOUSE_WHEEL && e.wheel.which != SDL_TOUCH_MOUSEID && !over_bar) {
        set_fov(lens_fov() - e.wheel.y * kFovStep);
        return true;
    }

    // The left button dragged over the picture turns the camera, as the right one does
    // (camera_debug_event).
    if ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP)
        && e.button.button == SDL_BUTTON_LEFT && e.button.which != SDL_TOUCH_MOUSEID) {
        const bool press = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;

        // A press on the bar is the bar's; a release always lets the turn go.
        if (press && over_bar) {
            return false;
        }

        s.camera_right_mouse = press;
        return press;
    }

    return false;
}

// Once a frame while photo mode is on: Z and C roll the picture; the bar, the grid and the hint
// are drawn, except in the frame the photo is taken in.
void photo_mode_frame(const Shown& shown) {
    // The level changed under it (a level select): the pivot is gone, so photo mode ends.
    if (s.photo.on && s.level != s.photo.level) {
        leave_photo_mode();
    }

    // Off, or the menu over it: nothing of photo mode shows.
    if (!s.photo.on || s.menu_open) {
        return;
    }

    const bool* keys = SDL_GetKeyboardState(nullptr);
    const bool typing = ImGui::GetIO().WantTextInput;

    // Z and C held turn the picture.
    if (!typing && (keys[SDL_SCANCODE_Z] || keys[SDL_SCANCODE_C])) {
        const float dt = ImGui::GetIO().DeltaTime;
        step_roll((keys[SDL_SCANCODE_C] ? 1.0f : -1.0f) * kRollRate * dt);
    }

    // The photo's frame: nothing of the port's over it, and the window written (draw()).
    if (s.photo.shoot) {
        s.photo.shoot = false;
        s.shot_tick = s.tick;
        return;
    }

    // The grid, unless off.
    if (s.photo.grid) {
        draw_grid(shown);
    }

    // Hidden: only the hint, which fades.
    if (s.photo.hidden) {
        draw_hint();
        return;
    }

    draw_bar();
}

// A finger while photo mode is on, not on the bar: one drags the view round, two pinch the camera
// nearer or further. A quick tap with the bar hidden shows it again. True: the finger is photo
// mode's.
bool photo_mode_finger(const SDL_TouchFingerEvent& f, Uint32 type) {
    SDL_Window* window = SDL_GetWindowFromID(f.windowID);
    int w = 0;
    int h = 0;

    // Without its window the finger has no place in pixels.
    if (window == nullptr || !SDL_GetWindowSize(window, &w, &h)) {
        return false;
    }

    const ImVec2 at(f.x * static_cast<float>(w), f.y * static_cast<float>(h));
    auto& fingers = s.photo.fingers;
    const auto it = std::find_if(fingers.begin(), fingers.end(), [&](const PhotoFinger& p) {
        return p.id == f.fingerID;
    });

    // A finger down joins the gesture.
    if (type == SDL_EVENT_FINGER_DOWN) {
        fingers.push_back({f.fingerID, at, at, false});
        return true;
    }

    // Not one of photo mode's fingers.
    if (it == fingers.end()) {
        return false;
    }

    // A finger up ends its part; a tap that did not move shows a hidden bar.
    if (type == SDL_EVENT_FINGER_UP || type == SDL_EVENT_FINGER_CANCELED) {
        // A lone tap that stayed put is the one that shows the bar.
        if (!it->moved && fingers.size() == 1 && s.photo.hidden) {
            s.photo.hidden = false;
        }

        fingers.erase(it);
        return true;
    }

    const ImVec2 before = it->at;

    // Two fingers: the change in their spread moves the camera nearer or further.
    if (fingers.size() >= 2) {
        const PhotoFinger& other = fingers[it == fingers.begin() ? 1 : 0];
        const float was = std::hypot(before.x - other.at.x, before.y - other.at.y);
        const float now = std::hypot(at.x - other.at.x, at.y - other.at.y);
        s.photo.nearer += (now - was) * kPinchUnits;
    } else {
        s.camera_look_x += (at.x - before.x) * kTouchLook;
        s.camera_look_y += (at.y - before.y) * kTouchLook;
    }

    it->moved = it->moved || std::hypot(at.x - it->start.x, at.y - it->start.y) > dp(10.0f);
    it->at = at;
    return true;
}

}  // namespace openrac::frontend::debug_overlay
