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
#include <fstream>
#include <numbers>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "common/build_info.h"
#include "debug/menu_ui.h"
#include "debug/overlay.h"
#include "frontend.h"
#include "game/common/frontend/photo_pose.h"
#include "openrac/game_host.h"
#include "platform/input.h"
#include "program/file_places.h"
#include "renderer/ui/photo_look.h"
#include "settings.h"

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

constexpr float kChest = 1.0f;        // game units above the hero's feet the orbit turns round
constexpr float kNearLimit = 6.0f;    // game units: Limit "Near"
constexpr float kMostPoses = 255.0f;  // Pose's slider end: no class has more sequences
constexpr int kDepthBlur = 3;
constexpr int kShotWaitFrames = 90;  // frames a large photo may take before it is given up
// The most pixels a large photo's frame may have: its targets and copies take about 30 bytes a
// pixel, so a phone gets less.
#if defined(__ANDROID__)
constexpr double kShotPixels = 16.0e6;
#else
constexpr double kShotPixels = 40.0e6;
#endif                                 // Focus blur "Depth": the world blurred by distance
constexpr float kFarLimit = 20.0f;     // game units: Limit "Far"
constexpr float kMinFov = 10.0f;       // degrees across, the narrowest lens
constexpr float kMaxFov = 120.0f;      // degrees across, the widest lens
constexpr float kFovStep = 2.0f;       // degrees for a wheel notch or an up or down press
constexpr float kRollRate = 30.0f;     // degrees a second while Z or C is held
constexpr float kPinchUnits = 0.02f;   // game units the eye moves for a pixel of pinch
constexpr float kTouchLook = 1.5f;     // look pixels for a pixel a finger drags
constexpr double kHintSeconds = 3.0;   // the hint with the bar hidden, before it fades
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
    kTime,
    kNextTick,
    kResetLook,
    // Camera, after Reset
    kView,
    kKeepView,
    // Look, after Isolate
    kMyLook,
    kKeepLook,
    // Scene, after Reset look
    kSize,
    kLongExposure,
    kPose,
    kPoseFrame,
    kDetails,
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
    std::array<const char*, 16> names{};
    int count = 0;          // a choice's names
    const char* unit = "";  // after a slider's value: "°", " stops"; empty: a percentage
};

constexpr std::array<const char*, 16> kFilterNames = {
    "None",
    "Warm film",
    "Vivid slide",
    "Cool slide",
    "Tungsten night",
    "Blockbuster",
    "Golden hour",
    "Neon",
    "Dream",
    "Super 8",
    "Bleach bypass",
    "Noir",
    "Silver",
    "Sepia",
    "Comic",
};

constexpr std::array<const char*, 16> kHueNames =
    {"Off", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "Pink"};

// A choice among `count` names; `start` is the one picked at the start.
constexpr Spec choice(
    int tab,
    const char* name,
    const char* tip,
    std::array<const char*, 16> names,
    int count,
    float start = 0.0f
) {
    return {tab, name, tip, Kind::Choice, 0, 0, 0, start, names, count};
}

// A slider from `low` to `high` by `step`; `unit` follows its value, a percentage when empty.
constexpr Spec slider(
    int tab,
    const char* name,
    const char* tip,
    float low,
    float high,
    float step,
    float start,
    const char* unit = ""
) {
    return {tab, name, tip, Kind::Slider, low, high, step, start, {}, 0, unit};
}

// A press that does something.
constexpr Spec action(int tab, const char* name, const char* tip) {
    return {tab, name, tip, Kind::Action};
}

// The settings, in Setting's order.
const std::array<Spec, kSettingCount> kSpecs = {{
    choice(
        0,
        "Mode",
        "Orbit turns round Ratchet; Free fly goes anywhere near him (F)",
        {"Orbit", "Free fly"},
        2
    ),
    slider(
        0,
        "Field of view",
        "How wide the lens sees. The wheel changes it too",
        kMinFov,
        kMaxFov,
        kFovStep,
        0,
        "°"
    ),
    slider(0, "Roll", "Tilts the picture. Z and C turn it too", -45, 45, 1, 0, "°"),
    choice(0, "Speed", "How fast the camera moves", {"Slow", "Normal", "Fast"}, 3, 1),
    choice(0, "Limit", "How far the camera may go from Ratchet", {"Near", "Far", "Off"}, 3, 1),
    choice(0, "Walls", "Keeps the camera out of the level's walls", {"Off", "On"}, 2, 1),
    choice(
        0,
        "Grid",
        "Lines that split the picture in thirds. They are not in the photo",
        {"Off", "Thirds"},
        2,
        1
    ),
    action(0, "Reset", "Puts the camera back where the game's was"),
    choice(
        1,
        "Focus blur",
        "Blurs what is out of focus; Depth blurs by distance, as a real lens. Click or tap to "
        "focus",
        {"Off", "Tilt-shift", "Round", "Depth"},
        4
    ),
    slider(1, "Blur", "How strong the blur is", 0, 1, 0.05f, 0.5f),
    slider(1, "Focus size", "How large the sharp part is", 0.05f, 0.5f, 0.025f, 0.15f),
    slider(
        1, "Aberration", "Splits the colours at the edges, as a cheap lens does", 0, 1, 0.05f, 0
    ),
    choice(2, "Filter", "A ready look for the whole picture", kFilterNames, 15),
    slider(2, "Filter strength", "How much of the filter is used", 0, 1, 0.05f, 1),
    slider(2, "Exposure", "Makes the whole picture brighter or darker", -2, 2, 0.1f, 0, " stops"),
    slider(2, "Contrast", "The gap between bright and dark", -1, 1, 0.05f, 0),
    slider(2, "Highlights", "The bright tones only", -1, 1, 0.05f, 0),
    slider(2, "Shadows", "The dark tones only", -1, 1, 0.05f, 0),
    slider(2, "Saturation", "How strong the colours are", -1, 1, 0.05f, 0),
    slider(2, "Temperature", "Warmer (orange) or cooler (blue)", -1, 1, 0.05f, 0),
    slider(2, "Tint", "Green or magenta", -1, 1, 0.05f, 0),
    slider(2, "Vignette", "Darker corners", 0, 1, 0.05f, 0),
    slider(2, "Grain", "Film grain", 0, 1, 0.05f, 0),
    slider(2, "Sharpen", "Crisper edges", 0, 1, 0.05f, 0),
    choice(2, "Colour pop", "Keeps one colour and makes the rest grey", kHueNames, 9),
    slider(3, "Shade", "Lifts or deepens the shaded parts", -1, 1, 0.05f, 0),
    slider(3, "Light", "How strong the light is on the lit parts", -1, 1, 0.05f, 0),
    choice(
        3,
        "Light colour",
        "The colour of the light",
        {"Game", "Warm", "Cool", "Dusk", "Night", "Neon"},
        6
    ),
    slider(3, "Direction", "Where the soft light comes from", 0, 360, 15, 45, "°"),
    slider(3, "Soft light", "A soft light from one side of the picture", 0, 1, 0.05f, 0),
    slider(3, "Glow", "Bright parts glow", 0, 1, 0.05f, 0),
    choice(4, "Ratchet", "Hides Ratchet and his shadow from the picture", {"Shown", "Hidden"}, 2),
    choice(
        4,
        "Crop",
        "The photo's shape. The saved file is cut to it",
        {"Picture", "16:9", "21:9", "4:5", "1:1", "9:16"},
        6
    ),
    choice(
        4,
        "Time",
        "Still holds the moment; slow lets the game run on, smoothly (T)",
        {"Still", "Slow 1/4", "Slow 1/8", "Slow 1/16"},
        4
    ),
    action(4, "Next tick", "Runs the game one tick on, gliding there (N)"),
    action(4, "Reset look", "Puts the lens, look and light back as the game draws them"),
    choice(0, "View", "Glides back to a kept view (1 to 4)", {"1", "2", "3", "4"}, 4),
    action(0, "Keep view", "Keeps the camera as this view (Shift+1 to 4)"),
    choice(2, "My look", "Puts back a look you kept: filter, colour and light", {"1", "2", "3"}, 3),
    action(2, "Keep look", "Keeps the look and light as yours, for every game"),
    choice(
        4,
        "Size",
        "Draws the photo larger than the window: sharper, a moment slower to take",
        {"Window", "2x", "3x", "4x"},
        4
    ),
    choice(
        4,
        "Long exposure",
        "The photo gathers the game running on for a moment: trails of light and movement",
        {"Off", "Short", "Long", "Longer"},
        4
    ),
    slider(
        4,
        "Pose",
        "Ratchet in one of his own animations from the disc; Game keeps his pose",
        0,
        kMostPoses,
        1,
        0,
        " "
    ),
    slider(4, "Pose frame", "How far through the pose's animation", 0, 1, 0.02f, 0),
    choice(
        4,
        "Photo details",
        "Writes how the photo was made into its file: place, camera and every setting",
        {"Off", "On"},
        2,
        1
    ),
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
    // A pose no further than the hero's last.
    if (setting == kPose) {
        v = std::min(v, static_cast<float>(hero_pose_count()));
    }
    // The field of view is the zoom's; the rest are kept as they are.
    if (setting == kFov) {
        set_fov(v);
    } else {
        value(setting) = v;
    }
}

// The file the kept views and looks live in: photo_mode.ini beside the settings.
std::filesystem::path kept_file() {
    // The settings' place, from the one list of places.
    for (const program::FilePlace& place : program::file_places()) {
        // Only the settings'.
        if (place.id == "settings") {
            return place.folder / "photo_mode.ini";
        }
    }
    return {};
}

// A setting's name in the file: its chip's name, lower case, spaces as underscores.
std::string file_name(int setting) {
    std::string name = kSpecs[setting].name;
    // Each letter.
    for (char& c : name) {
        c = c == ' ' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return name;
}

// The settings a kept look holds: the Look and Light tabs', but not the look slots themselves.
bool in_look(int setting) {
    return (kSpecs[setting].tab == 2 || kSpecs[setting].tab == 3) && setting != kMyLook
           && setting != kKeepLook;
}

// Reads the kept views and looks once. Lines: "view LEVEL SLOT x y z yaw pitch distance height
// orbit zoom roll" and "look SLOT NAME VALUE".
void read_kept() {
    // Read already.
    if (s.photo.kept_read) {
        return;
    }
    s.photo.kept_read = true;
    std::ifstream in(kept_file());
    std::string line;
    // Each line, by its first word.
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::string kind;
        words >> kind;
        // A view: its level, its slot and its camera.
        if (kind == "view") {
            int level = -1;
            int slot = -1;
            SavedPhotoView v;
            int orbit = 1;
            words >> level >> slot >> v.pose.position[0] >> v.pose.position[1] >> v.pose.position[2]
                >> v.pose.yaw >> v.pose.pitch >> v.pose.orbit_distance >> v.pose.orbit_height
                >> orbit >> v.zoom >> v.roll;
            v.pose.orbit = orbit != 0;
            const std::array<float, 9> numbers{
                v.pose.position[0],
                v.pose.position[1],
                v.pose.position[2],
                v.pose.yaw,
                v.pose.pitch,
                v.pose.orbit_distance,
                v.pose.orbit_height,
                v.zoom,
                v.roll,
            };
            const bool finite = std::all_of(numbers.begin(), numbers.end(), [](float n) {
                return std::isfinite(n);
            });
            // Whole, real numbers and in range only.
            if (words && finite && v.zoom > 0.0f && slot >= 0 && slot < 4) {
                s.photo.views[level][static_cast<std::size_t>(slot)] = v;
            }
        } else if (kind == "look") {
            // A look's setting: its slot, the setting's name and its value.
            int slot = -1;
            std::string name;
            float v = 0.0f;
            words >> slot >> name >> v;
            // A real number for a slot there is.
            if (!words || !std::isfinite(v) || slot < 0 || slot >= 3) {
                continue;
            }
            auto& look = s.photo.looks[static_cast<std::size_t>(slot)];
            // A slot's first line starts it from the defaults.
            if (!look) {
                look.emplace();
                // Each setting's default.
                for (int i = 0; i < kSettingCount; ++i) {
                    (*look)[static_cast<std::size_t>(i)] = kSpecs[i].start;
                }
            }
            // The setting by its name.
            for (int i = 0; i < kSettingCount; ++i) {
                // Its name and a look's own.
                if (in_look(i) && file_name(i) == name) {
                    (*look)[static_cast<std::size_t>(i)] = v;
                }
            }
        }
    }
}

// Writes the kept views and looks; a failure only costs them after a restart.
void write_kept() {
    std::ofstream out(kept_file());
    // Each level's views.
    for (const auto& [level, views] : s.photo.views) {
        // Each kept one.
        for (std::size_t slot = 0; slot < views.size(); ++slot) {
            // An empty slot is left out.
            if (!views[slot]) {
                continue;
            }
            const SavedPhotoView& v = *views[slot];
            out << std::format(
                "view {} {} {} {} {} {} {} {} {} {} {} {}\n",
                level,
                slot,
                v.pose.position[0],
                v.pose.position[1],
                v.pose.position[2],
                v.pose.yaw,
                v.pose.pitch,
                v.pose.orbit_distance,
                v.pose.orbit_height,
                v.pose.orbit ? 1 : 0,
                v.zoom,
                v.roll
            );
        }
    }
    // Each kept look, setting by setting.
    for (std::size_t slot = 0; slot < s.photo.looks.size(); ++slot) {
        // An empty slot is left out.
        if (!s.photo.looks[slot]) {
            continue;
        }
        // Each of its settings.
        for (int i = 0; i < kSettingCount; ++i) {
            // A look's own only.
            if (in_look(i)) {
                out << std::format(
                    "look {} {} {}\n",
                    slot,
                    file_name(i),
                    (*s.photo.looks[slot])[static_cast<std::size_t>(i)]
                );
            }
        }
    }
}

// Keeps the camera, its lens and its tilt as view `slot` of this level.
void keep_view(int slot) {
    read_kept();
    const PhotoPose pose = DebugCamera::drawn_photo_pose();
    // No frame drawn since this start yet: nothing of it to keep.
    if (pose.serial != s.photo.serial) {
        return;
    }
    value(kView) = static_cast<float>(slot);
    s.photo.views[s.level][static_cast<std::size_t>(slot)] =
        SavedPhotoView{pose, s.photo.zoom, value(kRoll)};
    write_kept();
}

// Glides back to view `slot` of this level, if one was kept.
void go_view(int slot) {
    read_kept();
    value(kView) = static_cast<float>(slot);
    const auto level = s.photo.views.find(s.level);
    // Nothing kept there.
    if (level == s.photo.views.end() || !level->second[static_cast<std::size_t>(slot)]) {
        return;
    }
    const SavedPhotoView& v = *level->second[static_cast<std::size_t>(slot)];
    s.photo.go_to = v.pose;
    ++s.photo.go_serial;
    value(kMode) = v.pose.orbit ? 0.0f : 1.0f;
    s.photo.zoom = v.zoom;
    set_fov(lens_fov());
    set_slider(kRoll, v.roll);
}

// Keeps the look and light as look `slot`.
void keep_look(int slot) {
    read_kept();
    s.photo.looks[static_cast<std::size_t>(slot)] = s.photo.values;
    write_kept();
}

// Puts back look `slot`, if one was kept; the look eases there.
void use_look(int slot) {
    read_kept();
    const auto& look = s.photo.looks[static_cast<std::size_t>(slot)];
    // Nothing kept there.
    if (!look) {
        return;
    }
    // Each setting a look holds.
    for (int i = 0; i < kSettingCount; ++i) {
        // A look's own only.
        if (in_look(i)) {
            const Spec& spec = kSpecs[i];
            const float v = (*look)[static_cast<std::size_t>(i)];
            // Held to what the setting can be: a file may hold anything.
            value(i) = spec.kind == Kind::Choice
                           ? std::clamp(std::round(v), 0.0f, static_cast<float>(spec.count - 1))
                           : std::clamp(v, spec.low, spec.high);
        }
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
    // Next tick: one tick of the game, shown as a glide.
    if (setting == kNextTick) {
        s.step = true;
        return;
    }
    // Keep view: the camera as the picked view.
    if (setting == kKeepView) {
        keep_view(choice(kView));
        return;
    }
    // Keep look: the look as the picked look.
    if (setting == kKeepLook) {
        keep_look(choice(kMyLook));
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
            // A view or a look slot: picking it puts it back.
            if (setting == kView) {
                go_view(choice(kView));
            } else if (setting == kMyLook) {
                use_look(choice(kMyLook));
            }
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
        case Kind::Choice: {
            const int at = std::clamp(choice(setting), 0, spec.count - 1);
            const std::string name = spec.names[static_cast<std::size_t>(at)];
            const auto views = s.photo.views.find(s.level);
            const bool empty =
                setting == kView
                    ? views == s.photo.views.end() || !views->second[static_cast<std::size_t>(at)]
                    : setting == kMyLook && !s.photo.looks[static_cast<std::size_t>(at)];
            return empty ? name + " (empty)" : name;
        }
        case Kind::Slider: {
            const float v = slider_value(setting);
            // A pose by its number, or the game's own.
            if (setting == kPose) {
                const int n = std::min(static_cast<int>(std::lround(v)), hero_pose_count());
                return n == 0 ? std::string("Game") : std::format("{}", n);
            }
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
        // Only that tab's; the poses only where the hero has poses to show.
        if (kSpecs[i].tab == tab && ((i != kPose && i != kPoseFrame) || hero_pose_count() > 0)) {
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

// The filters, in kFilterNames's order after None. Each copies a film stock's or a colourist's
// way with colour, tuned for the games' bright cartoon worlds: warm film and slide film for
// planets in daylight, tungsten and neon for cities at night, black and white and a comic print.
renderer::ui::photo_look::Grade grade(int n) {
    renderer::ui::photo_look::Grade g;
    // Each filter's settings; the rest stay neutral.
    switch (n) {
        case 1:  // Warm film: soft colour negative film; pastel skin, olive greens, warm light.
            g.contrast = -0.15f;
            g.shoulder = 0.6f;
            g.saturation = 0.92f;
            g.vibrance = 0.15f;
            g.lift = {0.035f, 0.03f, 0.025f};
            g.gain = {1.03f, 1.0f, 0.95f};
            g.shadow_tint = {0.0f, 0.005f, 0.015f};
            g.high_tint = {0.025f, 0.012f, -0.01f};
            g.greens_blues = {-0.03f, -0.25f, -0.01f, -0.1f};
            g.oranges = {0.0f, 0.05f};
            g.halation = 0.08f;
            g.grain = 0.18f;
            g.grain_size = 1.2f;
            break;
        case 2:  // Vivid slide: deep blues and rich greens, strong contrast, as slide film.
            g.matrix = {1.05f, -0.03f, -0.02f, -0.02f, 1.04f, -0.02f, -0.01f, -0.04f, 1.05f};
            g.contrast = 0.28f;
            g.shoulder = 0.4f;
            g.saturation = 1.12f;
            g.vibrance = 0.2f;
            g.lift = {0.0f, 0.0f, 0.01f};
            g.shadow_tint = {0.01f, -0.005f, 0.02f};
            g.greens_blues = {0.01f, 0.18f, 0.0f, 0.1f};
            g.oranges = {0.0f, 0.1f};
            g.vignette = 0.12f;
            g.grain = 0.05f;
            break;
        case 3:  // Cool slide: clean and crisp, cool shadows, clear blue skies.
            g.contrast = 0.2f;
            g.shoulder = 0.3f;
            g.saturation = 1.1f;
            g.gain = {0.97f, 1.0f, 1.04f};
            g.shadow_tint = {-0.01f, 0.0f, 0.03f};
            g.high_tint = {0.0f, 0.005f, 0.01f};
            g.greens_blues = {0.02f, 0.05f, -0.02f, 0.2f};
            g.oranges = {0.0f, -0.05f};
            g.grain = 0.06f;
            break;
        case 4:  // Tungsten night: cinema film for lamp light; cool, with red glow round lights.
            g.contrast = 0.12f;
            g.shoulder = 0.7f;
            g.saturation = 1.05f;
            g.lift = {0.01f, 0.015f, 0.025f};
            g.gain = {0.92f, 1.0f, 1.1f};
            g.shadow_tint = {-0.015f, 0.01f, 0.03f};
            g.high_tint = {0.03f, 0.0f, 0.0f};
            g.oranges = {0.0f, 0.1f};
            g.halation = 0.55f;
            g.halation_colour = {1.0f, 0.25f, 0.1f};
            g.grain = 0.25f;
            g.grain_size = 1.3f;
            break;
        case 5:  // Blockbuster: teal shadows, orange highlights, as an action film's grade.
            g.contrast = 0.25f;
            g.shoulder = 0.5f;
            g.saturation = 1.05f;
            g.lift = {0.0f, 0.01f, 0.015f};
            g.shadow_tint = {-0.03f, 0.01f, 0.045f};
            g.high_tint = {0.05f, 0.02f, -0.03f};
            g.greens_blues = {0.06f, -0.15f, -0.04f, 0.1f};
            g.oranges = {0.0f, 0.2f};
            g.vignette = 0.15f;
            break;
        case 6:  // Golden hour: low sun; amber light, soft glow, violet shadows.
            g.contrast = 0.05f;
            g.shoulder = 0.6f;
            g.saturation = 1.08f;
            g.lift = {0.02f, 0.012f, 0.0f};
            g.gain = {1.12f, 1.02f, 0.82f};
            g.shadow_tint = {0.01f, 0.0f, 0.015f};
            g.high_tint = {0.04f, 0.02f, -0.01f};
            g.greens_blues = {-0.03f, -0.05f, 0.0f, 0.0f};
            g.diffusion = 0.25f;
            g.halation = 0.12f;
            g.halation_colour = {1.0f, 0.55f, 0.2f};
            g.vignette = 0.15f;
            break;
        case 7:  // Neon: magenta lights, cyan shadows, glowing signs.
            g.contrast = 0.22f;
            g.shoulder = 0.5f;
            g.saturation = 1.1f;
            g.vibrance = 0.15f;
            g.lift = {0.01f, 0.0f, 0.02f};
            g.shadow_tint = {0.0f, 0.015f, 0.05f};
            g.high_tint = {0.035f, -0.01f, 0.03f};
            g.greens_blues = {0.06f, 0.0f, 0.03f, 0.1f};
            g.oranges = {-0.03f, 0.2f};
            g.halation = 0.3f;
            g.halation_colour = {1.0f, 0.2f, 0.8f};
            g.diffusion = 0.15f;
            g.vignette = 0.25f;
            break;
        case 8:  // Dream: pastel colours in a soft mist.
            g.contrast = -0.25f;
            g.shoulder = 0.8f;
            g.saturation = 0.9f;
            g.lift = {0.06f, 0.05f, 0.07f};
            g.shadow_tint = {0.01f, 0.0f, 0.02f};
            g.high_tint = {0.035f, 0.01f, 0.035f};
            g.greens_blues = {-0.01f, -0.2f, -0.03f, -0.1f};
            g.diffusion = 0.55f;
            g.halation = 0.1f;
            g.halation_colour = {1.0f, 0.6f, 0.8f};
            break;
        case 9:  // Super 8: a home movie; faded warm colour, heavy grain, dark corners.
            g.contrast = 0.15f;
            g.shoulder = 0.5f;
            g.saturation = 0.85f;
            g.lift = {0.06f, 0.045f, 0.02f};
            g.gain = {1.05f, 0.98f, 0.85f};
            g.high_tint = {0.02f, 0.01f, -0.02f};
            g.greens_blues = {-0.04f, -0.3f, -0.04f, -0.25f};
            g.oranges = {0.0f, 0.1f};
            g.halation = 0.2f;
            g.halation_colour = {1.0f, 0.4f, 0.15f};
            g.diffusion = 0.15f;
            g.grain = 0.45f;
            g.grain_size = 1.8f;
            g.vignette = 0.45f;
            break;
        case 10:  // Bleach bypass: silver kept in the print; little colour, hard contrast.
            g.contrast = 0.45f;
            g.shoulder = 0.2f;
            g.saturation = 0.45f;
            g.gain = {0.98f, 1.0f, 1.02f};
            g.shadow_tint = {-0.005f, 0.0f, 0.005f};
            g.grain = 0.12f;
            g.vignette = 0.2f;
            break;
        case 11:  // Noir: black and white through a red filter; dark skies, hard light.
            g.mono = 1.0f;
            g.mono_weights = {0.55f, 0.4f, 0.05f};
            g.contrast = 0.55f;
            g.shoulder = 0.3f;
            g.grain = 0.3f;
            g.grain_size = 1.2f;
            g.vignette = 0.4f;
            break;
        case 12:  // Silver: soft black and white with fine grain.
            g.mono = 1.0f;
            g.mono_weights = {0.3f, 0.59f, 0.11f};
            g.contrast = 0.1f;
            g.shoulder = 0.6f;
            g.lift = {0.03f, 0.03f, 0.03f};
            g.diffusion = 0.1f;
            g.grain = 0.35f;
            g.grain_size = 1.4f;
            g.vignette = 0.2f;
            break;
        case 13:  // Sepia: an old toned print.
            g.mono = 1.0f;
            g.mono_weights = {0.3f, 0.59f, 0.11f};
            g.mono_tone = {1.12f, 0.92f, 0.68f};
            g.contrast = 0.1f;
            g.shoulder = 0.5f;
            g.lift = {0.04f, 0.03f, 0.015f};
            g.grain = 0.3f;
            g.vignette = 0.4f;
            break;
        case 14:  // Comic: a printed comic; few tones, ink outlines, dots in the shade.
            g.contrast = 0.25f;
            g.saturation = 1.35f;
            g.vibrance = 0.3f;
            g.posterize = 1.0f;
            g.ink = 1.0f;
            g.halftone = 0.8f;
            break;
        default:
            break;
    }
    return g;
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
    // Depth is the world's own pass (photo_view), not the picture's.
    look.blur = choice(kBlur) == 0 || choice(kBlur) == kDepthBlur ? 0.0f : value(kBlurStrength);
    look.blur_round = choice(kBlur) == 2 ? 1.0f : 0.0f;
    look.focus_size = value(kFocusSize);
    look.focus = s.photo.focus;
    look.aberration = value(kAberration);
    look.grade =
        renderer::ui::photo_look::with_strength(grade(choice(kFilter)), value(kFilterStrength));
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
    look.isolate = choice(kIsolate) == 0 ? 0.0f : 1.0f;
    look.isolate_hue = kHues[static_cast<std::size_t>(std::clamp(choice(kIsolate) - 1, 0, 7))];
    look.shade = value(kShade);
    look.light = value(kLight);
    look.light_colour =
        kLightColours[static_cast<std::size_t>(std::clamp(choice(kLightColour), 0, 5))];
    look.light_angle = radians(value(kLightDirection));
    look.wash = value(kWash);
    look.glow = value(kGlow);
    look.bars = crop_bars(aspect);
    // The grain's pattern stays the same while photo mode is on, so the still picture is still.
    look.seed = static_cast<float>(s.photo.serial % 97);
    return look;
}

// Photo mode's motion: what the screen shows, eased each frame toward what the settings ask, so
// nothing jumps: the look, the lens, the bar and its parts.
struct Motion {
    renderer::ui::photo_look::Look look;  // the look as drawn
    float appear = 0.0f;                  // the bar: 0 gone, 1 in place
    float hint = 0.0f;                    // the hint shown while the bar is hidden
    float grid = 0.0f;                    // the thirds' lines
    float flash = 0.0f;                   // the shutter's flash after a photo, from 1 down to 0
    float zoom = 1.0f;                    // the lens's zoom as drawn
    float roll = 0.0f;                    // degrees: the roll as drawn
    float depth = 0.0f;                   // the depth blur's strength as drawn
    int tab = 0;                          // the tab drawn
    int tab_from = 0;                     // the tab before the last change, fading out
    float tab_t = 1.0f;                   // 0 to 1: the change of tab, done at 1
    float tab_dir = 1.0f;                 // its way: 1 to the right, -1 to the left
    float pick_x = -1.0f;  // the picked chip's highlight, from the row's left (below 0: none yet)
    float pick_w = 0.0f;
    float slide = 0.0f;       // the open row's slide
    float slide_from = 0.0f;  // the last tab's row's slide, as it fades out
    float drag = -1.0f;       // the open row's slide a finger set (below 0: it follows the pick)
    float drag_from = 0.0f;   // the slide when that drag began
    int drag_pick = -1;       // the pick then: a new pick lets the row follow it again
    bool dragging = false;    // a finger is sliding the row now
    float width = 0.0f;       // the bar's inner width
    int tip = -1;             // the setting whose tip is shown
    int tip_from = -1;        // the one before, fading out
    float tip_t = 1.0f;       // 0 to 1: the change of tip
    float tip_w = 0.0f;       // the tip plate's width
    std::array<float, kSettingCount> knob{};   // each slider's knob, 0 to 1 along its track
    std::array<float, kSettingCount> track{};  // each slider's track: 0 hidden, 1 shown
    bool shoot_armed = false;                  // the photo is taken next frame, the lens settled
};

Motion motion;

constexpr float kUiRate = 16.0f;      // the bar's parts ease in about a fifth of a second
constexpr float kAppearRate = 11.0f;  // the bar coming and going
constexpr float kLookRate = 9.0f;     // the look, in about a third of a second
constexpr float kLensRate = 12.0f;    // zoom and roll
constexpr float kFlashRate = 6.0f;    // the shutter's flash fading
constexpr float kTabSeconds = 0.32f;  // a change of tab
constexpr float kTipSeconds = 0.22f;  // a change of the tip's line

// The frame's time in seconds, held short after a stall so nothing leaps.
float frame_seconds() {
    return std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
}

// The share of a gap that easing at `rate` closes this frame.
float ease_share(float rate) {
    return 1.0f - std::exp(-rate * frame_seconds());
}

// Moves `v` toward `target`, closing the same share of the gap each second (a soft landing); it
// lands exactly once near.
void ease(float& v, float target, float rate) {
    v += (target - v) * ease_share(rate);
    // Near enough: it lands.
    if (std::abs(target - v) < 1e-4f) {
        v = target;
    }
}

// A soft start and a soft end: 0 to 1 in, 0 to 1 out.
float smooth(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// A quick start and a long soft landing: 0 to 1 in, 0 to 1 out.
float out_cubic(float t) {
    t = 1.0f - std::clamp(t, 0.0f, 1.0f);
    return 1.0f - t * t * t;
}

// How lit item `id` is, eased: toward 1 while `on`, toward 0 after. Kept in ImGui's storage of
// the window being drawn.
float lit(ImGuiID id, bool on) {
    float* v = ImGui::GetStateStorage()->GetFloatRef(id, 0.0f);
    ease(*v, on ? 1.0f : 0.0f, kUiRate);
    return *v;
}

// The picture's box in ImGui's units: its top left and its size.
std::array<float, 4> picture_box(const Shown& shown) {
    const ImVec2 scale = ImGui::GetIO().DisplayFramebufferScale;
    const float sx = scale.x > 0.0f ? scale.x : 1.0f;
    const float sy = scale.y > 0.0f ? scale.y : 1.0f;
    // The box counts rows from the window's bottom, as OpenGL does.
    return {
        static_cast<float>(shown.box_x) / sx,
        static_cast<float>(shown.window_height - shown.box_y - shown.box_height) / sy,
        static_cast<float>(shown.box_width) / sx,
        static_cast<float>(shown.box_height) / sy,
    };
}

// Lines that split the photo in thirds (inside its crop, as the crop eases), under the bar.
void draw_grid(const Shown& shown, float alpha) {
    ImDrawList* list = ImGui::GetBackgroundDrawList();
    const auto [bx, by, bw, bh] = picture_box(shown);
    const auto& bars = motion.look.bars;
    const float x = bx + bw * bars[0];
    const float y = by + bh * bars[3];
    const float w = bw * (1.0f - bars[0] - bars[1]);
    const float h = bh * (1.0f - bars[2] - bars[3]);
    const ImU32 ink = IM_COL32(255, 255, 255, static_cast<int>(56.0f * alpha));  // a faint guide

    // The two lines across and the two down, at a third and two thirds.
    for (int i = 1; i < 3; ++i) {
        const float t = static_cast<float>(i) / 3.0f;
        list->AddLine(ImVec2(x + w * t, y), ImVec2(x + w * t, y + h), ink, 1.0f);
        list->AddLine(ImVec2(x, y + h * t), ImVec2(x + w, y + h * t), ink, 1.0f);
    }
}

// The shutter's flash over the photo just taken, fading.
void draw_flash(const Shown& shown) {
    const auto [bx, by, bw, bh] = picture_box(shown);
    const float a = smooth(motion.flash) * 0.55f;
    ImGui::GetBackgroundDrawList()->AddRectFilled(
        ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(255, 255, 255, static_cast<int>(255 * a))
    );
}

// The key or button that does something, as the device in hand names it.
std::string key_for(const char* key, SDL_GamepadButton button) {
    // A touch screen has no keys to name: the chips are tapped.
    if (drawer_possible() && !s.menu_motion.pad) {
        return "";
    }

    return s.menu_motion.pad ? pad_name(pad_type(), button) : key;
}

float text_width(ImFont* font, const std::string& text) {
    return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, text.c_str()).x;
}

// A row of chips laid out: each chip's width, the whole row's, and where the pick is.
struct Row {
    std::vector<int> settings;
    std::vector<float> widths;
    float total = 0.0f;  // with the gaps
    int pick = 0;        // the picked setting
    float pick_from = 0.0f;
    float pick_width = 0.0f;
};

// Tab `tab`'s chips laid out, `gap` apart. A slider's track grows in as it is picked.
Row row_of(int tab, float gap) {
    Row row;
    row.settings = tab_settings(tab);
    const int at = std::clamp(s.photo.chip[tab], 0, static_cast<int>(row.settings.size()) - 1);
    row.pick = row.settings[static_cast<std::size_t>(at)];
    ImFont* bar = menu_fonts.bar;
    ImFont* strong = menu_fonts.strong;
    // Each chip is its name and value wide, plus its track as much as it is shown.
    for (int setting : row.settings) {
        const std::string v = chip_value(setting);
        const float w = dp(24.0f) + text_width(bar, kSpecs[setting].name)
                        + (v.empty() ? 0.0f : dp(6.0f) + text_width(strong, v))
                        + (dp(kTrackWidth) + dp(12.0f)) * smooth(motion.track[setting]);
        // Where the pick is, for its highlight and the row's slide.
        if (setting == row.pick) {
            row.pick_from = row.total;
            row.pick_width = w;
        }
        row.widths.push_back(w);
        row.total += w + gap;
    }
    row.total -= gap;
    return row;
}

// The slider of a picked chip: its track from `at`, `width` wide, at `alpha`. `live`: a drag or a
// press on it sets the value.
void chip_slider(
    ImDrawList* list, int setting, ImVec2 at, float width, float height, float alpha, bool live
) {
    const Spec& spec = kSpecs[setting];
    // Only the open row's track takes the pointer.
    if (live) {
        ImGui::SetCursorScreenPos(at);
        ImGui::InvisibleButton("##photo_slider", ImVec2(width, height));
        // A press or a drag on the track puts the value under the pointer.
        if (ImGui::IsItemActive()) {
            const float t = std::clamp((ImGui::GetIO().MousePos.x - at.x) / width, 0.0f, 1.0f);
            set_slider(setting, spec.low + (spec.high - spec.low) * t);
        }
    }
    const float middle = at.y + height * 0.5f;
    const float t =
        std::clamp((slider_value(setting) - spec.low) / (spec.high - spec.low), 0.0f, 1.0f);
    float& shown = motion.knob[static_cast<std::size_t>(setting)];
    ease(shown, t, kUiRate * 1.4f);
    const float knob = at.x + width * shown;
    // A slider that can go below zero fills from its middle; the rest from the left.
    const float from = spec.low < 0.0f ? at.x + width * (-spec.low / (spec.high - spec.low)) : at.x;
    const float track = dp(2.0f);
    list->AddRectFilled(
        ImVec2(at.x, middle - track),
        ImVec2(at.x + width, middle + track),
        ui_colors::fade(ui().ink_deep, alpha),
        track
    );
    list->AddRectFilled(
        ImVec2(std::min(from, knob), middle - track),
        ImVec2(std::max(from, knob), middle + track),
        ui_colors::fade(ui().amber, alpha),
        track
    );
    const bool held = live && ImGui::IsItemActive();
    const float grow = lit(ImGui::GetID("##photo_knob"), held);
    list->AddCircleFilled(
        ImVec2(knob, middle), dp(7.0f + 2.0f * grow), ui_colors::fade(ui().gold, alpha)
    );
}

// Take photo's gold plate at `at`, `size`: its button where the bar is `live`, and the plate
// dipping while it is held or the shutter fires. The dip, for what is drawn on it.
float take_photo_plate(
    ImDrawList* list, ImVec2 at, ImVec2 size, float rounding, float alpha, bool live
) {
    bool held = false;
    // Only a live bar or panel takes the press.
    if (live) {
        ImGui::SetCursorScreenPos(at);
        // Pressed: the photo is taken.
        if (ImGui::InvisibleButton("##photo_take", size)) {
            s.photo.shoot = true;
        }
        held = ImGui::IsItemActive();
    }
    const float press =
        std::max(lit(ImGui::GetID("##photo_take_held"), held), smooth(motion.flash));
    const float inset = dp(2.0f) * press;
    list->AddRectFilled(
        ImVec2(at.x + inset, at.y + inset),
        ImVec2(at.x + size.x - inset, at.y + size.y - inset),
        ui_colors::fade(ui_colors::mix(ui().amber, ui().ink_deep, 0.18f * press), alpha),
        rounding
    );
    return inset;
}

// A new pick: its tip comes in, the last one goes.
void follow_tip(int pick) {
    if (pick != motion.tip) {
        motion.tip_from = motion.tip;
        motion.tip = pick;
        motion.tip_t = motion.tip_from < 0 ? 1.0f : 0.0f;
    }
    motion.tip_t = std::min(1.0f, motion.tip_t + frame_seconds() / kTipSeconds);
}

// A chip's button at the cursor, `n` in the open tab's row. A press picks the chip, and a choice
// or an action also moves on; a slider moves on its track. A drag along the row is not a press.
// True while the pointer is over it.
bool chip_button(int setting, std::size_t n, ImVec2 size) {
    const bool pressed =
        ImGui::InvisibleButton(std::format("##photo_chip{}", setting).c_str(), size);
    const float slop = dp(8.0f);
    // A press, not a drag.
    if (pressed && ImGui::GetIO().MouseDragMaxDistanceSqr[0] <= slop * slop) {
        // Only a choice or an action steps.
        if (kSpecs[setting].kind != Kind::Slider) {
            step_setting(setting, 1);
        }
        s.photo.chip[s.photo.tab] = static_cast<int>(n);
    }
    return ImGui::IsItemHovered();
}

// Tab `tab`'s chips from `at` in a row `room` wide, slid left by `slide`, at `alpha`. `live`: the
// open tab's row, which takes presses and shows the eased highlight of the pick.
void draw_row(
    ImDrawList* list,
    const Row& row,
    ImVec2 at,
    float height,
    float gap,
    float slide,
    float alpha,
    bool live
) {
    ImFont* body = menu_fonts.bar;
    ImFont* strong = menu_fonts.strong;
    const float middle = at.y + height * 0.5f;
    const float round = dp(6.0f);
    // The pick's highlight: under the open row it glides to the pick; a fading row keeps its own.
    const float pick_x = live && motion.pick_x >= 0.0f ? motion.pick_x : row.pick_from;
    const float pick_w = live && motion.pick_x >= 0.0f ? motion.pick_w : row.pick_width;
    float x = at.x - slide;
    // Each chip: its ground, lit under the pointer.
    for (std::size_t n = 0; n < row.settings.size(); ++n) {
        const int setting = row.settings[n];
        const ImVec2 a(x, at.y);
        const ImVec2 b(x + row.widths[n], at.y + height);
        bool hovered = false;
        // The open row's chips take presses.
        if (live) {
            ImGui::SetCursorScreenPos(a);
            hovered = chip_button(setting, n, ImVec2(row.widths[n], height));
        }
        const float hover =
            lit(ImGui::GetID(std::format("##photo_hover{}", setting).c_str()), hovered);
        list->AddRectFilled(
            a,
            b,
            ui_colors::fade(ui_colors::mix(ui().control_card, ui().control_card_hi, hover), alpha),
            round
        );
        x += row.widths[n] + gap;
    }
    // The pick's highlight, over the grounds.
    list->AddRectFilled(
        ImVec2(at.x - slide + pick_x, at.y),
        ImVec2(at.x - slide + pick_x + pick_w, at.y + height),
        ui_colors::fade(ui_colors::mix(ui().ink, ui().amber, 0.22f), alpha),
        round
    );
    x = at.x - slide;
    // Each chip's name and value; the picked one's in gold, eased; its slider after them.
    for (std::size_t n = 0; n < row.settings.size(); ++n) {
        const int setting = row.settings[n];
        const bool on = setting == row.pick;
        const float glow = live
                               ? lit(ImGui::GetID(std::format("##photo_on{}", setting).c_str()), on)
                               : (on ? 1.0f : 0.0f);
        const char* name = kSpecs[setting].name;
        const std::string value = chip_value(setting);
        float tx = x + dp(12.0f);
        list->AddText(
            body,
            body->FontSize,
            ImVec2(tx, beside_caps(body, middle)),
            ui_colors::fade(ui_colors::mix(ui().soft, ui().gold, glow), alpha),
            name
        );
        tx += text_width(body, name);
        // A chip with no value (Reset) is its name alone.
        if (!value.empty()) {
            tx += dp(6.0f);
            list->AddText(
                strong,
                strong->FontSize,
                ImVec2(tx, beside_caps(strong, middle)),
                ui_colors::fade(ui_colors::mix(ui().text, ui().gold, glow), alpha),
                value.c_str()
            );
        }
        const float track_in = smooth(motion.track[static_cast<std::size_t>(setting)]);
        // A slider's track, as far as it has grown in.
        if (kSpecs[setting].kind == Kind::Slider && track_in > 0.01f) {
            const float track = dp(kTrackWidth);
            chip_slider(
                list,
                setting,
                ImVec2(x + row.widths[n] - (track + dp(12.0f)) * track_in, at.y),
                track * track_in,
                height,
                alpha * track_in,
                live && on
            );
        }
        x += row.widths[n] + gap;
    }
}

// The bar's and the panel's icons: the tabs', the actions' and Take photo's.
enum class Icon {
    Camera,
    Lens,
    Look,
    Light,
    Scene,
    Hud,
    Hide,
    Leave
};

// Each tab's icon.
constexpr std::array<Icon, kTabs.size()> kTabIcons =
    {Icon::Camera, Icon::Lens, Icon::Look, Icon::Light, Icon::Scene};

// Icon `icon` centred on `c`, `size` across, in strokes of `ink`; drawn as lines, so it stays
// sharp at any scale.
void draw_icon(ImDrawList* list, Icon icon, ImVec2 c, float size, ImU32 ink) {
    const float u = size / 20.0f;  // one unit of the 20-unit square the icons are drawn in
    const float line = std::max(1.0f, 1.8f * u);
    const auto p = [&](float x, float y) {
        return ImVec2(c.x + x * u, c.y + y * u);
    };
    // Each icon's strokes.
    switch (icon) {
        case Icon::Camera:  // a camera: its body, the top and the lens
            list->AddRect(p(-9.0f, -5.0f), p(9.0f, 7.0f), ink, 2.5f * u, 0, line);
            list->PathLineTo(p(-4.0f, -5.0f));
            list->PathLineTo(p(-2.5f, -8.0f));
            list->PathLineTo(p(2.5f, -8.0f));
            list->PathLineTo(p(4.0f, -5.0f));
            list->PathStroke(ink, 0, line);
            list->AddCircle(p(0.0f, 1.0f), 3.6f * u, ink, 0, line);
            break;
        case Icon::Lens:  // a lens: its ring and the aperture's blades
            list->AddCircle(c, 9.0f * u, ink, 0, line);
            list->AddNgon(c, 4.4f * u, ink, 6, line);
            break;
        case Icon::Look:  // a filter: three overlapping colours
            list->AddCircle(p(0.0f, -3.2f), 5.0f * u, ink, 0, line);
            list->AddCircle(p(-3.6f, 3.0f), 5.0f * u, ink, 0, line);
            list->AddCircle(p(3.6f, 3.0f), 5.0f * u, ink, 0, line);
            break;
        case Icon::Light:  // a sun: its disc and eight rays
            list->AddCircle(c, 4.0f * u, ink, 0, line);
            // Each ray.
            for (int i = 0; i < 8; ++i) {
                const float t = static_cast<float>(i) * 0.785398f;
                list->AddLine(
                    p(std::cos(t) * 6.8f, std::sin(t) * 6.8f),
                    p(std::cos(t) * 9.2f, std::sin(t) * 9.2f),
                    ink,
                    line
                );
            }
            break;
        case Icon::Scene:  // a landscape: two peaks and a sun
            list->PathLineTo(p(-9.0f, 7.0f));
            list->PathLineTo(p(-3.0f, -2.0f));
            list->PathLineTo(p(1.0f, 3.0f));
            list->PathLineTo(p(4.0f, -1.0f));
            list->PathLineTo(p(9.0f, 7.0f));
            list->PathStroke(ink, ImDrawFlags_Closed, line);
            list->AddCircle(p(4.5f, -6.5f), 2.0f * u, ink, 0, line);
            break;
        case Icon::Hud:  // the screen with the game's bars on it
            list->AddRect(p(-9.0f, -7.0f), p(9.0f, 7.0f), ink, 2.5f * u, 0, line);
            list->AddLine(p(-5.5f, -3.0f), p(-0.5f, -3.0f), ink, line);
            list->AddLine(p(-5.5f, 0.0f), p(-2.5f, 0.0f), ink, line);
            list->AddCircleFilled(p(4.5f, 3.0f), 1.6f * u, ink);
            break;
        case Icon::Hide:  // an eye, struck out: the panel goes
            list->PathLineTo(p(-9.0f, 0.0f));
            list->PathBezierQuadraticCurveTo(p(0.0f, -9.0f), p(9.0f, 0.0f));
            list->PathBezierQuadraticCurveTo(p(0.0f, 9.0f), p(-9.0f, 0.0f));
            list->PathStroke(ink, 0, line);
            list->AddCircle(c, 2.6f * u, ink, 0, line);
            list->AddLine(p(-7.5f, -7.5f), p(7.5f, 7.5f), ink, line);
            break;
        case Icon::Leave:  // out through a door
            list->PathLineTo(p(-1.0f, -8.0f));
            list->PathLineTo(p(-8.0f, -8.0f));
            list->PathLineTo(p(-8.0f, 8.0f));
            list->PathLineTo(p(-1.0f, 8.0f));
            list->PathStroke(ink, 0, line);
            list->AddLine(p(-3.0f, 0.0f), p(8.5f, 0.0f), ink, line);
            list->PathLineTo(p(4.5f, -4.0f));
            list->PathLineTo(p(8.5f, 0.0f));
            list->PathLineTo(p(4.5f, 4.0f));
            list->PathStroke(ink, 0, line);
            break;
    }
}

// The bar's actions, as their keys: 0 the HUD's switch, 1 Hide, 2 Leave.
void press_action(int n) {
    // Which of the three it was.
    if (n == 0) {
        s.photo.hud = !s.photo.hud;
    } else if (n == 1) {
        s.photo.hidden = true;
        s.photo.hidden_at = ImGui::GetTime();
    } else {
        leave_photo_mode();
    }
}

// The bar's first line: the tabs (with their keys), then what the other keys do, each pressable:
// the game's HUD, hiding the bar, leaving. Returns the line's width; draws it only when `list` is
// set, at `alpha`; `live`: it takes presses.
float top_line(ImDrawList* list, ImVec2 at, float height, float alpha, bool live) {
    ImFont* strong = menu_fonts.strong;
    const float middle = at.y + height * 0.5f;
    const float round = dp(6.0f);
    float x = at.x;
    const std::string previous = key_for("Shift+Tab", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    const std::string next = key_for("Tab", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
    // The key to the last tab, where the device has one.
    if (!previous.empty()) {
        x += (list != nullptr ? key_cap(list, x, middle, previous, alpha) : key_cap_width(previous))
             + dp(6.0f);
    }
    const auto open = static_cast<std::size_t>(s.photo.tab);
    const float icon = dp(18.0f);
    // Each tab: an icon; the open one grows to show its name on the gold. Measured, each is as
    // it ends up.
    for (std::size_t i = 0; i < kTabs.size(); ++i) {
        const float grown =
            list != nullptr
                ? lit(ImGui::GetID(std::format("##photo_tab_on{}", i).c_str()), i == open)
                : (i == open ? 1.0f : 0.0f);
        const float name_w = grown * (text_width(strong, kTabs[i]) + dp(8.0f));
        const float w = icon + dp(20.0f) + name_w;
        // Drawn and pressable.
        if (list != nullptr) {
            bool hovered = false;
            // A press opens it.
            if (live) {
                ImGui::SetCursorScreenPos(ImVec2(x, at.y));
                // Pressed: that tab opens.
                if (ImGui::InvisibleButton(
                        std::format("##photo_tab{}", i).c_str(), ImVec2(w, height)
                    )) {
                    s.photo.tab = static_cast<int>(i);
                }
                hovered = ImGui::IsItemHovered() && i != open;
            }
            const float hover =
                lit(ImGui::GetID(std::format("##photo_tab_hover{}", i).c_str()), hovered);
            list->AddRectFilled(
                ImVec2(x, at.y),
                ImVec2(x + w, at.y + height),
                ui_colors::fade(
                    ui_colors::mix(ui().control_card, ui().amber, grown),
                    alpha * std::max(hover, grown)
                ),
                round
            );
            const ImU32 ink =
                ui_colors::fade(ui_colors::mix(ui().text, ui().bar_ink, grown), alpha);
            draw_icon(list, kTabIcons[i], ImVec2(x + dp(10.0f) + icon * 0.5f, middle), icon, ink);
            // The open tab's name, fading in as it grows.
            if (grown > 0.01f) {
                list->PushClipRect(ImVec2(x, at.y), ImVec2(x + w, at.y + height), true);
                list->AddText(
                    strong,
                    strong->FontSize,
                    ImVec2(x + dp(10.0f) + icon + dp(8.0f), beside_caps(strong, middle)),
                    ui_colors::fade(ui().bar_ink, alpha * grown),
                    kTabs[i]
                );
                list->PopClipRect();
            }
        }
        x += w + dp(4.0f);
    }
    // The key to the next tab.
    if (!next.empty()) {
        x += dp(2.0f)
             + (list != nullptr ? key_cap(list, x + dp(2.0f), middle, next, alpha)
                                : key_cap_width(next));
    }
    x += dp(24.0f);

    struct Action {
        const char* id;
        std::string key;
        Icon icon;
    };

    const Action actions[] = {
        {"##photo_hud", key_for("U", SDL_GAMEPAD_BUTTON_NORTH), Icon::Hud},
        {"##photo_hide", key_for("H", SDL_GAMEPAD_BUTTON_WEST), Icon::Hide},
        {"##photo_leave", key_for("Esc", SDL_GAMEPAD_BUTTON_EAST), Icon::Leave},
    };
    // Each action: its key's cap, then its name.
    for (std::size_t n = 0; n < std::size(actions); ++n) {
        const Action& a = actions[n];
        const float caps = a.key.empty() ? 0.0f : key_cap_width(a.key) + dp(6.0f);
        const float w = caps + icon + dp(20.0f);
        // Measured only.
        if (list == nullptr) {
            x += w + dp(4.0f);
            continue;
        }
        bool pressed = false;
        bool hovered = false;
        // Only a live bar takes presses.
        if (live) {
            ImGui::SetCursorScreenPos(ImVec2(x, at.y));
            pressed = ImGui::InvisibleButton(a.id, ImVec2(w, height));
            hovered = ImGui::IsItemHovered();
        }
        const float hover = lit(ImGui::GetID(a.id), hovered);
        const float on = lit(ImGui::GetID("##photo_hud_on"), n == 0 && s.photo.hud);
        list->AddRectFilled(
            ImVec2(x, at.y),
            ImVec2(x + w, at.y + height),
            ui_colors::fade(
                ui_colors::mix(ui().control_card, ui_colors::mix(ui().ink, ui().amber, 0.22f), on),
                alpha * std::max(hover, on)
            ),
            round
        );
        float tx = x + dp(10.0f);
        // The key's cap comes first, where the device has one.
        if (!a.key.empty()) {
            tx += key_cap(list, tx, middle, a.key, alpha) + dp(6.0f);
        }
        draw_icon(
            list,
            a.icon,
            ImVec2(tx + icon * 0.5f, middle),
            icon,
            ui_colors::fade(ui_colors::mix(ui().text, ui().gold, on), alpha)
        );
        // Each action does what its key does.
        if (pressed) {
            press_action(static_cast<int>(n));
        }
        x += w + dp(4.0f);
    }
    return x - at.x;
}

// The tip of the picked chip on a small plate above the bar; a new tip fades in over the old one
// as the plate's width follows it.
void draw_tip(ImDrawList* list, float bottom, float height, float alpha) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImFont* bar = menu_fonts.bar;
    const int pick = picked();
    follow_tip(pick);
    const char* tip = kSpecs[pick].tip;
    const float want = text_width(bar, tip) + dp(24.0f);
    // The first frame: the plate starts at its width.
    if (motion.tip_w <= 0.0f) {
        motion.tip_w = want;
    }
    ease(motion.tip_w, want, kUiRate);
    const ImVec2 a(viewport->Pos.x + (viewport->Size.x - motion.tip_w) * 0.5f, bottom - height);
    list->AddRectFilled(
        a,
        ImVec2(a.x + motion.tip_w, a.y + height),
        ui_colors::fade(ui().panel, 0.94f * alpha),
        dp(6.0f)
    );
    list->PushClipRect(a, ImVec2(a.x + motion.tip_w, a.y + height), true);
    const float t = out_cubic(motion.tip_t);
    const float middle = a.y + height * 0.5f;
    // The tip going out, rising away.
    if (motion.tip_from >= 0 && t < 1.0f) {
        const char* old = kSpecs[motion.tip_from].tip;
        const float w = text_width(bar, old);
        list->AddText(
            bar,
            bar->FontSize,
            ImVec2(
                viewport->Pos.x + (viewport->Size.x - w) * 0.5f,
                beside_caps(bar, middle) - dp(6.0f) * t
            ),
            ui_colors::fade(ui().text, alpha * (1.0f - t)),
            old
        );
    }
    const float w = text_width(bar, tip);
    list->AddText(
        bar,
        bar->FontSize,
        ImVec2(
            viewport->Pos.x + (viewport->Size.x - w) * 0.5f,
            beside_caps(bar, middle) + dp(6.0f) * (1.0f - t)
        ),
        ui_colors::fade(ui().text, alpha * t),
        tip
    );
    list->PopClipRect();
}

// A new tab: the change starts, from the way it went (the short way round the ends). The
// sliders' tracks grow in on the pick and out off it.
void follow_tab() {
    // A new tab.
    if (s.photo.tab != motion.tab) {
        int step = s.photo.tab - motion.tab;
        const int count = static_cast<int>(kTabs.size());
        // Past the ends: the other way is shorter.
        if (std::abs(step) > count / 2) {
            step = step > 0 ? step - count : step + count;
        }
        motion.tab_dir = step >= 0 ? 1.0f : -1.0f;
        motion.tab_from = motion.tab;
        motion.tab = s.photo.tab;
        motion.tab_t = 0.0f;
        motion.slide_from = motion.slide;
        motion.slide = 0.0f;
        motion.drag = -1.0f;
        motion.pick_x = -1.0f;
    }
    motion.tab_t = std::min(1.0f, motion.tab_t + frame_seconds() / kTabSeconds);

    const int pick = picked();
    // Each slider's track.
    for (int i = 0; i < kSettingCount; ++i) {
        ease(
            motion.track[static_cast<std::size_t>(i)],
            i == pick && kSpecs[i].kind == Kind::Slider ? 1.0f : 0.0f,
            kUiRate
        );
    }
}

// The bar at the foot of the picture: the tab line, then the open tab's chips and Take photo; the
// picked chip's tip above it. `appear` (0 to 1) brings it up from below as it fades in; `live`:
// it takes presses. A change of tab slides the old row out and the new one in; a row too long
// for the bar slides to keep the pick in view; the bar's width follows its row.
void draw_bar(float appear, bool live) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float touch = drawer_possible() ? 1.2f : 1.0f;  // a thumb's rows on a touch screen
    const float chip_h = dp(36.0f) * touch;
    const float line_h = dp(30.0f) * touch;
    const float pad = dp(10.0f);
    const float gap = dp(6.0f);
    const float margin = dp(20.0f);
    const float alpha = appear;
    const float drop = (1.0f - out_cubic(appear)) * dp(28.0f);

    follow_tab();
    const int pick = picked();
    const Row row = row_of(s.photo.tab, gap);
    const std::string shoot_key = key_for("Enter", SDL_GAMEPAD_BUTTON_SOUTH);
    const float shoot_w =
        dp(40.0f) + dp(22.0f) + (shoot_key.empty() ? 0.0f : dp(8.0f) + key_cap_width(shoot_key));
    const float most = viewport->Size.x - margin * 2.0f - pad * 2.0f;
    const float want = std::min(
        std::max(row.total + gap + shoot_w, top_line(nullptr, ImVec2(), line_h, 1, false)), most
    );
    // The first frame: the bar starts at its width.
    if (motion.width <= 0.0f) {
        motion.width = want;
    }
    ease(motion.width, want, kUiRate);
    const float inner = motion.width;
    const float width = inner + pad * 2.0f;
    const float height = pad * 2.0f + line_h + gap + chip_h;
    const ImVec2 a(
        viewport->Pos.x + (viewport->Size.x - width) * 0.5f,
        viewport->Pos.y + viewport->Size.y - margin - height + drop
    );

    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x, a.y - line_h - gap));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, height + line_h + gap));
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground
                             | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav
                             | ImGuiWindowFlags_NoFocusOnAppearing;
    // A bar on its way out takes nothing.
    if (!live) {
        flags |= ImGuiWindowFlags_NoInputs;
    }
    ImGui::Begin("##photo_bar", nullptr, flags);
    ImDrawList* list = ImGui::GetWindowDrawList();

    draw_tip(list, a.y - gap, line_h, alpha);

    // The bar's ground: the panel coal, a little see-through, as the launcher's title box.
    list->AddRectFilled(
        a, ImVec2(a.x + width, a.y + height), ui_colors::fade(ui().panel, 0.94f * alpha), dp(12.0f)
    );
    list->PushClipRect(a, ImVec2(a.x + width, a.y + height), true);
    top_line(list, ImVec2(a.x + pad, a.y + pad), line_h, alpha, live);
    list->PopClipRect();

    // The pick's highlight glides to the pick; the row slides to keep it in view.
    const float room = inner - shoot_w - gap;
    // The first frame of a row: the highlight starts on the pick.
    if (motion.pick_x < 0.0f) {
        motion.pick_x = row.pick_from;
        motion.pick_w = row.pick_width;
    }
    ease(motion.pick_x, row.pick_from, kUiRate);
    ease(motion.pick_w, row.pick_width, kUiRate);
    const float y = a.y + pad + line_h + gap;
    const float slop = dp(8.0f);
    const ImVec2 held_at = ImGui::GetIO().MouseClickedPos[0];
    const float pick_at = a.x + pad - motion.slide + row.pick_from;
    // The picked slider's own drag moves its knob, not the row.
    const bool on_slider = pick >= 0 && kSpecs[pick].kind == Kind::Slider && held_at.x >= pick_at
                           && held_at.x <= pick_at + row.pick_width;
    // Let go: the next drag starts anew.
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        motion.dragging = false;
    }
    // A finger or the mouse dragging a row longer than its room slides it by hand.
    if (live && row.total > room && (motion.dragging || !on_slider)
        && ImGui::IsMouseDragging(ImGuiMouseButton_Left, slop) && held_at.x >= a.x + pad
        && held_at.x <= a.x + pad + room && held_at.y >= y && held_at.y <= y + chip_h) {
        // The drag's first frame: it starts from where the row is.
        if (!motion.dragging) {
            motion.dragging = true;
            motion.drag_from = motion.slide;
        }
        motion.drag = std::clamp(
            motion.drag_from - ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, slop).x,
            0.0f,
            row.total - room
        );
        motion.drag_pick = pick;
    }
    // A new pick (a key, a tap): the row follows it again.
    if (motion.drag >= 0.0f && (pick != motion.drag_pick || row.total <= room)) {
        motion.drag = -1.0f;
    }
    const float slide =
        motion.drag >= 0.0f ? motion.drag
        : row.total > room
            ? std::clamp(
                  row.pick_from + row.pick_width * 0.5f - room * 0.5f, 0.0f, row.total - room
              )
            : 0.0f;
    ease(motion.slide, slide, kUiRate);

    // The rows: the open one coming in from the way the tab went, the last one going out.
    const float t = out_cubic(motion.tab_t);
    const float shift = dp(36.0f) * motion.tab_dir;
    list->PushClipRect(
        ImVec2(a.x + pad, y - dp(2.0f)), ImVec2(a.x + pad + room, y + chip_h + dp(2.0f)), true
    );
    // The last tab's row, fading out the other way.
    if (motion.tab_t < 1.0f && motion.tab_from != motion.tab) {
        draw_row(
            list,
            row_of(motion.tab_from, gap),
            ImVec2(a.x + pad - shift * t, y),
            chip_h,
            gap,
            motion.slide_from,
            alpha * (1.0f - smooth(motion.tab_t * 1.6f)),
            false
        );
    }
    draw_row(
        list,
        row,
        ImVec2(a.x + pad + shift * (1.0f - t), y),
        chip_h,
        gap,
        motion.slide,
        alpha * smooth(motion.tab_t * 1.25f),
        live
    );
    list->PopClipRect();
    // Soft edges where the row runs on past its room, so chips fade out instead of being cut.
    const float edge = dp(28.0f);
    const ImU32 ground = ui_colors::fade(ui().panel, 0.94f * alpha);
    const ImU32 clear = ui_colors::fade(ui().panel, 0.0f);
    // Chips past the right end.
    if (motion.slide < row.total - room - 0.5f) {
        const float right = a.x + pad + room;
        list->AddRectFilledMultiColor(
            ImVec2(right - edge, y), ImVec2(right + gap, y + chip_h), clear, ground, ground, clear
        );
    }
    // Chips past the left end.
    if (motion.slide > 0.5f) {
        const float left = a.x + pad;
        list->AddRectFilledMultiColor(
            ImVec2(left - gap, y), ImVec2(left + edge, y + chip_h), ground, clear, clear, ground
        );
    }

    // Take photo: the main button, flat gold with a dark camera; it dips as the shutter fires.
    const float x = a.x + pad + inner - shoot_w;
    const float inset =
        take_photo_plate(list, ImVec2(x, y), ImVec2(shoot_w, chip_h), dp(6.0f), alpha, live);
    const float middle = y + chip_h * 0.5f;
    draw_icon(
        list,
        Icon::Camera,
        ImVec2(x + dp(20.0f) + dp(11.0f), middle),
        dp(22.0f) - inset,
        ui_colors::fade(ui().bar_ink, alpha)
    );
    // The key that takes it, where the device has one.
    if (!shoot_key.empty()) {
        key_cap(list, x + dp(20.0f) + dp(22.0f) + dp(8.0f), middle, shoot_key, alpha);
    }
    ImGui::End();
}

// A touch screen's bar: a panel on the right (user), so the picture keeps its foot. The tabs at
// its top, the open tab's chips one to a line (the picked slider's track under it), the picked
// chip's tip, then the actions and Take photo. `appear` slides it in from the right; `live`: it
// takes presses. The list slides to keep the pick in view, and a finger drags it.
void draw_panel(float appear, bool live) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImFont* body = menu_fonts.bar;
    ImFont* strong = menu_fonts.strong;
    const float margin = dp(12.0f);
    const float pad = dp(10.0f);
    const float gap = dp(6.0f);
    const float round = dp(6.0f);
    const float tab_h = dp(36.0f);
    const float chip_h = dp(40.0f);
    const float track_h = dp(28.0f);
    const float tip_h = dp(36.0f);
    const float width = std::min(dp(300.0f), viewport->Size.x * 0.42f);
    const float height = viewport->Size.y - margin * 2.0f;
    const float alpha = appear;
    const ImVec2 a(
        viewport->Pos.x + viewport->Size.x - margin - width
            + (1.0f - out_cubic(appear)) * (width + margin),
        viewport->Pos.y + margin
    );
    const float inner = width - pad * 2.0f;
    follow_tab();
    const int pick = picked();

    ImGui::SetNextWindowPos(a);
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground
                             | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav
                             | ImGuiWindowFlags_NoFocusOnAppearing;
    // A panel on its way out takes nothing.
    if (!live) {
        flags |= ImGuiWindowFlags_NoInputs;
    }
    ImGui::Begin("##photo_bar", nullptr, flags);
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(
        a, ImVec2(a.x + width, a.y + height), ui_colors::fade(ui().panel, 0.94f * alpha), dp(12.0f)
    );

    // The tabs: an icon each; the open one grows to show its name on the gold, the others
    // share what is left.
    const auto open = static_cast<std::size_t>(s.photo.tab);
    const float icon = dp(20.0f);
    std::array<float, kTabs.size()> grown{};
    float named = 0.0f;
    // How far each tab has grown to show its name.
    for (std::size_t i = 0; i < kTabs.size(); ++i) {
        grown[i] = lit(ImGui::GetID(std::format("##photo_tab_on{}", i).c_str()), i == open);
        named += grown[i] * (text_width(strong, kTabs[i]) + dp(8.0f));
    }
    const float plain_w = (inner - named - gap * static_cast<float>(kTabs.size() - 1))
                          / static_cast<float>(kTabs.size());
    const float tabs_y = a.y + pad;
    float tab_x = a.x + pad;
    // Each tab: pressable; the icon dark on the gold, light elsewhere.
    for (std::size_t i = 0; i < kTabs.size(); ++i) {
        const float name_w = grown[i] * (text_width(strong, kTabs[i]) + dp(8.0f));
        const float w = plain_w + name_w;
        // A press opens it.
        if (live) {
            ImGui::SetCursorScreenPos(ImVec2(tab_x, tabs_y));
            // Pressed: that tab opens.
            if (ImGui::InvisibleButton(std::format("##photo_tab{}", i).c_str(), ImVec2(w, tab_h))) {
                s.photo.tab = static_cast<int>(i);
            }
        }
        list->AddRectFilled(
            ImVec2(tab_x, tabs_y),
            ImVec2(tab_x + w, tabs_y + tab_h),
            ui_colors::fade(ui_colors::mix(ui().control_card, ui().amber, grown[i]), alpha),
            round
        );
        const ImU32 ink = ui_colors::fade(ui_colors::mix(ui().text, ui().bar_ink, grown[i]), alpha);
        const float left = tab_x + (w - icon - name_w) * 0.5f;
        draw_icon(list, kTabIcons[i], ImVec2(left + icon * 0.5f, tabs_y + tab_h * 0.5f), icon, ink);
        // The open tab's name, fading in as it grows.
        if (grown[i] > 0.01f) {
            list->PushClipRect(ImVec2(tab_x, tabs_y), ImVec2(tab_x + w, tabs_y + tab_h), true);
            list->AddText(
                strong,
                strong->FontSize,
                ImVec2(left + icon + dp(8.0f), beside_caps(strong, tabs_y + tab_h * 0.5f)),
                ui_colors::fade(ui().bar_ink, alpha * grown[i]),
                kTabs[i]
            );
            list->PopClipRect();
        }
        tab_x += w + gap;
    }

    // The foot: the actions, then Take photo under the thumb, in one line; the tip above.
    const float shoot_h = dp(44.0f);
    const float shoot_y = a.y + height - pad - shoot_h;
    const float tip_y = shoot_y - gap - tip_h;
    const float list_top = tabs_y + tab_h + gap * 2.0f;
    const float list_bottom = tip_y - gap;
    const float room = std::max(0.0f, list_bottom - list_top);

    // The open tab's chips, each line's height (a picked slider's track adds to it).
    const std::vector<int> settings = tab_settings(s.photo.tab);
    std::vector<float> heights;
    float total = 0.0f;
    float pick_top = 0.0f;
    float pick_h = 0.0f;
    // Each chip's line.
    for (int setting : settings) {
        const float h = chip_h + track_h * smooth(motion.track[static_cast<std::size_t>(setting)]);
        // The pick's place, for the slide.
        if (setting == pick) {
            pick_top = total;
            pick_h = h;
        }
        heights.push_back(h);
        total += h + gap;
    }
    total = std::max(0.0f, total - gap);
    const float slop = dp(8.0f);
    const ImVec2 held_at = ImGui::GetIO().MouseClickedPos[0];
    // Let go: the next drag starts anew.
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        motion.dragging = false;
    }
    const float pick_at = list_top - motion.slide + pick_top;
    // The picked slider's own drag moves its knob, not the list.
    const bool on_slider = kSpecs[pick].kind == Kind::Slider && held_at.y >= pick_at + chip_h
                           && held_at.y <= pick_at + pick_h;
    // A finger dragging a list longer than its room slides it.
    if (live && total > room && (motion.dragging || !on_slider)
        && ImGui::IsMouseDragging(ImGuiMouseButton_Left, slop) && held_at.x >= a.x
        && held_at.x <= a.x + width && held_at.y >= list_top && held_at.y <= list_bottom) {
        // The drag's first frame: it starts from where the list is.
        if (!motion.dragging) {
            motion.dragging = true;
            motion.drag_from = motion.slide;
        }
        motion.drag = std::clamp(
            motion.drag_from - ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, slop).y,
            0.0f,
            total - room
        );
        motion.drag_pick = pick;
    }
    // A new pick: the list follows it again.
    if (motion.drag >= 0.0f && (pick != motion.drag_pick || total <= room)) {
        motion.drag = -1.0f;
    }
    const float slide = motion.drag >= 0.0f ? motion.drag
                        : total > room
                            ? std::clamp(pick_top + pick_h * 0.5f - room * 0.5f, 0.0f, total - room)
                            : 0.0f;
    ease(motion.slide, slide, kUiRate);

    // The lines, the open tab's coming in from the way it went.
    const float t = out_cubic(motion.tab_t);
    const float shift = dp(28.0f) * motion.tab_dir * (1.0f - t);
    const float rows_alpha = alpha * smooth(motion.tab_t * 1.25f);
    list->PushClipRect(ImVec2(a.x, list_top), ImVec2(a.x + width, list_bottom), true);
    float y = list_top - motion.slide;
    // Each chip: its ground, name, value and, picked, its slider.
    for (std::size_t n = 0; n < settings.size(); ++n) {
        const int setting = settings[n];
        const float x = a.x + pad + shift;
        const float h = heights[n];
        const bool on = setting == pick;
        bool hovered = false;
        // Only a live panel's lines take presses, inside the list.
        if (live && y + chip_h > list_top && y < list_bottom) {
            ImGui::SetCursorScreenPos(ImVec2(x, y));
            hovered = chip_button(setting, n, ImVec2(inner, chip_h));
        }
        const float hover =
            lit(ImGui::GetID(std::format("##photo_hover{}", setting).c_str()), hovered);
        const float glow = lit(ImGui::GetID(std::format("##photo_on{}", setting).c_str()), on);
        list->AddRectFilled(
            ImVec2(x, y),
            ImVec2(x + inner, y + h),
            ui_colors::fade(
                ui_colors::mix(
                    ui_colors::mix(ui().control_card, ui().control_card_hi, hover),
                    ui_colors::mix(ui().ink, ui().amber, 0.22f),
                    glow
                ),
                rows_alpha
            ),
            round
        );
        const float middle = y + chip_h * 0.5f;
        list->AddText(
            body,
            body->FontSize,
            ImVec2(x + dp(12.0f), beside_caps(body, middle)),
            ui_colors::fade(ui_colors::mix(ui().soft, ui().gold, glow), rows_alpha),
            kSpecs[setting].name
        );
        const std::string value = chip_value(setting);
        // A chip with no value (Reset) is its name alone.
        if (!value.empty()) {
            list->AddText(
                strong,
                strong->FontSize,
                ImVec2(
                    x + inner - dp(12.0f) - text_width(strong, value), beside_caps(strong, middle)
                ),
                ui_colors::fade(ui_colors::mix(ui().text, ui().gold, glow), rows_alpha),
                value.c_str()
            );
        }
        const float track_in = smooth(motion.track[static_cast<std::size_t>(setting)]);
        // A picked slider's track, as far as it has grown in.
        if (kSpecs[setting].kind == Kind::Slider && track_in > 0.01f) {
            chip_slider(
                list,
                setting,
                ImVec2(x + dp(16.0f), y + chip_h - dp(6.0f)),
                inner - dp(32.0f),
                track_h * track_in,
                rows_alpha * track_in,
                live && on
            );
        }
        y += h + gap;
    }
    list->PopClipRect();
    // Soft edges where the list runs on past its room.
    const float edge = dp(24.0f);
    const ImU32 ground = ui_colors::fade(ui().panel, 0.94f * alpha);
    const ImU32 clear = ui_colors::fade(ui().panel, 0.0f);
    // Lines below.
    if (motion.slide < total - room - 0.5f) {
        list->AddRectFilledMultiColor(
            ImVec2(a.x, list_bottom - edge),
            ImVec2(a.x + width, list_bottom),
            clear,
            clear,
            ground,
            ground
        );
    }
    // Lines above.
    if (motion.slide > 0.5f) {
        list->AddRectFilledMultiColor(
            ImVec2(a.x, list_top),
            ImVec2(a.x + width, list_top + edge),
            ground,
            ground,
            clear,
            clear
        );
    }

    // The tip: what the picked chip does, a new one fading in over the old.
    follow_tip(pick);
    const float tip_t = out_cubic(motion.tip_t);
    // The tip going out, then the one coming in.
    if (motion.tip_from >= 0 && tip_t < 1.0f) {
        list->AddText(
            body,
            body->FontSize,
            ImVec2(a.x + pad + dp(4.0f), tip_y + dp(4.0f) - dp(6.0f) * tip_t),
            ui_colors::fade(ui().soft, alpha * (1.0f - tip_t)),
            kSpecs[motion.tip_from].tip,
            nullptr,
            inner - dp(8.0f)
        );
    }
    list->AddText(
        body,
        body->FontSize,
        ImVec2(a.x + pad + dp(4.0f), tip_y + dp(4.0f) + dp(6.0f) * (1.0f - tip_t)),
        ui_colors::fade(ui().soft, alpha * tip_t),
        kSpecs[pick].tip,
        nullptr,
        inner - dp(8.0f)
    );

    // The actions as icons, one size each: the HUD's switch (lit while the HUD shows), Hide,
    // Leave.
    constexpr std::array<Icon, 3> kActions = {Icon::Hud, Icon::Hide, Icon::Leave};
    const float action_w = shoot_h;
    // Each action.
    for (std::size_t n = 0; n < kActions.size(); ++n) {
        const float x = a.x + pad + (action_w + gap) * static_cast<float>(n);
        bool hovered = false;
        // Only a live panel takes presses.
        if (live) {
            ImGui::SetCursorScreenPos(ImVec2(x, shoot_y));
            // Pressed: it does what its key does.
            if (ImGui::InvisibleButton(
                    std::format("##photo_action{}", n).c_str(), ImVec2(action_w, shoot_h)
                )) {
                press_action(static_cast<int>(n));
            }
            hovered = ImGui::IsItemHovered();
        }
        const float hover =
            lit(ImGui::GetID(std::format("##photo_action_hover{}", n).c_str()), hovered);
        const float on = lit(ImGui::GetID("##photo_action_on"), n == 0 && s.photo.hud);
        list->AddRectFilled(
            ImVec2(x, shoot_y),
            ImVec2(x + action_w, shoot_y + shoot_h),
            ui_colors::fade(
                ui_colors::mix(
                    ui_colors::mix(ui().control_card, ui().control_card_hi, hover),
                    ui_colors::mix(ui().ink, ui().amber, 0.22f),
                    on
                ),
                alpha
            ),
            round
        );
        draw_icon(
            list,
            kActions[n],
            ImVec2(x + action_w * 0.5f, shoot_y + shoot_h * 0.5f),
            dp(22.0f),
            ui_colors::fade(ui_colors::mix(ui().text, ui().gold, on), alpha)
        );
    }

    // Take photo: the main button after them, flat gold with a dark camera; it dips as the
    // shutter fires.
    const float shoot_x = a.x + pad + (action_w + gap) * 3.0f;
    const float shoot_w = a.x + pad + inner - shoot_x;
    const float inset = take_photo_plate(
        list, ImVec2(shoot_x, shoot_y), ImVec2(shoot_w, shoot_h), round, alpha, live
    );
    draw_icon(
        list,
        Icon::Camera,
        ImVec2(shoot_x + shoot_w * 0.5f, shoot_y + shoot_h * 0.5f),
        dp(26.0f) - inset,
        ui_colors::fade(ui().bar_ink, alpha)
    );
    ImGui::End();
}

// With the bar hidden: what brings it back and what takes the photo, at `alpha`.
void draw_hint(float alpha) {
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
        viewport->Pos.y + viewport->Size.y - dp(20.0f) - h + (1.0f - out_cubic(alpha)) * dp(16.0f)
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
    // Photo details is kept in the settings file, for every game and run.
    value(kDetails) = settings::get().photo_metadata ? 1.0f : 0.0f;
    // The menu gives the pause back as it closes (set_menu): the pause it keeps is photo mode's.
    s.photo.paused_before = s.menu_open ? s.keep_paused : s.paused;
    s.keep_paused = true;
    s.paused = true;
    s.held_frames = 0;
    s.photo.on = true;
    s.photo.level = s.level;
    s.photo.pivot = scene::Vec3{position[0], position[1], position[2] + kChest};
    float eye[3]{};
    // The game's camera: its own data where the game gives it, else the eye last drawn.
    bool has_eye =
        openrac_game_camera_position != nullptr && openrac_game_camera_position(eye) != 0;
    // No hook (Going Commando, Up Your Arsenal): the drawn eye.
    if (const auto drawn = DebugCamera::drawn_game_eye(); !has_eye && drawn) {
        eye[0] = (*drawn)[0];
        eye[1] = (*drawn)[1];
        eye[2] = (*drawn)[2];
        has_eye = true;
    }
    // The game's camera far from Ratchet (a cutscene's, a wide shot): free flight with no limit,
    // from that camera, so the scene's own framing is where the photo starts.
    if (has_eye
        && std::hypot(
               eye[0] - s.photo.pivot[0], eye[1] - s.photo.pivot[1], eye[2] - s.photo.pivot[2]
           ) > kFarLimit) {
        value(kMode) = 1.0f;
        value(kLimit) = 2.0f;
    }
    s.photo.hidden = false;
    s.photo.zoom = 1.0f;
    value(kRoll) = 0.0f;
    ++s.photo.serial;
    // The lens starts as the game's; the bar's parts take their places at once.
    motion.zoom = 1.0f;
    motion.roll = 0.0f;
    motion.tab = s.photo.tab;
    motion.tab_t = 1.0f;
    motion.pick_x = -1.0f;
    motion.width = 0.0f;
    motion.tip = -1;
    motion.shoot_armed = false;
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
    stop_exposure();
    s.photo.shot_scale = 1;
    s.photo.shot_frames = 0;
    s.photo.pending_shot.reset();
    s.photo.details.clear();
    // The gallery goes with it.
    if (photo_gallery_open()) {
        photo_gallery_toggle();
    }
    motion.shoot_armed = false;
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
    view.zoom = motion.zoom;
    view.roll = radians(motion.roll);
    view.nearer = std::exchange(s.photo.nearer, 0.0f);
    view.hide_hero = choice(kHideHero) == 1;
    view.depth_blur = motion.depth;
    view.depth_range = value(kFocusSize);
    view.focus = s.photo.focus;
    view.go_to = s.photo.go_to;
    view.go_serial = s.photo.go_serial;
    view.shot_scale = s.photo.shot_scale;
    const int pose = std::min(static_cast<int>(std::lround(value(kPose))), hero_pose_count());
    // A pose of his own (1 on), or the game's (0).
    if (pose > 0) {
        view.pose = PoseChoice{pose - 1, value(kPoseFrame)};
    }
    view.shot = std::exchange(s.photo.pending_shot, std::nullopt);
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
        // A photo being taken: Esc or the east button stops a long exposure; nothing else
        // changes the picture until it is done.
        if (s.photo.exposing || s.photo.shoot || s.photo.pending_shot || s.photo.shot_scale > 1) {
            // Stop the long exposure; a large photo is only a few frames.
            if (s.photo.exposing && (key == SDLK_ESCAPE || b == SDL_GAMEPAD_BUTTON_EAST)) {
                stop_exposure();
            }
            return true;
        }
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
        // The next tick: N or the right stick's press.
        if (key == SDLK_N || b == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
            act(kNextTick);
            return true;
        }
        // Views: 1 to 4 glide back to one, with Shift keep the camera as one.
        if (key >= SDLK_1 && key <= SDLK_4) {
            const int slot = static_cast<int>(key - SDLK_1);
            // Shift keeps; alone it goes.
            if (shift) {
                keep_view(slot);
            } else {
                go_view(slot);
            }
            return true;
        }
        // Time, still or slow: T.
        if (key == SDLK_T) {
            step_setting(kTime, 1);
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

// The Size picked, made smaller until the frame fits kShotPixels (at least the window's).
int shot_scale(const Shown& shown) {
    const double pixels =
        static_cast<double>(shown.box_width) * static_cast<double>(shown.box_height);
    int n = choice(kSize) + 1;
    // Too many pixels: one size down.
    while (n > 1 && pixels * n * n > kShotPixels) {
        --n;
    }
    return n;
}

// Whether a setting goes into a photo's details: what drew the photo, not how the bar was used
// (the grid is not in the photo, the speed only moves the camera, the slots only fill the rest).
bool in_details(int setting) {
    return kSpecs[setting].kind != Kind::Action && setting != kGrid && setting != kSpeed
           && setting != kView && setting != kMyLook && setting != kDetails;
}

// The "OpenRAC photo" text of a photo taken now: one `key = value` line each, the camera in the
// form of photo_mode.ini's view lines.
std::string details_text(const Shown& shown) {
    std::string out = std::format(
        "# How this photo was made in OpenRAC's photo mode (docs/port/PHOTO_MODE.md).\n"
        "openrac = {} ({})\n"
        "game = {}\n"
        "level = {}{}\n"
        "tick = {}\n"
        "picture = {}x{}\n"
        "drawn_at = {}x\n",
        build_info::version(),
        build_info::commit(),
        s.game,
        s.level,
        openrac_game_has_level(s.level) ? std::format(" ({})", openrac_game_level_name(s.level))
                                        : std::string(),
        s.tick,
        shown.box_width,
        shown.box_height,
        s.photo.shot_scale
    );
    const PhotoPose pose = DebugCamera::drawn_photo_pose();
    // The camera as last drawn for this start (always so by the photo's frame).
    if (pose.serial == s.photo.serial) {
        out += std::format(
            "# camera = x y z yaw pitch orbit_distance orbit_height orbit zoom roll\n"
            "camera = {} {} {} {} {} {} {} {} {} {}\n",
            pose.position[0],
            pose.position[1],
            pose.position[2],
            pose.yaw,
            pose.pitch,
            pose.orbit_distance,
            pose.orbit_height,
            pose.orbit ? 1 : 0,
            s.photo.zoom,
            value(kRoll)
        );
    }
    out += std::format("focus = {} {}\n", s.photo.focus[0], s.photo.focus[1]);
    float hero_at[3]{};
    float hero_turn[3]{};
    std::int32_t hero_state = 0;
    // Ratchet where the game has him: his place, his rotation (game axes, z the yaw) and his
    // state, which picks the animation the game shows; "pose" below is photo mode's own.
    if (openrac_game_hero != nullptr && openrac_game_hero(hero_at, hero_turn, &hero_state) != 0) {
        out += std::format(
            "# hero = x y z rotation_x rotation_y rotation_z\n"
            "hero = {} {} {} {} {} {}\n"
            "hero_state = {}\n",
            hero_at[0],
            hero_at[1],
            hero_at[2],
            hero_turn[0],
            hero_turn[1],
            hero_turn[2],
            hero_state
        );
    }

    // Each setting by its name in photo_mode.ini: a choice by its name, a slider by its number.
    for (int i = 0; i < kSettingCount; ++i) {
        // Only what drew the photo.
        if (!in_details(i)) {
            continue;
        }
        const Spec& spec = kSpecs[i];
        // A choice's name, held to its list as chip_value holds it.
        if (spec.kind == Kind::Choice) {
            const int at = std::clamp(choice(i), 0, spec.count - 1);
            out += std::format("{} = {}\n", file_name(i), spec.names[static_cast<std::size_t>(at)]);
        } else {
            out += std::format("{} = {}\n", file_name(i), slider_value(i));
        }
    }
    return out;
}

// Once a frame while photo mode is on: Z and C roll the picture; the bar, the grid and the hint
// are drawn, except in the frame the photo is taken in.
void photo_mode_frame(const Shown& shown) {
    // The level changed under it (a level select): the pivot is gone, so photo mode ends.
    if (s.photo.on && s.level != s.photo.level) {
        leave_photo_mode();
    }
    const bool on = s.photo.on && !s.menu_open;
    // Photo details changed on the bar: kept in the settings file.
    if (const bool details = choice(kDetails) == 1;
        s.photo.on && details != settings::get().photo_metadata) {
        settings::get().photo_metadata = details;
        settings::save();
    }
    // The menu over a long exposure stops it: its frames would be in the photo.
    if (s.photo.exposing && s.menu_open) {
        stop_exposure();
    }
    // A large photo that never came back (the frame was not drawn: a minimized window, the
    // menu): the world goes back to the window's size and the player is told.
    if (s.photo.shot_scale > 1 && !motion.shoot_armed && !s.photo.shoot
        && ++s.photo.shot_frames > kShotWaitFrames) {
        s.photo.shot_scale = 1;
        s.photo.shot_frames = 0;
        s.photo.pending_shot.reset();
        s.photo.details.clear();
        notify(
            {.title = "The large photo could not be taken", .tone = Tone::Error, .seconds = 6.0}
        );
    }
    ease(motion.zoom, s.photo.zoom, kLensRate);
    ease(motion.roll, value(kRoll), kLensRate);
    const float depth = on && choice(kBlur) == kDepthBlur ? value(kBlurStrength) : 0.0f;
    // The photo is taken the frame after: the world's blur is as set by then.
    if (motion.shoot_armed) {
        motion.depth = depth;
    } else {
        ease(motion.depth, depth, kLookRate);
    }
    // On and in view: the picture's box for a click's focus, and Z and C roll it.
    if (on) {
        const auto [bx, by, bw, bh] = picture_box(shown);
        s.photo.box_at = ImVec2(bx, by);
        s.photo.box_size = ImVec2(bw, bh);
        const bool* keys = SDL_GetKeyboardState(nullptr);
        const bool typing = ImGui::GetIO().WantTextInput;
        // Z and C held turn the picture.
        if (!typing && (keys[SDL_SCANCODE_Z] || keys[SDL_SCANCODE_C])) {
            set_slider(
                kRoll,
                value(kRoll) + (keys[SDL_SCANCODE_C] ? 1.0f : -1.0f) * kRollRate * frame_seconds()
            );
        }
    }
    // The photo: first a frame for the lens to land where it is going (zoom and roll put there
    // at once), then the photo's own frame with nothing of the port's over it; draw() writes the
    // window, cut to the picture and its crop. The shutter flashes after it.
    if (on && s.photo.shoot) {
        // The first frame: the lens lands.
        if (!motion.shoot_armed) {
            motion.zoom = s.photo.zoom;
            motion.roll = value(kRoll);
            motion.shoot_armed = true;
            s.photo.shot_scale = shot_scale(shown);
            return;
        }
        motion.shoot_armed = false;
        s.photo.shoot = false;
        motion.flash = 1.0f;
        s.photo.details = photo_details(shown);
        const float aspect =
            static_cast<float>(shown.box_width) / static_cast<float>(std::max(shown.box_height, 1));
        const std::array<float, 4> bars = crop_bars(aspect);
        const float w = static_cast<float>(shown.box_width);
        const float h = static_cast<float>(shown.box_height);
        const int left = shown.box_x + static_cast<int>(std::lround(w * bars[0]));
        const int top = shown.window_height - shown.box_y - shown.box_height
                        + static_cast<int>(std::lround(h * bars[3]));
        const std::array<int, 4> crop{
            left,
            top,
            static_cast<int>(std::lround(w * (1.0f - bars[0] - bars[1]))),
            static_cast<int>(std::lround(h * (1.0f - bars[2] - bars[3]))),
        };
        // A long exposure: the game runs on, each frame gathered (draw()), the photo at its end.
        if (choice(kLongExposure) > 0) {
            constexpr std::array<int, 4> kTicks = {0, 10, 30, 60};
            s.photo.exposing = true;
            s.photo.exposure_ticks = kTicks[static_cast<std::size_t>(choice(kLongExposure))];
            s.photo.exposure_frames = 0;
            s.photo.exposure_sum.clear();
            s.photo.exposure_crop = crop;
            s.photo.exposure_window = {shown.window_width, shown.window_height};
            s.photo.shot_scale = 1;
            motion.flash = 0.0f;
            return;
        }
        // Larger than the window: the render worker takes it from the next frame, drawn as large
        // (photo_capture.h); draw() writes it once it comes.
        if (s.photo.shot_scale > 1) {
            s.photo.pending_shot = PhotoShot{look_now(aspect), bars, ++s.photo.shot_serial};
            return;
        }
        s.shot_tick = s.tick;
        s.shot_crop = crop;
        return;
    }
    // A long exposure under way: nothing of the port's over the picture.
    if (s.photo.exposing) {
        return;
    }
    // Everything eases toward what it should be now: the bar in or out, the hint for a few
    // seconds after the bar hides, the grid, the flash.
    const bool hint_wanted =
        on && s.photo.hidden && ImGui::GetTime() - s.photo.hidden_at < kHintSeconds;
    ease(motion.appear, on && !s.photo.hidden && !photo_gallery_open() ? 1.0f : 0.0f, kAppearRate);
    ease(motion.hint, hint_wanted ? 1.0f : 0.0f, kAppearRate);
    ease(motion.grid, on && choice(kGrid) == 1 ? 1.0f : 0.0f, kUiRate);
    ease(motion.flash, 0.0f, kFlashRate);
    // The flash after a photo, fading.
    if (motion.flash > 0.0f) {
        draw_flash(shown);
    }
    // The grid fades as it is turned on or off.
    if (motion.grid > 0.0f) {
        draw_grid(shown, smooth(motion.grid));
    }
    // The hint comes up and goes.
    if (motion.hint > 0.0f) {
        draw_hint(smooth(motion.hint));
    }
    // The bar, while it shows at all; only one that is in place takes presses.
    if (motion.appear > 0.002f) {
        const bool live = on && !s.photo.hidden;
        // A touch screen's panel on the right, else the bar at the foot.
        if (drawer_possible()) {
            draw_panel(smooth(motion.appear), live);
        } else {
            draw_bar(smooth(motion.appear), live);
        }
    }
}

void stop_exposure() {
    s.photo.exposing = false;
    s.photo.exposure_ticks = 0;
    s.photo.exposure_frames = 0;
    s.photo.exposure_sum = {};
}

bool photo_exposure_tick() {
    // Not exposing, or its ticks are all run.
    if (!s.photo.exposing || s.photo.exposure_ticks <= 0) {
        return false;
    }
    --s.photo.exposure_ticks;
    return true;
}

std::optional<double> photo_slow_seconds() {
    // Still, off or under the menu: the game stays held.
    if (!s.photo.on || s.menu_open || choice(kTime) == 0) {
        return std::nullopt;
    }
    constexpr double kTick = 1.0 / 60.0;
    return kTick * static_cast<double>(4 << (choice(kTime) - 1));
}

std::vector<png_text::Entry> photo_details(const Shown& shown) {
    // The player turned it off (Scene, Photo details).
    if (!settings::get().photo_metadata) {
        return {};
    }
    const std::string level = openrac_game_has_level(s.level)
                                  ? std::string(openrac_game_level_name(s.level))
                                  : std::format("level {}", s.level);
    return {
        {"Software", std::format("OpenRAC {}", build_info::version())},
        {"Description", std::format("{}, {}, tick {}", s.game, level, s.tick)},
        {"OpenRAC photo", details_text(shown)},
        {"OpenRAC settings",
         "# The settings that change the picture, as settings.ini writes them.\n"
             + settings::picture_lines()},
    };
}

bool photo_mode_busy() {
    return s.photo.on || photo_gallery_busy() || motion.appear > 0.0f || motion.hint > 0.0f
           || motion.flash > 0.0f || !renderer::ui::photo_look::neutral(motion.look);
}

void photo_mode_look(const Shown& shown) {
    // No picture to draw on.
    if (shown.box_width <= 0 || shown.box_height <= 0) {
        return;
    }
    // The look the settings ask for; none once photo mode is off or under the menu, so the look
    // fades out as it faded in.
    const renderer::ui::photo_look::Look target =
        s.photo.on && !s.menu_open
            ? look_now(static_cast<float>(shown.box_width) / static_cast<float>(shown.box_height))
            : renderer::ui::photo_look::Look{};
    // The photo is the look as set, not part way to it.
    if (s.photo.shoot) {
        motion.look = target;
    } else {
        motion.look = renderer::ui::photo_look::mix(motion.look, target, ease_share(kLookRate));
    }
    // Near enough: it lands.
    if (renderer::ui::photo_look::distance(motion.look, target) < 1e-3f) {
        motion.look = target;
    }
    // Nothing to change.
    if (renderer::ui::photo_look::neutral(motion.look)) {
        return;
    }
    run_graphics([&] {
        renderer::ui::photo_look::apply(
            shown.window_width,
            shown.window_height,
            shown.box_x,
            shown.box_y,
            shown.box_width,
            shown.box_height,
            motion.look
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
