// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode: the game held still and the freecam given to the player to frame a picture, with a
// small bar of settings at the foot of the screen in five tabs (docs/port/PHOTO_MODE.md). Nothing
// here writes the game's memory: the game stays held (s.paused) for as long as photo mode is on,
// and the camera, its lens, the look (renderer/ui/photo_look.h) and the hidden HUD and hero change
// only what is drawn.
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

#include "debug/menu_ui.h"
#include "debug/overlay.h"
#include "frontend.h"
#include "openrac/game_host.h"
#include "platform/input.h"
#include "renderer/ui/photo_look.h"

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
constexpr float kRollRate = 30.0f;     // degrees a second while Z or C is held
constexpr float kPinchUnits = 0.02f;   // game units the eye moves for a pixel of pinch
constexpr float kTouchLook = 1.5f;     // look pixels for a pixel a finger drags
constexpr double kHintSeconds = 3.0;   // the hint with the bar hidden, before it fades
constexpr double kHintFade = 0.5;      // seconds it fades over
constexpr float kTrackWidth = 120.0f;  // dp: the slider of the picked chip
constexpr float kTapSlop = 6.0f;       // pixels a click may move and still be a tap (focus)

// The fly speeds of the Speed choice: game units a second.
constexpr float kSpeeds[] = {4.0f, 10.0f, 25.0f};

// The bar's tabs, in their order.
constexpr std::array<const char*, 5> kTabs = {"Camera", "Lens", "Look", "Light", "Scene"};

// Every setting of the bar, by its place in s.photo.values.
enum Setting : int {
    // Camera
    kMode,
    kFov,
    kRoll,
    kSpeed,
    kLimit,
    kWalls,
    kGrid,
    kReset,
    // Lens
    kBlur,
    kBlurStrength,
    kFocusSize,
    kAberration,
    // Look
    kFilter,
    kFilterStrength,
    kExposure,
    kContrast,
    kHighlights,
    kShadows,
    kSaturation,
    kTemperature,
    kTint,
    kVignette,
    kGrain,
    kSharpen,
    kIsolate,
    // Light
    kShade,
    kLight,
    kLightColour,
    kLightDirection,
    kWash,
    kGlow,
    // Scene
    kHideHero,
    kCrop,
    kBorder,
    kResetLook,
    kSettingCount
};

static_assert(kSettingCount <= static_cast<int>(kPhotoSettings), "overlay.h: kPhotoSettings");

// What a setting is: a choice among names, a slider, or a press that does something.
enum class Kind : std::uint8_t {
    Choice,
    Slider,
    Action
};

// A setting as the bar shows it.
struct Spec {
    int tab;           // its tab, by kTabs's order
    const char* name;  // on its chip
    const char* tip;   // the line above the bar while it is picked
    Kind kind;
    float low = 0.0f;  // a slider's ends and step; a choice's names
    float high = 1.0f;
    float step = 0.1f;
    float start = 0.0f;  // its value at the start and after a reset
    std::array<const char*, 13> names{};
    int count = 0;          // a choice's names
    const char* unit = "";  // after a slider's value: "°", " stops"; empty: a percentage
};

constexpr std::array<const char*, 13> kFilterNames =
    {"None",
     "Vivid",
     "Warm",
     "Cool",
     "Noir",
     "Sepia",
     "Faded",
     "Dusk",
     "Retro",
     "Comic",
     "Night vision",
     "Bleach",
     "Nebula"};

constexpr std::array<const char*, 13> kHueNames =
    {"Off", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "Pink"};

// The settings, in Setting's order.
const std::array<Spec, kSettingCount> kSpecs = {{
    {0,
     "Mode",
     "Orbit turns round Ratchet; Free fly goes anywhere near him (F)",
     Kind::Choice,
     0,
     0,
     0,
     0,
     {"Orbit", "Free fly"},
     2},
    {0,
     "Field of view",
     "How wide the lens sees. The wheel changes it too",
     Kind::Slider,
     kMinFov,
     kMaxFov,
     kFovStep,
     0,
     {},
     0,
     "°"},
    {0, "Roll", "Tilts the picture. Z and C turn it too", Kind::Slider, -45, 45, 1, 0, {}, 0, "°"},
    {0,
     "Speed",
     "How fast the camera moves",
     Kind::Choice,
     0,
     0,
     0,
     1,
     {"Slow", "Normal", "Fast"},
     3},
    {0,
     "Limit",
     "How far the camera may go from Ratchet",
     Kind::Choice,
     0,
     0,
     0,
     1,
     {"Near", "Far", "Off"},
     3},
    {0,
     "Walls",
     "Keeps the camera out of the level's walls",
     Kind::Choice,
     0,
     0,
     0,
     1,
     {"Off", "On"},
     2},
    {0,
     "Grid",
     "Lines that split the picture in thirds. They are not in the photo",
     Kind::Choice,
     0,
     0,
     0,
     1,
     {"Off", "Thirds"},
     2},
    {0, "Reset", "Puts the camera back where the game's was", Kind::Action},
    {1,
     "Focus blur",
     "Blurs what is out of focus. Click or tap the picture to focus",
     Kind::Choice,
     0,
     0,
     0,
     0,
     {"Off", "Tilt-shift", "Round"},
     3},
    {1, "Blur", "How strong the blur is", Kind::Slider, 0, 1, 0.05f, 0.5f},
    {1, "Focus size", "How large the sharp part is", Kind::Slider, 0.05f, 0.5f, 0.025f, 0.15f},
    {1,
     "Aberration",
     "Splits the colours at the edges, as a cheap lens does",
     Kind::Slider,
     0,
     1,
     0.05f,
     0},
    {2, "Filter", "A ready look for the whole picture", Kind::Choice, 0, 0, 0, 0, kFilterNames, 13},
    {2, "Filter strength", "How much of the filter is used", Kind::Slider, 0, 1, 0.05f, 1},
    {2,
     "Exposure",
     "Makes the whole picture brighter or darker",
     Kind::Slider,
     -2,
     2,
     0.1f,
     0,
     {},
     0,
     " stops"},
    {2, "Contrast", "The gap between bright and dark", Kind::Slider, -1, 1, 0.05f, 0},
    {2, "Highlights", "The bright tones only", Kind::Slider, -1, 1, 0.05f, 0},
    {2, "Shadows", "The dark tones only", Kind::Slider, -1, 1, 0.05f, 0},
    {2, "Saturation", "How strong the colours are", Kind::Slider, -1, 1, 0.05f, 0},
    {2, "Temperature", "Warmer (orange) or cooler (blue)", Kind::Slider, -1, 1, 0.05f, 0},
    {2, "Tint", "Green or magenta", Kind::Slider, -1, 1, 0.05f, 0},
    {2, "Vignette", "Darker corners", Kind::Slider, 0, 1, 0.05f, 0},
    {2, "Grain", "Film grain", Kind::Slider, 0, 1, 0.05f, 0},
    {2, "Sharpen", "Crisper edges", Kind::Slider, 0, 1, 0.05f, 0},
    {2,
     "Colour pop",
     "Keeps one colour and makes the rest grey",
     Kind::Choice,
     0,
     0,
     0,
     0,
     kHueNames,
     9},
    {3, "Shade", "Lifts or deepens the shaded parts", Kind::Slider, -1, 1, 0.05f, 0},
    {3, "Light", "How strong the light is on the lit parts", Kind::Slider, -1, 1, 0.05f, 0},
    {3,
     "Light colour",
     "The colour of the light",
     Kind::Choice,
     0,
     0,
     0,
     0,
     {"Game", "Warm", "Cool", "Dusk", "Night", "Neon"},
     6},
    {3, "Direction", "Where the soft light comes from", Kind::Slider, 0, 360, 15, 45, {}, 0, "°"},
    {3, "Soft light", "A soft light from one side of the picture", Kind::Slider, 0, 1, 0.05f, 0},
    {3, "Glow", "Bright parts glow", Kind::Slider, 0, 1, 0.05f, 0},
    {4,
     "Ratchet",
     "Hides Ratchet and his shadow from the picture",
     Kind::Choice,
     0,
     0,
     0,
     0,
     {"Shown", "Hidden"},
     2},
    {4,
     "Crop",
     "The photo's shape. The saved file is cut to it",
     Kind::Choice,
     0,
     0,
     0,
     0,
     {"Picture", "16:9", "21:9", "4:5", "1:1", "9:16"},
     6},
    {4,
     "Frame",
     "A border round the photo",
     Kind::Choice,
     0,
     0,
     0,
     0,
     {"None", "Thin", "Wide", "Black", "Film"},
     5},
    {4, "Reset look", "Puts the lens, look and light back as the game draws them", Kind::Action},
}};

float degrees(float radians) {
    return radians * 180.0f / std::numbers::pi_v<float>;
}

float radians(float degrees) {
    return degrees * std::numbers::pi_v<float> / 180.0f;
}

float& value(int setting) {
    return s.photo.values[static_cast<std::size_t>(setting)];
}

int choice(int setting) {
    return static_cast<int>(std::lround(value(setting)));
}

// Puts every setting of tabs `first` to `last` at its start.
void reset_settings(int first, int last) {
    // Each setting of those tabs.
    for (int i = 0; i < kSettingCount; ++i) {
        // Only the settings of those tabs.
        if (kSpecs[i].tab >= first && kSpecs[i].tab <= last) {
            value(i) = kSpecs[i].start;
        }
    }
    s.photo.focus = {0.5f, 0.5f};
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

// A slider's value now (the field of view is the lens's).
float slider_value(int setting) {
    return setting == kFov ? lens_fov() : value(setting);
}

// Sets a slider, held to its ends.
void set_slider(int setting, float v) {
    const Spec& spec = kSpecs[setting];
    v = std::clamp(v, spec.low, spec.high);
    // The field of view is the zoom's; the rest are kept as they are.
    if (setting == kFov) {
        set_fov(v);
    } else {
        value(setting) = v;
    }
}

// Does what an action setting does.
void act(int setting) {
    // Reset: the camera back at the game's and aimed at Ratchet again.
    if (setting == kReset) {
        s.camera_reset = true;
        s.photo.zoom = 1.0f;
        value(kRoll) = 0.0f;
        ++s.photo.serial;
        return;
    }
    reset_settings(1, 3);
}

// Moves setting `setting` by `by` (-1 back, 1 on): a choice to its next name, round its ends; a
// slider by a step; an action is done.
void step_setting(int setting, int by) {
    const Spec& spec = kSpecs[setting];
    // Each kind moves its own way.
    switch (spec.kind) {
        case Kind::Choice:
            value(setting) = static_cast<float>((choice(setting) + spec.count + by) % spec.count);
            break;
        case Kind::Slider:
            // The field of view narrows as up is pressed, as a zoom ring does.
            set_slider(
                setting,
                slider_value(setting) + static_cast<float>(setting == kFov ? -by : by) * spec.step
            );
            break;
        case Kind::Action:
            act(setting);
            break;
    }
}

// The value a chip shows after its name.
std::string chip_value(int setting) {
    const Spec& spec = kSpecs[setting];
    // Each kind shows its own value.
    switch (spec.kind) {
        case Kind::Choice:
            return spec
                .names[static_cast<std::size_t>(std::clamp(choice(setting), 0, spec.count - 1))];
        case Kind::Slider: {
            const float v = slider_value(setting);
            // A unit of its own (degrees, stops); otherwise a percentage, signed when it can be
            // below zero.
            if (*spec.unit != '\0') {
                return std::format("{:.{}f}{}", v, spec.step < 1.0f ? 1 : 0, spec.unit);
            }
            return spec.low < 0.0f ? std::format("{:+.0f}%", v * 100.0f)
                                   : std::format("{:.0f}%", v * 100.0f);
        }
        case Kind::Action:
            return "";
    }
    return "";
}

// The settings of tab `tab`, in their order.
std::vector<int> tab_settings(int tab) {
    std::vector<int> out;
    // Each setting, kept when it is on that tab.
    for (int i = 0; i < kSettingCount; ++i) {
        // Only that tab's.
        if (kSpecs[i].tab == tab) {
            out.push_back(i);
        }
    }
    return out;
}

// The picked setting of the open tab.
int picked() {
    const std::vector<int> settings = tab_settings(s.photo.tab);
    const int at = std::clamp(s.photo.chip[s.photo.tab], 0, static_cast<int>(settings.size()) - 1);
    return settings[static_cast<std::size_t>(at)];
}

// Moves the pick along the open tab's chips, round its ends.
void move_pick(int by) {
    const int count = static_cast<int>(tab_settings(s.photo.tab).size());
    int& at = s.photo.chip[s.photo.tab];
    at = (at + count + by) % count;
}

// Opens the next or the last tab, round the ends.
void move_tab(int by) {
    s.photo.tab =
        (s.photo.tab + static_cast<int>(kTabs.size()) + by) % static_cast<int>(kTabs.size());
}

// The filters' colours: a colour matrix by rows, a colour added, grey, fade, posterize.
struct Filter {
    std::array<float, 9> matrix{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<float, 3> add{};
    float grey = 0.0f;
    float fade = 0.0f;
    float posterize = 0.0f;
};

// A matrix that makes colours `k` times as strong (1 leaves them, 0 grey).
std::array<float, 9> saturate(float k) {
    constexpr float r = 0.2126f;
    constexpr float g = 0.7152f;
    constexpr float b = 0.0722f;
    return {
        r + (1 - r) * k,
        g - g * k,
        b - b * k,
        r - r * k,
        g + (1 - g) * k,
        b - b * k,
        r - r * k,
        g - g * k,
        b + (1 - b) * k,
    };
}

// Filter `n` of kFilterNames.
Filter filter(int n) {
    Filter f;
    // Each filter's colours.
    switch (n) {
        case 1:  // Vivid
            f.matrix = saturate(1.4f);
            break;
        case 2:  // Warm
            f.matrix = {1.1f, 0, 0, 0, 1.02f, 0, 0, 0, 0.85f};
            break;
        case 3:  // Cool
            f.matrix = {0.88f, 0, 0, 0, 1, 0, 0, 0, 1.12f};
            break;
        case 4:  // Noir
            f.matrix = {1.25f, 0, 0, 0, 1.25f, 0, 0, 0, 1.25f};
            f.add = {-0.12f, -0.12f, -0.12f};
            f.grey = 1.0f;
            break;
        case 5:  // Sepia
            f.matrix = {0.393f, 0.769f, 0.189f, 0.349f, 0.686f, 0.168f, 0.272f, 0.534f, 0.131f};
            break;
        case 6:  // Faded
            f.matrix = saturate(0.75f);
            f.fade = 0.12f;
            break;
        case 7:  // Dusk
            f.matrix = {1.1f, 0, 0, 0, 0.9f, 0, 0, 0, 1.05f};
            f.add = {0.04f, 0, 0.06f};
            break;
        case 8:  // Retro
            f.matrix = {0.9f, 0.1f, 0, 0.05f, 0.9f, 0.05f, 0, 0.1f, 0.75f};
            f.fade = 0.08f;
            break;
        case 9:  // Comic
            f.matrix = saturate(1.4f);
            f.posterize = 5.0f;
            break;
        case 10:  // Night vision: the brightness in green
            f.matrix = {0.04f, 0.14f, 0.01f, 0.21f, 0.72f, 0.07f, 0.05f, 0.18f, 0.02f};
            f.add = {0, 0.05f, 0};
            break;
        case 11:  // Bleach
            f.matrix = saturate(0.5f);
            f.add = {-0.05f, -0.05f, -0.05f};
            break;
        case 12:  // Nebula
            f.matrix = {1.05f, 0, 0, 0, 0.9f, 0, 0, 0, 1.15f};
            f.add = {0.02f, 0, 0.05f};
            break;
        default:
            break;
    }
    return f;
}

// The light colours of the Light colour choice.
constexpr std::array<std::array<float, 3>, 6> kLightColours = {{
    {1.0f, 1.0f, 1.0f},    // Game
    {1.15f, 1.0f, 0.8f},   // Warm
    {0.85f, 0.95f, 1.2f},  // Cool
    {1.2f, 0.85f, 0.9f},   // Dusk
    {0.7f, 0.8f, 1.15f},   // Night
    {1.1f, 0.8f, 1.25f},   // Neon
}};

// The hues of Colour pop, after Off: red, orange, yellow, green, cyan, blue, purple, pink.
constexpr std::array<float, 8> kHues = {0.0f, 0.08f, 0.16f, 0.33f, 0.5f, 0.62f, 0.75f, 0.9f};

// The crops' shapes, width over height, after Picture (0: the picture's own).
constexpr std::array<float, 6> kCrops = {0.0f, 16.0f / 9.0f, 21.0f / 9.0f, 0.8f, 1.0f, 0.5625f};

// The share of a `aspect` picture each side loses to the crop: left, right, bottom, top.
std::array<float, 4> crop_bars(float aspect) {
    const float want = kCrops[static_cast<std::size_t>(std::clamp(choice(kCrop), 0, 5))];
    // The picture's own shape: nothing cut.
    if (want <= 0.0f || aspect <= 0.0f) {
        return {};
    }
    // Narrower than the picture: bars at the sides; wider: at the top and the bottom.
    if (want < aspect) {
        const float side = (1.0f - want / aspect) * 0.5f;
        return {side, side, 0.0f, 0.0f};
    }
    const float edge = (1.0f - aspect / want) * 0.5f;
    return {0.0f, 0.0f, edge, edge};
}

// The look the settings make, for a picture `aspect` wide.
renderer::ui::photo_look::Look look_now(float aspect) {
    renderer::ui::photo_look::Look look;
    look.blur = choice(kBlur);
    look.blur_strength = value(kBlurStrength);
    look.focus_size = value(kFocusSize);
    look.focus = s.photo.focus;
    look.aberration = value(kAberration);
    const Filter f = filter(choice(kFilter));
    look.filter_matrix = f.matrix;
    look.filter_add = f.add;
    look.filter_grey = f.grey;
    look.filter_fade = f.fade;
    look.filter_posterize = f.posterize;
    look.filter_strength = choice(kFilter) == 0 ? 0.0f : value(kFilterStrength);
    look.exposure = value(kExposure);
    look.contrast = value(kContrast);
    look.highlights = value(kHighlights);
    look.shadows = value(kShadows);
    look.saturation = value(kSaturation);
    look.temperature = value(kTemperature);
    look.tint = value(kTint);
    look.vignette = value(kVignette);
    look.grain = value(kGrain);
    look.sharpen = value(kSharpen);
    look.isolate_hue =
        choice(kIsolate) == 0 ? -1.0f : kHues[static_cast<std::size_t>(choice(kIsolate) - 1)];
    look.shade = value(kShade);
    look.light = value(kLight);
    look.light_colour =
        kLightColours[static_cast<std::size_t>(std::clamp(choice(kLightColour), 0, 5))];
    look.light_angle = radians(value(kLightDirection));
    look.wash = value(kWash);
    look.glow = value(kGlow);
    look.bars = crop_bars(aspect);
    // The frames: none, thin white, wide white, black, film's dark edge.
    switch (choice(kBorder)) {
        case 1:
            look.border = 0.015f;
            break;
        case 2:
            look.border = 0.045f;
            break;
        case 3:
            look.border = 0.03f;
            look.border_colour = {0.02f, 0.02f, 0.02f};
            break;
        case 4:
            look.border = 0.02f;
            look.border_colour = {0.1f, 0.09f, 0.08f};
            break;
        default:
            break;
    }
    // The grain's pattern stays the same while photo mode is on, so the still picture is still.
    look.seed = static_cast<float>(s.photo.serial % 97);
    return look;
}

// Lines that split the picture in thirds, under the bar.
void draw_grid(const Shown& shown) {
    ImDrawList* list = ImGui::GetBackgroundDrawList();
    // The picture's box is in pixels; ImGui draws in the window's units.
    const ImVec2 scale = ImGui::GetIO().DisplayFramebufferScale;
    const float sx = scale.x > 0.0f ? scale.x : 1.0f;
    const float sy = scale.y > 0.0f ? scale.y : 1.0f;
    const float box_w = static_cast<float>(shown.box_width) / sx;
    const float box_h = static_cast<float>(shown.box_height) / sy;
    // Inside the crop: the thirds of the photo, not of the window.
    const std::array<float, 4> bars = crop_bars(box_w / std::max(box_h, 1.0f));
    const float x = static_cast<float>(shown.box_x) / sx + box_w * bars[0];
    // The box counts rows from the window's bottom, as OpenGL does.
    const float y = static_cast<float>(shown.window_height - shown.box_y - shown.box_height) / sy
                    + box_h * bars[3];
    const float w = box_w * (1.0f - bars[0] - bars[1]);
    const float h = box_h * (1.0f - bars[2] - bars[3]);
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

// The slider of the picked chip: its track from `at`, `width` wide. A drag or a press on it sets
// the value.
void chip_slider(ImDrawList* list, int setting, ImVec2 at, float width, float height) {
    const Spec& spec = kSpecs[setting];
    ImGui::SetCursorScreenPos(at);
    ImGui::InvisibleButton("##photo_slider", ImVec2(width, height));
    // A press or a drag on the track puts the value under the pointer.
    if (ImGui::IsItemActive()) {
        const float t = std::clamp((ImGui::GetIO().MousePos.x - at.x) / width, 0.0f, 1.0f);
        set_slider(setting, spec.low + (spec.high - spec.low) * t);
    }
    const float middle = at.y + height * 0.5f;
    const float t =
        std::clamp((slider_value(setting) - spec.low) / (spec.high - spec.low), 0.0f, 1.0f);
    const float knob = at.x + width * t;
    // A slider that can go below zero fills from its middle; the rest from the left.
    const float from = spec.low < 0.0f ? at.x + width * (-spec.low / (spec.high - spec.low)) : at.x;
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

// A pill of the tab line: a tab or an action; true when pressed. `on`: the open tab.
bool pill(ImDrawList* list, const char* id, ImVec2 at, float width, float height, bool on) {
    ImGui::SetCursorScreenPos(at);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, height));
    // The open tab is gold; one under the pointer is lit.
    if (on) {
        list->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ui().amber, dp(6.0f));
    } else if (ImGui::IsItemHovered()) {
        list->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ui().control_card, dp(6.0f));
    }
    return pressed;
}

// The bar's first line: the tabs (with their keys), then what the other keys do, each pressable:
// the game's HUD, hiding the bar, leaving. Returns the line's width; draws it only when `list` is
// set.
float top_line(ImDrawList* list, ImVec2 at, float height) {
    ImFont* bar = menu_fonts.bar;
    ImFont* strong = menu_fonts.strong;
    const float middle = at.y + height * 0.5f;
    float x = at.x;
    const std::string previous = key_for("Shift+Tab", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    const std::string next = key_for("Tab", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
    // The key to the last tab, where the device has one.
    if (!previous.empty()) {
        x += (list != nullptr ? key_cap(list, x, middle, previous, 1.0f) : key_cap_width(previous))
             + dp(6.0f);
    }
    // Each tab's pill, then its name.
    for (std::size_t i = 0; i < kTabs.size(); ++i) {
        const bool on = static_cast<int>(i) == s.photo.tab;
        const float w = text_width(strong, kTabs[i]) + dp(24.0f);
        // Measured only: the caller centres the line first.
        if (list != nullptr) {
            const std::string id = std::format("##photo_tab{}", i);
            // A press opens the tab.
            if (pill(list, id.c_str(), ImVec2(x, at.y), w, height, on)) {
                s.photo.tab = static_cast<int>(i);
            }
            list->AddText(
                strong,
                strong->FontSize,
                ImVec2(x + dp(12.0f), beside_caps(strong, middle)),
                on ? ui().bar_ink : ui().text,
                kTabs[i]
            );
        }
        x += w + dp(4.0f);
    }
    // The key to the next tab.
    if (!next.empty()) {
        x += dp(2.0f)
             + (list != nullptr ? key_cap(list, x + dp(2.0f), middle, next, 1.0f)
                                : key_cap_width(next));
    }
    x += dp(24.0f);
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
        // Measured only.
        if (list == nullptr) {
            x += w + dp(4.0f);
            continue;
        }
        const bool pressed = pill(list, a.id, ImVec2(x, at.y), w, height, false);
        float tx = x + dp(10.0f);
        // The key's cap comes first, where the device has one.
        if (!a.key.empty()) {
            tx += key_cap(list, tx, middle, a.key, 1.0f) + dp(6.0f);
        }
        list->AddText(
            bar, bar->FontSize, ImVec2(tx, beside_caps(bar, middle)), ui().text, a.label.c_str()
        );
        // Each action does what its key does: the HUD's switch, Hide, then Leave.
        if (pressed) {
            // Which of the three it was.
            if (a.id == actions[0].id) {
                s.photo.hud = !s.photo.hud;
            } else if (a.id == actions[1].id) {
                s.photo.hidden = true;
                s.photo.hidden_at = ImGui::GetTime();
            } else {
                leave_photo_mode();
            }
        }
        x += w + dp(4.0f);
    }
    return x - at.x;
}

// The bar at the foot of the picture: the tab line, then the open tab's chips and Take photo; the
// picked chip's tip above it. A row too long for the window slides to keep the pick in view.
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
    const std::vector<int> settings = tab_settings(s.photo.tab);
    const int pick = picked();

    // The chips' widths, then the whole bar's, to centre it.
    std::vector<float> widths;
    float chips = 0.0f;
    float pick_from = 0.0f;
    float pick_w = 0.0f;
    // Each chip is its name and value wide, plus the picked slider's track.
    for (int setting : settings) {
        const std::string v = chip_value(setting);
        float w = dp(24.0f) + text_width(bar, kSpecs[setting].name)
                  + (v.empty() ? 0.0f : dp(6.0f) + text_width(strong, v));
        // The picked slider carries its track.
        if (setting == pick && kSpecs[setting].kind == Kind::Slider) {
            w += dp(kTrackWidth) + dp(12.0f);
        }
        // Where the pick starts, for the slide.
        if (setting == pick) {
            pick_from = chips;
            pick_w = w;
        }
        widths.push_back(w);
        chips += w + gap;
    }
    const std::string shoot_key = key_for("Enter", SDL_GAMEPAD_BUTTON_SOUTH);
    const float shoot_w = dp(28.0f) + text_width(strong, "Take photo")
                          + (shoot_key.empty() ? 0.0f : dp(8.0f) + key_cap_width(shoot_key));
    const float most = viewport->Size.x - margin * 2.0f - pad * 2.0f;
    const float inner =
        std::min(std::max(chips + shoot_w, top_line(nullptr, ImVec2(), line_h)), most);
    const float width = inner + pad * 2.0f;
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
    const char* tip = kSpecs[pick].tip;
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

    // The chips, slid left when the row is longer than its room so the pick stays in view, then
    // Take photo at the end, always in view.
    const float room = inner - shoot_w - gap;
    const float slide =
        chips > room ? std::clamp(pick_from + pick_w * 0.5f - room * 0.5f, 0.0f, chips - room)
                     : 0.0f;
    const float y = a.y + pad + line_h + gap;
    list->PushClipRect(ImVec2(a.x + pad, y), ImVec2(a.x + pad + room, y + chip_h), true);
    float x = a.x + pad - slide;
    // Each chip in a row, with its text and, when picked and a slider, its track.
    for (std::size_t n = 0; n < settings.size(); ++n) {
        const int setting = settings[n];
        const bool on = setting == pick;
        const std::string id = std::format("##photo_chip{}", setting);
        // A press picks the chip; on a choice or an action it also moves it on.
        if (chip(list, id.c_str(), ImVec2(x, y), widths[n], chip_h, on)) {
            // A slider is moved on its track, not by the press.
            if (kSpecs[setting].kind != Kind::Slider) {
                step_setting(setting, 1);
            }
            s.photo.chip[s.photo.tab] = static_cast<int>(n);
        }
        chip_text(list, ImVec2(x, y), chip_h, kSpecs[setting].name, chip_value(setting), on);
        // The picked slider's track, after its value.
        if (on && kSpecs[setting].kind == Kind::Slider) {
            const float track = dp(kTrackWidth);
            chip_slider(list, setting, ImVec2(x + widths[n] - track - dp(12.0f), y), track, chip_h);
        }
        x += widths[n] + gap;
    }
    list->PopClipRect();
    x = a.x + pad + inner - shoot_w;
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
    // The first start: every setting at its start; later ones keep the player's.
    if (!s.photo.values_set) {
        reset_settings(0, static_cast<int>(kTabs.size()) - 1);
        s.photo.values_set = true;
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
    value(kRoll) = 0.0f;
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
    s.photo.press.reset();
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
    view.orbit = choice(kMode) == 0;
    view.pivot = s.photo.pivot;
    view.limit = choice(kLimit) == 0 ? kNearLimit : choice(kLimit) == 1 ? kFarLimit : 0.0f;
    view.walls = choice(kWalls) == 1;
    view.zoom = s.photo.zoom;
    view.roll = radians(value(kRoll));
    view.nearer = std::exchange(s.photo.nearer, 0.0f);
    view.hide_hero = choice(kHideHero) == 1;
    view.serial = s.photo.serial;
    s.camera_tools.speed = kSpeeds[std::clamp(choice(kSpeed), 0, 2)];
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
        const bool shift = down && (e.key.mod & SDL_KMOD_SHIFT) != 0;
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
            value(kMode) = choice(kMode) == 0 ? 1.0f : 0.0f;
            return true;
        }
        // The tabs: Tab and Shift+Tab, or the shoulder buttons.
        if (key == SDLK_TAB || b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER
            || b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
            move_tab(shift || b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER ? -1 : 1);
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
            // Across moves the pick, round the row's ends.
            if (across != 0) {
                move_pick(across);
            } else {
                step_setting(picked(), up);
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
    // (camera_debug_event); a click that stays put focuses the lens blur there.
    if ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP)
        && e.button.button == SDL_BUTTON_LEFT && e.button.which != SDL_TOUCH_MOUSEID) {
        const bool press = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        // A press on the bar is the bar's; a release always lets the turn go.
        if (press && over_bar) {
            return false;
        }
        s.camera_right_mouse = press;
        // The press: where it was, to tell a click from a drag.
        if (press) {
            s.photo.press = ImVec2(e.button.x, e.button.y);
            return true;
        }
        // A click that did not move, with the blur on: the sharp point goes there.
        if (s.photo.press && choice(kBlur) != 0 && s.photo.box_size.x > 0.0f
            && std::hypot(e.button.x - s.photo.press->x, e.button.y - s.photo.press->y)
                   < kTapSlop) {
            s.photo.focus = {
                std::clamp((e.button.x - s.photo.box_at.x) / s.photo.box_size.x, 0.0f, 1.0f),
                std::clamp(1.0f - (e.button.y - s.photo.box_at.y) / s.photo.box_size.y, 0.0f, 1.0f),
            };
        }
        s.photo.press.reset();
        return false;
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
    // The picture's box in ImGui's units, for a click's focus.
    const ImVec2 scale = ImGui::GetIO().DisplayFramebufferScale;
    const float sx = scale.x > 0.0f ? scale.x : 1.0f;
    const float sy = scale.y > 0.0f ? scale.y : 1.0f;
    s.photo.box_at = ImVec2(
        static_cast<float>(shown.box_x) / sx,
        static_cast<float>(shown.window_height - shown.box_y - shown.box_height) / sy
    );
    s.photo.box_size =
        ImVec2(static_cast<float>(shown.box_width) / sx, static_cast<float>(shown.box_height) / sy);
    const bool* keys = SDL_GetKeyboardState(nullptr);
    const bool typing = ImGui::GetIO().WantTextInput;
    // Z and C held turn the picture.
    if (!typing && (keys[SDL_SCANCODE_Z] || keys[SDL_SCANCODE_C])) {
        const float dt = ImGui::GetIO().DeltaTime;
        set_slider(kRoll, value(kRoll) + (keys[SDL_SCANCODE_C] ? 1.0f : -1.0f) * kRollRate * dt);
    }
    // The photo's frame: nothing of the port's over it, the window written (draw()), cut to the
    // picture and its crop.
    if (s.photo.shoot) {
        s.photo.shoot = false;
        s.shot_tick = s.tick;
        const float aspect =
            static_cast<float>(shown.box_width) / static_cast<float>(std::max(shown.box_height, 1));
        const std::array<float, 4> bars = crop_bars(aspect);
        const float w = static_cast<float>(shown.box_width);
        const float h = static_cast<float>(shown.box_height);
        const int left = shown.box_x + static_cast<int>(std::lround(w * bars[0]));
        const int top = shown.window_height - shown.box_y - shown.box_height
                        + static_cast<int>(std::lround(h * bars[3]));
        s.shot_crop = std::array<int, 4>{
            left,
            top,
            static_cast<int>(std::lround(w * (1.0f - bars[0] - bars[1]))),
            static_cast<int>(std::lround(h * (1.0f - bars[2] - bars[3]))),
        };
        return;
    }
    // The grid, unless off.
    if (choice(kGrid) == 1) {
        draw_grid(shown);
    }
    // Hidden: only the hint, which fades.
    if (s.photo.hidden) {
        draw_hint();
        return;
    }
    draw_bar();
}

void photo_mode_look(const Shown& shown) {
    // Off, or under the menu: the picture as the game drew it.
    if (!s.photo.on || s.menu_open || shown.box_width <= 0 || shown.box_height <= 0) {
        return;
    }
    const auto look =
        look_now(static_cast<float>(shown.box_width) / static_cast<float>(shown.box_height));
    run_graphics([&] {
        renderer::ui::photo_look::apply(
            shown.window_width,
            shown.window_height,
            shown.box_x,
            shown.box_y,
            shown.box_width,
            shown.box_height,
            look
        );
    });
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
