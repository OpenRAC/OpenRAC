// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode: the game held still and the freecam given to the player to frame a picture, with a
// small bar of settings at the foot of the screen in five tabs (docs/port/PHOTO_MODE.md). Nothing
// here writes the game's memory: the game stays held (s.paused) for as long as photo mode is on,
// and the camera, its lens, the look (polaris/features/ui/photo_look.h) and the hidden HUD and hero change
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
#include "game/common/frontend/held_repeat.h"
#include "game/common/frontend/photo_output.h"
#include "game/common/frontend/photo_pose.h"
#include "game/common/frontend/tick_picture.h"
#include "openrac/game_host.h"
#include "platform/input.h"
#include "polaris/features/ui/photo_look.h"
#include "polaris/features/ui/photo_projection.h"
#include "polaris/gpu/device.h"
#include "program/file_places.h"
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

constexpr float kChest = 1.0f;  // game units above the hero's feet the orbit turns round
constexpr std::uint32_t kCreatureFlag = 0x8u;  // openrac_game_moby_state: OPENRAC_MOBY_CREATURE
constexpr float kNearLimit = 6.0f;             // game units: Limit "Near"
constexpr float kMostPoses = 255.0f;           // Pose's slider end: no class has more sequences
constexpr int kDepthBlur = 3;                  // Focus blur "Depth": the world blurred by distance
constexpr int kShotWaitFrames = 90;  // frames a large photo may take before it is given up
// The most pixels a large photo's frame may have: its targets and copies take about 30 bytes a
// pixel, so a phone gets less.
#if defined(__ANDROID__)
constexpr double kShotPixels = 16.0e6;
#else
constexpr double kShotPixels = 40.0e6;
#endif
constexpr float kFarLimit = 20.0f;  // game units: Limit "Far"
constexpr float kSlowest = 1.0f;    // game units a second: Speed's ends and its start
constexpr float kFastest = 200.0f;
constexpr float kStartSpeed = 10.0f;
constexpr float kMinFov = 10.0f;      // degrees across, the narrowest lens
constexpr float kMaxFov = 140.0f;     // degrees across, the widest lens
constexpr float kFovStep = 2.0f;      // degrees for a wheel notch or an up or down press
constexpr float kRollRate = 30.0f;    // degrees a second while Z or C is held
constexpr float kPinchUnits = 0.02f;  // game units the eye moves for a pixel of pinch or drag
// The touch screen's Speed button: what each tap picks, times the Speed row.
constexpr std::array<float, 3> kTouchSpeeds = {1.0f, 4.0f, 0.25f};
constexpr std::array<const char*, 3> kTouchSpeedNames = {"1x", "4x", "1/4x"};
constexpr float kTouchLook = 1.5f;    // look pixels for a pixel a finger drags
constexpr double kHintSeconds = 3.0;  // the hint with the bar hidden, before it fades
constexpr float kTapSlop = 6.0f;      // pixels a click may move and still be a tap (focus)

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
    // Camera, the freecam's own
    kFaceRatchet,
    kFaceDistance,
    kFaceHeight,
    kLeaveBy,
    kGlideTime,
    kCulling,
    // Scene, after Ratchet
    kEnemies,
    // Scene, the photo's file
    kFormat,
    // Scene, after Enemies
    kShip,
    // Camera, after Roll
    kFineTurn,
    kFineSpeed,
    // Lens, first
    kProjection,
    kSettingCount
};

static_assert(kSettingCount <= static_cast<int>(kPhotoSettings), "overlay.h: kPhotoSettings");

// What a setting is: a choice among names, a slider, a press that does something, or a row of
// numbered slots (saved views and looks).
enum class Kind : std::uint8_t {
    Choice,
    Slider,
    Action,
    Slots
};

// A setting as the bar shows it.
struct Spec {
    int tab;                              // its tab, by kTabs's order
    const char* name;                     // on its chip
    const char* tip;                      // the line above the bar while it is picked
    Kind kind;                            // a choice, a slider, an action or a row of slots
    float low = 0.0f;                     // a slider's ends and step; a choice's names
    float high = 1.0f;                    // a slider's top end
    float step = 0.1f;                    // a slider's step for a key or a wheel notch
    float start = 0.0f;                   // its value at the start and after a reset
    std::array<const char*, 16> names{};  // a choice's names, `count` of them
    int count = 0;                        // a choice's names
    const char* unit = "";  // after a slider's value: "°", " stops"; empty: a percentage
};

// The names of Look's Filter choice: None, then each filter.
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

// The names of Colour pop's choice: the one hue it keeps, or Off.
constexpr std::array<const char*, 16> kHueNames =
    {"Off", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "Pink"};

// A setting's place and words, the first columns of each row of kSpecs.
struct Label {
    int tab;           // Its tab, by kTabs's order.
    const char* name;  // On its chip.
    const char* tip;   // The line above the bar while it is picked.
};

// A slider's ends and its step for a key or a wheel notch.
struct Range {
    float low;   // The bottom end.
    float high;  // The top end.
    float step;  // The step for a key or a wheel notch.
};

// A choice among `count` names; `start` is the one picked at the start.
constexpr Spec choice(
    Label label, std::array<const char*, 16> names, int count, float start = 0.0f
) {
    return {label.tab, label.name, label.tip, Kind::Choice, 0, 0, 0, start, names, count};
}

// A slider from `range.low` to `range.high` by `range.step`; `unit` follows its value, a
// percentage when empty.
constexpr Spec slider(Label label, Range range, float start, const char* unit = "") {
    return {
        label.tab,
        label.name,
        label.tip,
        Kind::Slider,
        range.low,
        range.high,
        range.step,
        start,
        {},
        0,
        unit
    };
}

// A press that does something.
constexpr Spec action(int tab, const char* name, const char* tip) {
    return {tab, name, tip, Kind::Action};
}

// A row of `count` numbered slots.
constexpr Spec slots(int tab, const char* name, const char* tip, int count) {
    return {tab, name, tip, Kind::Slots, 0, 0, 0, 0, {}, count};
}

// A choice's names from a table of photo_output.h's, in its order.
template <typename Table>
constexpr std::array<const char*, 16> names_of(const Table& table) {
    std::array<const char*, 16> names{};

    // Each entry's name.
    for (std::size_t i = 0; i < table.size(); ++i) {
        names[i] = table[i].name;
    }

    return names;
}

// The settings, in Setting's order.
const std::array<Spec, kSettingCount> kSpecs = {{
    choice(
        {0, "Mode", "Orbit turns round Ratchet; Free fly goes anywhere near him"},
        {"Orbit", "Free fly"},
        2
    ),
    slider({0, "Field of view", "How wide the lens sees"}, {kMinFov, kMaxFov, kFovStep}, 0, "°"),
    slider({0, "Roll", "Tilts the picture"}, {-45, 45, 1}, 0, "°"),
    slider(
        {0, "Speed", "How fast the camera flies, in game units a second"},
        {kSlowest, kFastest, 1},
        kStartSpeed,
        " units/s"
    ),
    choice(
        {0, "Limit", "How far the camera may go from where Ratchet stood"},
        {"6 units", "20 units", "Off"},
        3,
        1
    ),
    choice({0, "Walls", "Keeps the camera out of the level's walls"}, {"Off", "On"}, 2, 1),
    choice(
        {0, "Grid", "Lines that split the picture in thirds. They are not in the photo"},
        {"Off", "Thirds"},
        2,
        1
    ),
    action(0, "Reset camera", "Puts the camera back where the game's was"),
    choice(
        {1, "Focus blur", "Blurs what is out of focus; Depth blurs by distance, as a real lens"},
        {"Off", "Tilt-shift", "Round", "Depth"},
        4
    ),
    slider({1, "Blur", "How strong the blur is"}, {0, 1, 0.05f}, 0.5f),
    slider({1, "Focus size", "How large the sharp part is"}, {0.05f, 0.5f, 0.025f}, 0.15f),
    slider(
        {1, "Aberration", "Splits the colours at the edges, as a cheap lens does"}, {0, 1, 0.05f}, 0
    ),
    choice({2, "Filter", "A ready look for the whole picture"}, kFilterNames, 15),
    slider({2, "Filter strength", "How much of the filter is used"}, {0, 1, 0.05f}, 1),
    slider(
        {2, "Exposure", "Makes the whole picture brighter or darker"}, {-2, 2, 0.1f}, 0, " stops"
    ),
    slider({2, "Contrast", "The gap between bright and dark"}, {-1, 1, 0.05f}, 0),
    slider({2, "Highlights", "The bright tones only"}, {-1, 1, 0.05f}, 0),
    slider({2, "Shadows", "The dark tones only"}, {-1, 1, 0.05f}, 0),
    slider({2, "Saturation", "How strong the colours are"}, {-1, 1, 0.05f}, 0),
    slider({2, "Temperature", "Warmer (orange) or cooler (blue)"}, {-1, 1, 0.05f}, 0),
    slider({2, "Tint", "Green or magenta"}, {-1, 1, 0.05f}, 0),
    slider({2, "Vignette", "Darker corners"}, {0, 1, 0.05f}, 0),
    slider({2, "Grain", "Film grain"}, {0, 1, 0.05f}, 0),
    slider({2, "Sharpen", "Crisper edges"}, {0, 1, 0.05f}, 0),
    choice({2, "Colour pop", "Keeps one colour and makes the rest grey"}, kHueNames, 9),
    slider({3, "Shade", "Lifts or deepens the shaded parts"}, {-1, 1, 0.05f}, 0),
    slider({3, "Light", "How strong the light is on the lit parts"}, {-1, 1, 0.05f}, 0),
    choice(
        {3, "Light colour", "The colour of the light"},
        {"Game", "Warm", "Cool", "Dusk", "Night", "Neon"},
        6
    ),
    slider({3, "Direction", "Where the soft light comes from"}, {0, 360, 15}, 45, "°"),
    slider({3, "Soft light", "A soft light from one side of the picture"}, {0, 1, 0.05f}, 0),
    slider({3, "Glow", "Bright parts glow"}, {0, 1, 0.05f}, 0),
    choice(
        {4, "Ratchet", "Hides Ratchet, what he holds and his effects from the picture"},
        {"Shown", "Hidden"},
        2
    ),
    choice(
        {4, "Shape", "The photo's shape. Picture keeps the window's; the saved file is cut to it"},
        names_of(photo_output::kShapes),
        static_cast<int>(photo_output::kShapes.size())
    ),
    choice(
        {4,
         "Time",
         "Live lets the game run (for filming); Still holds the moment; Slow runs it slowly"},
        {"Live", "Still", "Slow 1/4", "Slow 1/8", "Slow 1/16"},
        5,
        1
    ),
    action(4, "Next tick", "Runs the game one tick on, gliding there"),
    action(2, "Reset look", "Puts the lens, look and light back as the game draws them"),
    slots(0, "Views", "A full box glides back to its view, an empty one saves this one there", 4),
    action(0, "Save view", "Saves the camera in the picked box"),
    slots(2, "My looks", "A full box puts its look back, an empty one saves this look there", 3),
    action(2, "Save look", "Saves the look and light in the picked box, for every game"),
    choice(
        {4,
         "Resolution",
         "The photo's size: its short side, as screens name it. Window keeps the window's pixels"},
        names_of(photo_output::kSizes),
        static_cast<int>(photo_output::kSizes.size())
    ),
    choice(
        {4,
         "Long exposure",
         "The photo gathers the game running on for a moment: trails of light and movement"},
        {"Off", "Short", "Long", "Longer"},
        4
    ),
    slider(
        {4, "Pose", "Ratchet in one of his own animations from the disc; Game keeps his pose"},
        {0, kMostPoses, 1},
        0,
        " "
    ),
    slider({4, "Pose frame", "How far through the pose's animation"}, {0, 1, 0.02f}, 0),
    choice(
        {4,
         "Photo details",
         "Writes how the photo was made into its file: place, camera and every setting"},
        {"Off", "On"},
        2,
        1
    ),
    action(0, "Face Ratchet", "Glides the camera in front of Ratchet, looking at him"),
    slider({0, "Face distance", "How far in front of Ratchet"}, {1, 10, 0.5f}, 2.5f, " units"),
    slider({0, "Face height", "How high above his feet"}, {0, 3, 0.25f}, 1, " units"),
    choice(
        {0, "Leave by", "How the view goes back to the game's camera when you leave"},
        {"Glide", "Jump"},
        2
    ),
    slider({0, "Glide time", "How long the glide back takes"}, {0.5f, 5, 0.5f}, 3, " s"),
    choice(
        {0, "Culling", "Developer: shows what the game's camera or a shadow cascade would draw"},
        {"Off", "Main camera", "Shadow 1", "Shadow 2", "Shadow 3", "Shadow 4"},
        6
    ),
    choice(
        {4, "Enemies", "Hides enemies and other creatures (people too) from the picture"},
        {"Shown", "Hidden"},
        2
    ),
    choice(
        {4,
         "File type",
         "PNG keeps every pixel. JPG is about a quarter of the size. BMP and TGA keep the details "
         "in a text file beside the photo"},
        names_of(photo_output::kFormats),
        static_cast<int>(photo_output::kFormats.size())
    ),
    choice(
        {4, "Ship", "Hides the ship with its flames and shadow from the picture"},
        {"Shown", "Hidden"},
        2
    ),
    choice(
        {0, "Fine turn", "Slows turning, zoom and roll, to set the view exactly"}, {"Off", "On"}, 2
    ),
    slider(
        {0, "Fine speed", "How fast Fine turn is, of the usual speed"}, {0.05f, 0.5f, 0.05f}, 0.15f
    ),
    choice(
        {1, "Projection", "Panorama keeps things near the sides from stretching"},
        {"Flat", "Panorama"},
        2
    ),
}};

// Returns `radians` in degrees.
float degrees(float radians) {
    return radians * 180.0f / std::numbers::pi_v<float>;
}

// Returns `degrees` in radians.
float radians(float degrees) {
    return degrees * std::numbers::pi_v<float> / 180.0f;
}

// Returns setting `setting`'s value in s.photo.values, to read or change.
float& value(int setting) {
    return s.photo.values[static_cast<std::size_t>(setting)];
}

// Returns the name picked of choice setting `setting`, by its number.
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

// The tangent of half the picture's field across before the zoom: as last drawn (a wide window
// sees more than the game's 4:3), or the game's own before the first frame.
float unzoomed_tangent() {
    const float drawn = DebugCamera::drawn_photo_pose().lens_tangent;

    return drawn > 0.0f ? drawn : s.state.tan_half_fov_x;
}

// The field across in degrees that projection `projection` (kProjection's choice) shows now.
float projection_fov(int projection) {
    const float tangent = unzoomed_tangent() / s.photo.zoom;

    return degrees(
        2.0f
        * (projection == 0 ? std::atan(tangent)
                           : renderer::ui::photo_projection::half_field(tangent))
    );
}

// The lens's field across in degrees.
float lens_fov() {
    return projection_fov(choice(kProjection));
}

// Sets the zoom so the picture shows `fov` degrees across.
void set_fov(float fov) {
    const float half = radians(std::clamp(fov, kMinFov, kMaxFov)) * 0.5f;

    // A panorama is bent from a wider flat picture.
    s.photo.zoom =
        unzoomed_tangent()
        / (choice(kProjection) == 0 ? std::tan(half)
                                    : renderer::ui::photo_projection::flat_tangent(half));
}

// A slider's value now (the field of view is the lens's).
float slider_value(int setting) {
    return setting == kFov ? lens_fov() : value(setting);
}

// Returns a slider's top end: Pose's is the hero's last pose, the rest have their own.
float slider_high(int setting) {
    return setting == kPose ? static_cast<float>(std::max(1, hero_pose_count()))
                            : kSpecs[setting].high;
}

// Sets a slider, held to its ends.
void set_slider(int setting, float v) {
    const Spec& spec = kSpecs[setting];

    v = std::clamp(v, spec.low, slider_high(setting));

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

// The settings a kept look holds: the Look and Light tabs' values, not their slots or actions.
bool in_look(int setting) {
    const Kind kind = kSpecs[setting].kind;

    return (kSpecs[setting].tab == 2 || kSpecs[setting].tab == 3) && kind != Kind::Action
           && kind != Kind::Slots;
}

// Reads the rest of a kept file's "view" line from `words`: its level, its slot and its camera,
// kept only when whole, real and in range.
void read_view_line(std::istringstream& words) {
    int level = -1;
    int slot = -1;
    SavedPhotoView v;
    int orbit = 1;

    words >> level >> slot >> v.pose.position[0] >> v.pose.position[1] >> v.pose.position[2]
        >> v.pose.yaw >> v.pose.pitch >> v.pose.orbit_distance >> v.pose.orbit_height >> orbit
        >> v.zoom >> v.roll;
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
    const bool finite =
        std::all_of(numbers.begin(), numbers.end(), [](float n) { return std::isfinite(n); });

    // Whole, real numbers and in range only.
    if (words && finite && v.zoom > 0.0f && slot >= 0 && slot < 4) {
        s.photo.views[level][static_cast<std::size_t>(slot)] = v;
    }
}

// Reads the rest of a kept file's "look" line from `words`: its slot, the setting's name and its
// value. A slot's first line starts it from the defaults.
void read_look_line(std::istringstream& words) {
    int slot = -1;
    std::string name;
    float v = 0.0f;

    words >> slot >> name >> v;

    // A real number for a slot there is.
    if (!words || !std::isfinite(v) || slot < 0 || slot >= 3) {
        return;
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
            read_view_line(words);
        } else if (kind == "look") {
            // A look's setting: its slot, the setting's name and its value.
            read_look_line(words);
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

            // NOLINTNEXTLINE(bugprone-unchecked-optional-access): the guard above skips an empty slot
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
                    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): the guard above skips an empty slot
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

    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): the guard above returns for an empty slot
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

// Glides the camera in front of Ratchet, looking at him, from the Face settings; the camera
// flies freely after it. False with no hero.
bool face_ratchet() {
    scene::Vec3 eye{};
    scene::Vec3 forward{};

    // No hero to face (a loading screen): the camera stays.
    if (!hero_face(value(kFaceDistance), value(kFaceHeight), eye, forward)) {
        return false;
    }

    PhotoPose pose;

    pose.position = eye;
    pose.yaw = std::atan2(forward[1], forward[0]);
    pose.pitch = std::atan2(forward[2], std::hypot(forward[0], forward[1]));
    pose.orbit_distance = value(kFaceDistance);
    pose.orbit = false;
    s.photo.go_to = pose;
    ++s.photo.go_serial;
    value(kMode) = 1.0f;

    return true;
}

// Does what an action setting does.
void act(int setting) {
    // Each action its own way; Reset look is the last.
    switch (setting) {
        case kReset:
            // The camera back at the game's and aimed at Ratchet again.
            s.camera_reset = true;
            s.photo.zoom = 1.0f;
            value(kRoll) = 0.0f;
            ++s.photo.serial;
            return;
        case kNextTick:
            // One tick of the game, shown as a glide.
            s.step = true;
            return;
        case kKeepView:
            keep_view(choice(kView));
            return;
        case kKeepLook:
            keep_look(choice(kMyLook));
            return;
        case kFaceRatchet:
            face_ratchet();
            return;
        default:
            reset_settings(1, 3);
            return;
    }
}

// Whether slot `slot` of a slots setting holds something: a view of this level, or a look.
bool slot_full(int setting, int slot) {
    // Views are kept by level; looks are for every game.
    if (setting == kView) {
        const auto views = s.photo.views.find(s.level);

        return views != s.photo.views.end() && views->second[static_cast<std::size_t>(slot)];
    }

    return s.photo.looks[static_cast<std::size_t>(slot)].has_value();
}

// Picks slot `slot`: a full one is put back (the view glides there, the look eases in), an empty
// one, or any with `save`, keeps what is there now.
void use_slot(int setting, int slot, bool save) {
    read_kept();
    value(setting) = static_cast<float>(slot);
    const bool keep = save || !slot_full(setting, slot);

    // A view, or a look.
    if (setting == kView) {
        keep ? keep_view(slot) : go_view(slot);
    } else {
        keep ? keep_look(slot) : use_look(slot);
    }
}

// Moves slider `setting` by `by` steps and lands on a whole one; the field of view keeps the
// fraction its lens has.
void step_slider(int setting, int by) {
    const Spec& spec = kSpecs[setting];
    const float steps = (slider_value(setting) - spec.low) / spec.step + static_cast<float>(by);

    set_slider(setting, spec.low + (setting == kFov ? steps : std::round(steps)) * spec.step);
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
        case Kind::Slots: {
            // The next box is picked; a full one is put back at once.
            const int slot = (choice(setting) + spec.count + by) % spec.count;
            value(setting) = static_cast<float>(slot);

            // Only a full box has something to put back.
            if (slot_full(setting, slot)) {
                use_slot(setting, slot, false);
            }

            break;
        }
        case Kind::Slider:
            step_slider(setting, by);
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
        case Kind::Slots:
            return "";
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
            // Save view and Save look name the box they save into.
            if (setting == kKeepView || setting == kKeepLook) {
                const int box = choice(setting == kKeepView ? kView : kMyLook) + 1;

                return std::format("to {}", box);
            }

            return "";
    }

    return "";
}

// The rows of every tab, in the panel's order: what is used most first, resets last.
constexpr std::array<int, kSettingCount> kOrder = {
    // Camera
    kMode,
    kSpeed,
    kFov,
    kRoll,
    kFineTurn,
    kFineSpeed,
    kView,
    kKeepView,
    kFaceRatchet,
    kFaceDistance,
    kFaceHeight,
    kLimit,
    kWalls,
    kGrid,
    kLeaveBy,
    kGlideTime,
    kCulling,
    kReset,
    // Lens
    kProjection,
    kBlur,
    kBlurStrength,
    kFocusSize,
    kAberration,
    // Look
    kMyLook,
    kKeepLook,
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
    kResetLook,
    // Light
    kShade,
    kLight,
    kLightColour,
    kLightDirection,
    kWash,
    kGlow,
    // Scene
    kTime,
    kNextTick,
    kHideHero,
    kEnemies,
    kShip,
    kPose,
    kPoseFrame,
    kSize,
    kCrop,
    kFormat,
    kLongExposure,
    kDetails,
};

// Each setting has one row, so none is lost from the panel.
constexpr bool each_once() {
    std::array<int, kSettingCount> seen{};

    // Each row counts its setting.
    for (const int setting : kOrder) {
        ++seen[static_cast<std::size_t>(setting)];
    }

    return std::all_of(seen.begin(), seen.end(), [](int n) { return n == 1; });
}

static_assert(each_once(), "photo_mode.cpp: kOrder holds each setting once");

// Whether the game says which mobys are creatures (openrac_game_moby_state's flags): Ratchet &
// Clank and Going Commando do.
bool knows_creatures() {
    return openrac_game_play_host != nullptr && openrac_game_play_host->mobys != nullptr
           && openrac_game_play_host->moby_at != nullptr
           && (s.game.starts_with("rac1") || s.game.starts_with("rac2"));
}

// Whether the game says which mobys are ships (openrac_front_end's ship_classes).
bool knows_ships() {
    return openrac_game_play_host != nullptr && openrac_game_play_host->mobys != nullptr
           && openrac_game_play_host->moby_at != nullptr && openrac_game_front_end != nullptr
           && openrac_game_front_end->ship_classes[0][1] > 0;
}

// Whether setting `setting` has a row now: some only mean something at times.
bool shown(int setting) {
    // Each that can be away, and why.
    switch (setting) {
        case kPose:
        case kPoseFrame:
            return hero_pose_count() > 0;  // the hero has poses to show
        case kGlideTime:
            return choice(kLeaveBy) == 0;  // only a glide takes time
        case kCulling:
            return s.developer;
        case kNextTick:
            return choice(kTime) != 0;  // a live game needs no step
        case kEnemies:
            return knows_creatures();
        case kShip:
            return knows_ships();
        default:
            return true;
    }
}

// The rows of tab `tab`, in their order.
std::vector<int> tab_settings(int tab) {
    std::vector<int> out;

    // Each row, kept when it is on that tab and shown now.
    for (const int setting : kOrder) {
        // Only that tab's.
        if (kSpecs[setting].tab == tab && shown(setting)) {
            out.push_back(setting);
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

// Opens the next or the last tab, round the ends.
void move_tab(int by) {
    s.photo.tab =
        (s.photo.tab + static_cast<int>(kTabs.size()) + by) % static_cast<int>(kTabs.size());
}

// Sets the Warm film filter's fields in `g`: soft colour negative film; pastel skin, olive greens,
// warm light.
void warm_film(renderer::ui::photo_look::Grade& g) {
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
}

// Sets the Vivid slide filter's fields in `g`: deep blues and rich greens, strong contrast, as
// slide film.
void vivid_slide(renderer::ui::photo_look::Grade& g) {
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
}

// Sets the Cool slide filter's fields in `g`: clean and crisp, cool shadows, clear blue skies.
void cool_slide(renderer::ui::photo_look::Grade& g) {
    g.contrast = 0.2f;
    g.shoulder = 0.3f;
    g.saturation = 1.1f;
    g.gain = {0.97f, 1.0f, 1.04f};
    g.shadow_tint = {-0.01f, 0.0f, 0.03f};
    g.high_tint = {0.0f, 0.005f, 0.01f};
    g.greens_blues = {0.02f, 0.05f, -0.02f, 0.2f};
    g.oranges = {0.0f, -0.05f};
    g.grain = 0.06f;
}

// Sets the Tungsten night filter's fields in `g`: cinema film for lamp light; cool, with red glow
// round lights.
void tungsten_night(renderer::ui::photo_look::Grade& g) {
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
}

// Sets the Blockbuster filter's fields in `g`: teal shadows, orange highlights, as an action film's
// grade.
void blockbuster(renderer::ui::photo_look::Grade& g) {
    g.contrast = 0.25f;
    g.shoulder = 0.5f;
    g.saturation = 1.05f;
    g.lift = {0.0f, 0.01f, 0.015f};
    g.shadow_tint = {-0.03f, 0.01f, 0.045f};
    g.high_tint = {0.05f, 0.02f, -0.03f};
    g.greens_blues = {0.06f, -0.15f, -0.04f, 0.1f};
    g.oranges = {0.0f, 0.2f};
    g.vignette = 0.15f;
}

// Sets the Golden hour filter's fields in `g`: low sun; amber light, soft glow, violet shadows.
void golden_hour(renderer::ui::photo_look::Grade& g) {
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
}

// Sets the Neon filter's fields in `g`: magenta lights, cyan shadows, glowing signs.
void neon(renderer::ui::photo_look::Grade& g) {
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
}

// Sets the Dream filter's fields in `g`: pastel colours in a soft mist.
void dream(renderer::ui::photo_look::Grade& g) {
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
}

// Sets the Super 8 filter's fields in `g`: a home movie; faded warm colour, heavy grain, dark
// corners.
void super_8(renderer::ui::photo_look::Grade& g) {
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
}

// Sets the Bleach bypass filter's fields in `g`: silver kept in the print; little colour, hard
// contrast.
void bleach_bypass(renderer::ui::photo_look::Grade& g) {
    g.contrast = 0.45f;
    g.shoulder = 0.2f;
    g.saturation = 0.45f;
    g.gain = {0.98f, 1.0f, 1.02f};
    g.shadow_tint = {-0.005f, 0.0f, 0.005f};
    g.grain = 0.12f;
    g.vignette = 0.2f;
}

// Sets the Noir filter's fields in `g`: black and white through a red filter; dark skies, hard
// light.
void noir(renderer::ui::photo_look::Grade& g) {
    g.mono = 1.0f;
    g.mono_weights = {0.55f, 0.4f, 0.05f};
    g.contrast = 0.55f;
    g.shoulder = 0.3f;
    g.grain = 0.3f;
    g.grain_size = 1.2f;
    g.vignette = 0.4f;
}

// Sets the Silver filter's fields in `g`: soft black and white with fine grain.
void silver(renderer::ui::photo_look::Grade& g) {
    g.mono = 1.0f;
    g.mono_weights = {0.3f, 0.59f, 0.11f};
    g.contrast = 0.1f;
    g.shoulder = 0.6f;
    g.lift = {0.03f, 0.03f, 0.03f};
    g.diffusion = 0.1f;
    g.grain = 0.35f;
    g.grain_size = 1.4f;
    g.vignette = 0.2f;
}

// Sets the Sepia filter's fields in `g`: an old toned print.
void sepia(renderer::ui::photo_look::Grade& g) {
    g.mono = 1.0f;
    g.mono_weights = {0.3f, 0.59f, 0.11f};
    g.mono_tone = {1.12f, 0.92f, 0.68f};
    g.contrast = 0.1f;
    g.shoulder = 0.5f;
    g.lift = {0.04f, 0.03f, 0.015f};
    g.grain = 0.3f;
    g.vignette = 0.4f;
}

// Sets the Comic filter's fields in `g`: a printed comic; few tones, ink outlines, dots in the
// shade.
void comic(renderer::ui::photo_look::Grade& g) {
    g.contrast = 0.25f;
    g.saturation = 1.35f;
    g.vibrance = 0.3f;
    g.posterize = 1.0f;
    g.ink = 1.0f;
    g.halftone = 0.8f;
}

// The filters, in kFilterNames's order after None. Each copies a film stock's or a colourist's
// way with colour, tuned for the games' bright cartoon worlds: warm film and slide film for
// planets in daylight, tungsten and neon for cities at night, black and white and a comic print.
renderer::ui::photo_look::Grade grade(int n) {
    renderer::ui::photo_look::Grade g;

    // Each filter's settings; the rest stay neutral.
    switch (n) {
        case 1:  // Warm film
            warm_film(g);
            break;
        case 2:  // Vivid slide
            vivid_slide(g);
            break;
        case 3:  // Cool slide
            cool_slide(g);
            break;
        case 4:  // Tungsten night
            tungsten_night(g);
            break;
        case 5:  // Blockbuster
            blockbuster(g);
            break;
        case 6:  // Golden hour
            golden_hour(g);
            break;
        case 7:  // Neon
            neon(g);
            break;
        case 8:  // Dream
            dream(g);
            break;
        case 9:  // Super 8
            super_8(g);
            break;
        case 10:  // Bleach bypass
            bleach_bypass(g);
            break;
        case 11:  // Noir
            noir(g);
            break;
        case 12:  // Silver
            silver(g);
            break;
        case 13:  // Sepia
            sepia(g);
            break;
        case 14:  // Comic
            comic(g);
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

// The share of a `aspect` picture each side loses to the shape: left, right, bottom, top.
std::array<float, 4> crop_bars(float aspect) {
    return photo_output::bars(choice(kCrop), aspect);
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
    look.panorama = choice(kProjection) == 0 ? 0.0f : 1.0f;

    return look;
}

// How a press on a row is used: not known yet (it may stay a tap), moving the row's slider, or
// scrolling the list.
enum class Press : std::uint8_t {
    Tap,
    Slide,
    Scroll
};

// An arrow or a D-pad direction held down, for its repeats (held_repeat.h).
struct Hold {
    int across = 0;                           // -1 left, 1 right: the picked row's value
    int along = 0;                            // -1 up, 1 down: the pick
    int setting = -1;                         // the row a value is changed on
    SDL_Keycode key = SDLK_UNKNOWN;           // the key held, unless a pad's button is
    int button = SDL_GAMEPAD_BUTTON_INVALID;  // the pad's button held
    SDL_JoystickID pad = 0;                   // the pad it is on
    float seconds = 0.0f;                     // how long it has been held
    int repeats = 0;                          // the repeats done so far
};

// Photo mode's motion: what the screen shows, eased each frame toward what the settings ask, so
// nothing jumps: the look, the lens, the panel and its parts.
struct Motion {
    renderer::ui::photo_look::Look look;      // the look as drawn
    float appear = 0.0f;                      // the panel: 0 gone, 1 in place
    float hint = 0.0f;                        // the hint shown while the panel is hidden
    float grid = 0.0f;                        // the thirds' lines
    float flash = 0.0f;                       // the shutter's flash after a photo, from 1 down to 0
    float zoom = 1.0f;                        // the lens's zoom as drawn
    float roll = 0.0f;                        // degrees: the roll as drawn
    float depth = 0.0f;                       // the depth blur's strength as drawn
    int projection = 0;                       // the projection the zoom was set for
    int tab = 0;                              // the tab drawn
    float tab_t = 1.0f;                       // 0 to 1: the change of tab, done at 1
    float tab_dir = 1.0f;                     // its way: 1 to the right, -1 to the left
    float slide = 0.0f;                       // the list's scroll as drawn
    float scroll = 0.0f;                      // the list's scroll asked for (wheel, drag, pick)
    bool follow = true;                       // the pick moved by a key: the list shows it
    int press_row = -1;                       // the row the button went down on (-1: none)
    Press press = Press::Tap;                 // what that press does
    ImVec2 press_at{};                        // where it went down
    float press_value = 0.0f;                 // the row's slider then
    float press_scroll = 0.0f;                // the list's scroll then
    bool press_track = false;                 // it went down on the slider's track
    int tip = -1;                             // the setting whose tip is shown
    int tip_from = -1;                        // the one before, fading out
    float tip_t = 1.0f;                       // 0 to 1: the change of tip
    double limited_at = -1.0;                 // ImGui's time the limit last held the camera back
    std::array<float, kSettingCount> knob{};  // each slider's knob, 0 to 1 along its track
    bool shoot_armed = false;                 // the photo is taken next frame, the lens settled
    Hold hold;                                // the direction held down
};

// Photo mode's motion as last drawn; only the window's thread touches it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): photo mode's free functions carry no state pointer (11.4)
Motion g_motion;

constexpr float kUiRate = 16.0f;       // the panel's parts ease in about a fifth of a second
constexpr float kAppearRate = 11.0f;   // the panel coming and going
constexpr float kLookRate = 9.0f;      // the look, in about a third of a second
constexpr float kLensRate = 12.0f;     // zoom and roll
constexpr float kFlashRate = 6.0f;     // the shutter's flash fading
constexpr float kTabSeconds = 0.32f;   // a change of tab
constexpr float kTipSeconds = 0.22f;   // a change of the tip's line
constexpr float kWheelStep = 48.0f;    // dp the list scrolls for a wheel notch
constexpr double kLimitSeconds = 1.5;  // the limit's line stays after the camera stopped at it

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
    const auto& bars = g_motion.look.bars;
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
    const float a = smooth(g_motion.flash) * 0.55f;

    ImGui::GetBackgroundDrawList()->AddRectFilled(
        ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(255, 255, 255, static_cast<int>(255 * a))
    );
}

// The device the player used last, whose keys photo mode names.
enum class Hand {
    Keys,   // the keyboard and mouse
    Pad,    // a controller
    Touch,  // a touch screen, with no keys
};

// Returns the device the player used last: a controller's press, else a touch screen where there
// is one, else the keyboard and mouse.
Hand hand() {
    // A controller used last names its buttons, on a touch screen too.
    if (s.menu_motion.pad) {
        return Hand::Pad;
    }

    return drawer_possible() ? Hand::Touch : Hand::Keys;
}

// The key or button that does something, as the device in hand names it.
std::string key_for(const char* key, SDL_GamepadButton button) {
    // Each device its own names.
    switch (hand()) {
        case Hand::Pad:
            return pad_name(pad_type(), button);
        case Hand::Keys:
            return key;
        // A touch screen has no keys to name: the chips are tapped.
        case Hand::Touch:
            return "";
    }

    return "";
}

// Returns how wide `text` is drawn in `font` at its own size, in pixels.
float text_width(ImFont* font, const std::string& text) {
    return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, text.c_str()).x;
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
    Leave,
    Fine
};

// Each tab's icon.
constexpr std::array<Icon, kTabs.size()> kTabIcons =
    {Icon::Camera, Icon::Lens, Icon::Look, Icon::Light, Icon::Scene};

// Draws the Light icon, a sun (its disc and eight rays), centred on `c` in units of `u`, in
// strokes `line` wide of `ink`.
void draw_sun(ImDrawList* list, ImVec2 c, float u, float line, ImU32 ink) {
    const auto p = [&](float x, float y) {
        return ImVec2(c.x + x * u, c.y + y * u);
    };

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
}

// Draws the Leave icon, out through a door, centred on `c` in units of `u`, in strokes `line` wide
// of `ink`.
void draw_door(ImDrawList* list, ImVec2 c, float u, float line, ImU32 ink) {
    const auto p = [&](float x, float y) {
        return ImVec2(c.x + x * u, c.y + y * u);
    };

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
}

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
            draw_sun(list, c, u, line, ink);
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
            draw_door(list, c, u, line, ink);
            break;
        case Icon::Fine:  // a sight: a ring, its four marks and the point it aims at
            list->AddCircle(c, 6.0f * u, ink, 0, line);
            list->AddCircleFilled(c, 1.4f * u, ink);
            list->AddLine(p(0.0f, -9.0f), p(0.0f, -4.5f), ink, line);
            list->AddLine(p(0.0f, 4.5f), p(0.0f, 9.0f), ink, line);
            list->AddLine(p(-9.0f, 0.0f), p(-4.5f, 0.0f), ink, line);
            list->AddLine(p(4.5f, 0.0f), p(9.0f, 0.0f), ink, line);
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

// Where Take photo's plate is drawn: its top left corner, its size and its corners' rounding.
struct Plate {
    ImVec2 at;       // Top left, in pixels.
    ImVec2 size;     // Width and height, in pixels.
    float rounding;  // The corners' radius, in pixels.
};

// Take photo's gold plate at `plate`: its button where the bar is `live`, and the plate
// dipping while it is held or the shutter fires. The dip, for what is drawn on it.
float take_photo_plate(ImDrawList* list, const Plate& plate, float alpha, bool live) {
    const ImVec2 at = plate.at;
    const ImVec2 size = plate.size;
    const float rounding = plate.rounding;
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
        std::max(lit(ImGui::GetID("##photo_take_held"), held), smooth(g_motion.flash));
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
    // A new tip: the shown one becomes the one going out.
    if (pick != g_motion.tip) {
        g_motion.tip_from = g_motion.tip;
        g_motion.tip = pick;
        g_motion.tip_t = g_motion.tip_from < 0 ? 1.0f : 0.0f;
    }

    g_motion.tip_t = std::min(1.0f, g_motion.tip_t + frame_seconds() / kTipSeconds);
}

// The panel's place and state this frame.
struct Panel {
    ImVec2 a;             // its top left
    float width = 0.0f;   // its size
    float height = 0.0f;  // and its height
    float inner = 0.0f;   // its width inside the padding
    float alpha = 1.0f;   // how far it has faded in
    bool live = false;    // it takes presses
};

constexpr float kMargin = 12.0f;       // dp from the window's edges
constexpr float kPad = 10.0f;          // dp inside the panel's edge
constexpr float kGap = 6.0f;           // dp between rows
constexpr float kRound = 6.0f;         // dp: a row's corners
constexpr float kPanelWidth = 320.0f;  // dp, at most 42% of the window (kPanelShare)
constexpr float kPanelShare = 0.42f;   // the share of the window's width the panel may take
constexpr float kRowHeight = 36.0f;    // dp: a row
constexpr float kTrackHeight = 20.0f;  // dp: a slider's track under its row's name
constexpr float kTrackInset = 14.0f;   // dp: the track's ends from the row's sides
constexpr float kTrackLift = 6.0f;     // dp the track sits up into its row
constexpr float kTouchScale = 1.15f;   // a thumb's rows on a touch screen
constexpr float kDragSlop = 6.0f;      // dp a press may move and still be a tap
constexpr float kSlotSize = 26.0f;     // dp: a box of a slots row
constexpr float kChevronZone = 26.0f;  // dp: the left arrow of a choice, pressed for the last name
constexpr float kFootHeight = 48.0f;   // dp: the actions and Take photo
constexpr float kSaveHeight = 44.0f;   // dp: the photo's size, shape and file type over the foot
constexpr float kTipHeight = 38.0f;    // dp: two lines of the picked row's tip

// Rows a thumb can hit on a touch screen; the desktop's are smaller.
float touch_scale() {
    return drawer_possible() ? kTouchScale : 1.0f;
}

// A row's own line: its name and value.
float line_height() {
    return dp(kRowHeight) * touch_scale();
}

// A row's whole height: a slider's track always shows under its line.
float row_height(int setting) {
    const bool slider = kSpecs[setting].kind == Kind::Slider;

    return line_height() + (slider ? dp(kTrackHeight) * touch_scale() : 0.0f);
}

// A slider's track in a row at `at`, `inner` wide: its left, its middle and its width.
struct Track {
    float x = 0.0f;       // its left
    float middle = 0.0f;  // its middle, down from the top
    float width = 0.0f;   // its width
};

// Returns the track of a slider row at `at`, `inner` wide.
Track track_of(ImVec2 at, float inner) {
    const float middle =
        at.y + line_height() + dp(kTrackHeight) * touch_scale() * 0.5f - dp(kTrackLift);
    return {at.x + dp(kTrackInset), middle, inner - dp(kTrackInset) * 2.0f};
}

// An arrow head pointing left (`way` -1) or right (1), centred on `c`.
void draw_chevron(ImDrawList* list, ImVec2 c, float way, ImU32 ink) {
    const float u = dp(4.0f);  // half the arrow's height

    list->PathLineTo(ImVec2(c.x - way * u * 0.6f, c.y - u));
    list->PathLineTo(ImVec2(c.x + way * u * 0.6f, c.y));
    list->PathLineTo(ImVec2(c.x - way * u * 0.6f, c.y + u));
    list->PathStroke(ink, 0, dp(1.6f));
}

// The left edge of a choice's value with its arrows ("< Value >"), right-aligned in a row at
// `at`; a press left of it, inside kChevronZone, is a press on the left arrow.
float choice_left(int setting, ImVec2 at, float inner) {
    const float right = at.x + inner - dp(12.0f);

    return right - dp(14.0f) - text_width(menu_fonts.strong, chip_value(setting)) - dp(14.0f);
}

// The left edge of a slots row's first box, right-aligned in a row at `at`.
float slots_left(int setting, ImVec2 at, float inner) {
    const float count = static_cast<float>(kSpecs[setting].count);

    return at.x + inner - dp(10.0f) - count * dp(kSlotSize) - (count - 1.0f) * dp(kGap);
}

// The box of a slots row under `x`, or -1.
int slot_at(int setting, ImVec2 at, float inner, float x) {
    const float left = slots_left(setting, at, inner);
    const float step = dp(kSlotSize) + dp(kGap);
    const int n = static_cast<int>(std::floor((x - left) / step));

    const bool inside = x >= left && n < kSpecs[setting].count
                        && x - left - step * static_cast<float>(n) <= dp(kSlotSize);

    return inside ? n : -1;
}

// A tap on a row at `at`: a choice moves on (back on its left arrow or with the right button),
// an action is done, a box of a slots row is used (saved over with the right button).
void tap_row(int setting, ImVec2 at, float inner, bool right) {
    const float x = ImGui::GetIO().MousePos.x;

    // Each kind takes a tap its own way; a slider's tap only picks it.
    switch (kSpecs[setting].kind) {
        case Kind::Choice: {
            const float left = choice_left(setting, at, inner);
            const bool back = right || (x >= left - dp(kChevronZone) && x <= left + dp(12.0f));
            step_setting(setting, back ? -1 : 1);
            break;
        }
        case Kind::Action:
            act(setting);
            break;
        case Kind::Slots:
            // Only a press on a box uses it.
            if (const int box = slot_at(setting, at, inner, x); box >= 0) {
                use_slot(setting, box, right);
            }

            break;
        case Kind::Slider:
            break;
    }
}

// A held press on a row: once it moves past the slop, across a slider it moves the knob, else it
// scrolls the list (`room` tall, `total` long). On the track a mouse moves the knob at once.
void drag_row(int setting, ImVec2 at, float inner, float total, float room) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 moved(io.MousePos.x - g_motion.press_at.x, io.MousePos.y - g_motion.press_at.y);
    const bool slider = kSpecs[setting].kind == Kind::Slider;

    // Past the slop: the way it went says what the press does.
    if (g_motion.press == Press::Tap && std::hypot(moved.x, moved.y) > dp(kDragSlop)) {
        g_motion.press =
            slider && std::abs(moved.x) > std::abs(moved.y) ? Press::Slide : Press::Scroll;
    }

    // The knob: on the track it follows the pointer, elsewhere it moves by the drag.
    if (g_motion.press == Press::Slide) {
        const Spec& spec = kSpecs[setting];
        const Track track = track_of(at, inner);
        const float range = slider_high(setting) - spec.low;
        const float t = std::clamp((io.MousePos.x - track.x) / track.width, 0.0f, 1.0f);

        const float v = g_motion.press_track ? spec.low + range * t
                                             : g_motion.press_value + range * moved.x / track.width;
        set_slider(setting, spec.low + std::round((v - spec.low) / spec.step) * spec.step);
    } else if (g_motion.press == Press::Scroll) {
        g_motion.scroll =
            std::clamp(g_motion.press_scroll - moved.y, 0.0f, std::max(0.0f, total - room));
        g_motion.follow = false;
    }
}

// Where a row of the open tab is drawn: its setting, its top left corner and its width inside the
// panel.
struct RowPlace {
    int setting;  // The row's setting, by Setting's order.
    ImVec2 at;    // Top left, in pixels.
    float inner;  // The row's width, in pixels.
};

// Row `n` of the open tab at `row`, `height` tall: one button for the whole row, so a press
// anywhere on it is its own (nothing lies over it). True while the pointer is over it.
bool row_input(const RowPlace& row, std::size_t n, float height, float total, float room) {
    const int setting = row.setting;
    const ImVec2 at = row.at;
    const float inner = row.inner;
    const ImGuiIO& io = ImGui::GetIO();

    ImGui::SetCursorScreenPos(at);
    const bool released = ImGui::InvisibleButton(
        std::format("##photo_row{}", setting).c_str(),
        ImVec2(inner, height),
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight
    );

    // A new press: the row is picked, and what the press does waits for its first move.
    if (ImGui::IsItemActivated()) {
        s.photo.chip[s.photo.tab] = static_cast<int>(n);
        g_motion.press_row = setting;
        g_motion.press = Press::Tap;
        g_motion.press_at = io.MousePos;
        g_motion.press_value = slider_value(setting);
        g_motion.press_scroll = g_motion.scroll;
        g_motion.press_track =
            kSpecs[setting].kind == Kind::Slider && io.MousePos.y >= at.y + line_height() * 0.8f;

        // A mouse on the track takes the knob at once; a finger waits to see which way it goes.
        if (g_motion.press_track && io.MouseSource != ImGuiMouseSource_TouchScreen) {
            g_motion.press = Press::Slide;
        }
    }

    // Held: a drag.
    if (ImGui::IsItemActive() && g_motion.press_row == setting) {
        drag_row(setting, at, inner, total, room);
    }

    // Let go without a drag: a tap.
    if (released && g_motion.press == Press::Tap) {
        tap_row(setting, at, inner, ImGui::IsMouseReleased(ImGuiMouseButton_Right));
    }

    return ImGui::IsItemHovered();
}

// A slider's track and knob under its row's line; the knob eases to its value.
void draw_track(ImDrawList* list, int setting, const Track& track, float alpha, bool held) {
    const Spec& spec = kSpecs[setting];
    const float range = slider_high(setting) - spec.low;
    const float t = std::clamp((slider_value(setting) - spec.low) / range, 0.0f, 1.0f);
    float& shown = g_motion.knob[static_cast<std::size_t>(setting)];

    ease(shown, t, kUiRate * 1.4f);
    const float knob = track.x + track.width * shown;

    // A slider that can go below zero fills from its middle; the rest from the left.
    const float from = spec.low < 0.0f ? track.x + track.width * (-spec.low / range) : track.x;
    const float half = dp(2.0f);  // half the track's thickness

    list->AddRectFilled(
        ImVec2(track.x, track.middle - half),
        ImVec2(track.x + track.width, track.middle + half),
        ui_colors::fade(ui().ink_deep, alpha),
        half
    );
    list->AddRectFilled(
        ImVec2(std::min(from, knob), track.middle - half),
        ImVec2(std::max(from, knob), track.middle + half),
        ui_colors::fade(ui().amber, alpha),
        half
    );
    const float grow = lit(ImGui::GetID(std::format("##photo_knob{}", setting).c_str()), held);

    list->AddCircleFilled(
        ImVec2(knob, track.middle), dp(6.0f + 2.0f * grow), ui_colors::fade(ui().gold, alpha)
    );
}

// A slots row's boxes: a full one filled, an empty one only outlined, the picked one ringed.
void draw_slots(ImDrawList* list, const RowPlace& row, float glow, float alpha) {
    const int setting = row.setting;
    ImFont* strong = menu_fonts.strong;
    const float size = dp(kSlotSize);
    const float middle = row.at.y + line_height() * 0.5f;
    float x = slots_left(setting, row.at, row.inner);

    // Each box with its number.
    for (int i = 0; i < kSpecs[setting].count; ++i) {
        const bool full = slot_full(setting, i);
        const bool picked = i == choice(setting);
        const ImVec2 a(x, middle - size * 0.5f);
        const ImVec2 b(x + size, middle + size * 0.5f);
        const ImU32 fill = full ? ui_colors::mix(ui().ink, ui().amber, 0.6f) : ui().control_card_hi;

        list->AddRectFilled(a, b, ui_colors::fade(fill, alpha), dp(4.0f));

        // The picked box has a ring, brighter while its row is picked.
        if (picked) {
            list->AddRect(
                a,
                b,
                ui_colors::fade(ui_colors::mix(ui().soft, ui().gold, glow), alpha),
                dp(4.0f),
                0,
                dp(1.5f)
            );
        }

        const std::string label = std::format("{}", i + 1);

        const ImVec2 place =
            centred_text(strong, strong->FontSize, label, ImVec2(x + size * 0.5f, middle));
        const ImU32 number = full ? ui().bar_ink : ui().soft;

        list->AddText(
            strong, strong->FontSize, place, ui_colors::fade(number, alpha), label.c_str()
        );
        x += size + dp(kGap);
    }
}

// What a row shows right of its name: a choice's "< Value >", an action's arrow (and its box), a
// slider's value, a slots row's boxes.
void draw_row_value(ImDrawList* list, const RowPlace& row, float glow, float alpha) {
    const int setting = row.setting;
    const ImVec2 at = row.at;
    const float inner = row.inner;
    ImFont* strong = menu_fonts.strong;
    const float middle = at.y + line_height() * 0.5f;
    const float right = at.x + inner - dp(12.0f);
    const ImU32 ink = ui_colors::fade(ui_colors::mix(ui().text, ui().gold, glow), alpha);
    const std::string value = chip_value(setting);
    const float value_w = text_width(strong, value);

    // Each kind shows its value its own way.
    switch (kSpecs[setting].kind) {
        case Kind::Choice: {
            const float left = choice_left(setting, at, inner);
            draw_chevron(list, ImVec2(left + dp(5.0f), middle), -1.0f, ink);
            list->AddText(
                strong,
                strong->FontSize,
                ImVec2(left + dp(14.0f), beside_caps(strong, middle)),
                ink,
                value.c_str()
            );
            draw_chevron(list, ImVec2(right - dp(5.0f), middle), 1.0f, ink);
            break;
        }
        case Kind::Action:
            draw_chevron(list, ImVec2(right - dp(5.0f), middle), 1.0f, ink);
            list->AddText(
                strong,
                strong->FontSize,
                ImVec2(right - dp(16.0f) - value_w, beside_caps(strong, middle)),
                ink,
                value.c_str()
            );
            break;
        case Kind::Slider:
            list->AddText(
                strong,
                strong->FontSize,
                ImVec2(right - value_w, beside_caps(strong, middle)),
                ink,
                value.c_str()
            );
            break;
        case Kind::Slots:
            draw_slots(list, row, glow, alpha);
            break;
    }
}

// A row at `row`: its ground (lit under the pointer, gold-tinted while picked), its name and value,
// and a slider's track.
void draw_row(ImDrawList* list, const RowPlace& row, bool hovered, bool on, float alpha) {
    const int setting = row.setting;
    const ImVec2 at = row.at;
    const float inner = row.inner;
    ImFont* body = menu_fonts.bar;
    const float h = row_height(setting);
    const float hover = lit(ImGui::GetID(std::format("##photo_hover{}", setting).c_str()), hovered);
    const float glow = lit(ImGui::GetID(std::format("##photo_on{}", setting).c_str()), on);

    const ImU32 ground = ui_colors::mix(
        ui_colors::mix(ui().control_card, ui().control_card_hi, hover),
        ui_colors::mix(ui().ink, ui().amber, 0.22f),
        glow
    );
    list->AddRectFilled(
        at, ImVec2(at.x + inner, at.y + h), ui_colors::fade(ground, alpha), dp(kRound)
    );
    list->AddText(
        body,
        body->FontSize,
        ImVec2(at.x + dp(12.0f), beside_caps(body, at.y + line_height() * 0.5f)),
        ui_colors::fade(ui_colors::mix(ui().soft, ui().gold, glow), alpha),
        kSpecs[setting].name
    );
    draw_row_value(list, row, glow, alpha);

    // A slider's track, always there: the whole of it takes a press.
    if (kSpecs[setting].kind == Kind::Slider) {
        const bool held = g_motion.press_row == setting && g_motion.press == Press::Slide;

        draw_track(list, setting, track_of(at, inner), alpha, held);
    }
}

// Moves the pick along the open tab's rows, round its ends; the list shows the new pick.
void move_pick(int by) {
    const int count = static_cast<int>(tab_settings(s.photo.tab).size());
    int& at = s.photo.chip[s.photo.tab];

    at = (at + count + by) % count;
    g_motion.follow = true;
}

// Opens tab `tab`: its rows come in from the way it went, the list at its pick.
void follow_tab() {
    // A new tab.
    if (s.photo.tab != g_motion.tab) {
        int step = s.photo.tab - g_motion.tab;
        const int count = static_cast<int>(kTabs.size());

        // Past the ends: the other way is shorter.
        if (std::abs(step) > count / 2) {
            step = step > 0 ? step - count : step + count;
        }

        g_motion.tab_dir = step >= 0 ? 1.0f : -1.0f;
        g_motion.tab = s.photo.tab;
        g_motion.tab_t = 0.0f;
        g_motion.scroll = 0.0f;
        g_motion.slide = 0.0f;
        g_motion.follow = true;
        g_motion.press_row = -1;
    }

    g_motion.tab_t = std::min(1.0f, g_motion.tab_t + frame_seconds() / kTabSeconds);
}

// The keys that change tab, at both ends of a line over the tabs, each with its arrow and each a
// button too. None on a touch screen, which has no keys. Returns the line's height.
float draw_tab_keys(ImDrawList* list, const Panel& p, float y) {
    const std::string back = key_for("Shift+Tab", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    const std::string next = key_for("Tab", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);

    // A touch screen: the tabs are tapped.
    if (back.empty()) {
        return 0.0f;
    }

    const float h = key_cap_height() + dp(4.0f);
    const float middle = y + h * 0.5f;
    const float left = p.a.x + dp(kPad);
    const float right = p.a.x + p.width - dp(kPad);
    const ImU32 ink = ui_colors::fade(ui().soft, p.alpha);
    const float back_w = dp(14.0f) + key_caps(list, left + dp(14.0f), middle, back, p.alpha);

    draw_chevron(list, ImVec2(left + dp(5.0f), middle), -1.0f, ink);
    const float next_w =
        dp(14.0f) + key_caps(list, right - dp(14.0f) - key_cap_width(next), middle, next, p.alpha);
    draw_chevron(list, ImVec2(right - dp(5.0f), middle), 1.0f, ink);

    // Pressing a key's cap does what the key does.
    if (p.live) {
        ImGui::SetCursorScreenPos(ImVec2(left, y));

        // The last tab.
        if (ImGui::InvisibleButton("##photo_tab_back", ImVec2(back_w, h))) {
            move_tab(-1);
        }

        ImGui::SetCursorScreenPos(ImVec2(right - next_w, y));

        // The next tab.
        if (ImGui::InvisibleButton("##photo_tab_next", ImVec2(next_w, h))) {
            move_tab(1);
        }
    }

    return h + dp(kGap);
}

// Eases how far each tab has grown to show its name into `grown`, the tab `open` growing and
// the rest shrinking. Returns the width the names take together.
float grow_tabs(std::size_t open, std::array<float, kTabs.size()>& grown) {
    ImFont* strong = menu_fonts.strong;
    float named = 0.0f;

    // How far each tab has grown to show its name.
    for (std::size_t i = 0; i < kTabs.size(); ++i) {
        grown[i] = lit(ImGui::GetID(std::format("##photo_tab_on{}", i).c_str()), i == open);
        named += grown[i] * (text_width(strong, kTabs[i]) + dp(8.0f));
    }

    return named;
}

// Lays the button of tab `i` at `at`, `size`; a press opens that tab.
void tab_button(std::size_t i, ImVec2 at, ImVec2 size) {
    ImGui::SetCursorScreenPos(at);

    // Pressed: that tab opens.
    if (ImGui::InvisibleButton(std::format("##photo_tab{}", i).c_str(), size)) {
        s.photo.tab = static_cast<int>(i);
    }
}

// The tabs: an icon each; the open one grows to show its name on the gold, the others share
// what is left. Returns their height.
float draw_tabs(ImDrawList* list, const Panel& p, float y) {
    ImFont* strong = menu_fonts.strong;
    const float tab_h = dp(36.0f);
    const float icon = dp(20.0f);
    const float gap = dp(kGap);
    const auto open = static_cast<std::size_t>(s.photo.tab);

    std::array<float, kTabs.size()> grown{};
    const float named = grow_tabs(open, grown);

    const float count = static_cast<float>(kTabs.size());
    const float plain_w = (p.inner - named - gap * (count - 1.0f)) / count;
    float x = p.a.x + dp(kPad);

    // Each tab: pressable; the icon dark on the gold, light elsewhere.
    for (std::size_t i = 0; i < kTabs.size(); ++i) {
        const float name_w = grown[i] * (text_width(strong, kTabs[i]) + dp(8.0f));
        const float w = plain_w + name_w;

        // A press opens it.
        if (p.live) {
            tab_button(i, ImVec2(x, y), ImVec2(w, tab_h));
        }

        const ImU32 ground = ui_colors::mix(ui().control_card, ui().amber, grown[i]);

        list->AddRectFilled(
            ImVec2(x, y), ImVec2(x + w, y + tab_h), ui_colors::fade(ground, p.alpha), dp(kRound)
        );
        const ImU32 ink =
            ui_colors::fade(ui_colors::mix(ui().text, ui().bar_ink, grown[i]), p.alpha);
        const float left = x + (w - icon - name_w) * 0.5f;

        draw_icon(list, kTabIcons[i], ImVec2(left + icon * 0.5f, y + tab_h * 0.5f), icon, ink);

        // The open tab's name, fading in as it grows.
        if (grown[i] > 0.01f) {
            list->PushClipRect(ImVec2(x, y), ImVec2(x + w, y + tab_h), true);
            const ImVec2 at(left + icon + dp(8.0f), beside_caps(strong, y + tab_h * 0.5f));

            list->AddText(
                strong,
                strong->FontSize,
                at,
                ui_colors::fade(ui().bar_ink, p.alpha * grown[i]),
                kTabs[i]
            );
            list->PopClipRect();
        }

        x += w + gap;
    }

    return tab_h;
}

// The list's scroll: the wheel over the panel (up and down, or across) moves it, a key's new pick
// is brought into view; it stays inside the list.
void scroll_list(const Panel& p, float pick_top, float pick_h, float total, float room) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool over = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const float wheel = io.MouseWheel + io.MouseWheelH;

    // Either wheel over the panel scrolls it: down and right go down the list.
    if (p.live && over && wheel != 0.0f) {
        g_motion.scroll -= wheel * dp(kWheelStep);
        g_motion.follow = false;
    }

    // A key moved the pick: the list shows it, moving no more than it must.
    if (g_motion.follow) {
        g_motion.scroll = std::clamp(g_motion.scroll, pick_top + pick_h - room, pick_top);
        g_motion.follow = false;
    }

    g_motion.scroll = std::clamp(g_motion.scroll, 0.0f, std::max(0.0f, total - room));

    // A finger or the pointer dragging the list moves it as far as it goes; the rest eases.
    if (g_motion.press == Press::Scroll && g_motion.press_row >= 0) {
        g_motion.slide = g_motion.scroll;
    } else {
        ease(g_motion.slide, g_motion.scroll, kUiRate);
    }
}

// Soft edges where the list runs on past its room, above and below.
void list_edges(ImDrawList* list, const Panel& p, float top, float bottom, float total) {
    const float edge = dp(24.0f);
    const ImU32 ground = ui_colors::fade(ui().panel, 0.94f * p.alpha);
    const ImU32 clear = ui_colors::fade(ui().panel, 0.0f);

    // Rows below.
    if (g_motion.slide < total - (bottom - top) - 0.5f) {
        list->AddRectFilledMultiColor(
            ImVec2(p.a.x, bottom - edge),
            ImVec2(p.a.x + p.width, bottom),
            clear,
            clear,
            ground,
            ground
        );
    }

    // Rows above.
    if (g_motion.slide > 0.5f) {
        list->AddRectFilledMultiColor(
            ImVec2(p.a.x, top), ImVec2(p.a.x + p.width, top + edge), ground, ground, clear, clear
        );
    }
}

// The open tab's rows between `top` and `bottom`, scrolled; they come in from the way the tab
// went.
void draw_list(ImDrawList* list, const Panel& p, float top, float bottom) {
    const std::vector<int> settings = tab_settings(s.photo.tab);
    const int pick = picked();
    const float gap = dp(kGap);
    float total = 0.0f;
    float pick_top = 0.0f;

    // Each row's place, for the pick's.
    for (const int setting : settings) {
        // The pick's place, for the scroll.
        if (setting == pick) {
            pick_top = total;
        }

        total += row_height(setting) + gap;
    }

    total = std::max(0.0f, total - gap);
    const float room = std::max(0.0f, bottom - top);

    // Let go: the press is over.
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
        g_motion.press_row = -1;
    }

    scroll_list(p, pick_top, row_height(pick), total, room);
    const float t = out_cubic(g_motion.tab_t);
    const float x = p.a.x + dp(kPad) + dp(28.0f) * g_motion.tab_dir * (1.0f - t);
    const float alpha = p.alpha * smooth(g_motion.tab_t * 1.25f);

    list->PushClipRect(ImVec2(p.a.x, top), ImVec2(p.a.x + p.width, bottom), true);
    float y = top - g_motion.slide;

    // Each row: only one in the list's room takes presses.
    for (std::size_t n = 0; n < settings.size(); ++n) {
        const int setting = settings[n];
        const float h = row_height(setting);
        const bool in_view = y + h > top && y < bottom;

        const RowPlace row{setting, ImVec2(x, y), p.inner};
        const bool hovered = p.live && in_view && row_input(row, n, h, total, room);

        draw_row(list, row, hovered, setting == pick, alpha);
        y += h + gap;
    }

    list->PopClipRect();
    list_edges(list, p, top, bottom, total);
}

// The id of the tip that tells the camera is at its limit (after every setting's).
constexpr int kLimitTip = kSettingCount;

// Returns the keys that change setting `setting` from outside the panel, on the device in hand
// (photo_mode_event and the camera's keys); empty where that device has none.
std::string tip_keys(int setting) {
    const Hand now = hand();

    // A controller: Speed, Fine turn and the next tick have buttons of their own.
    if (now == Hand::Pad) {
        // Held, not pressed once.
        if (setting == kFineTurn) {
            return "hold " + pad_name(pad_type(), SDL_GAMEPAD_BUTTON_LEFT_STICK);
        }

        // The shoulders, which change the tab while the camera stands still.
        if (setting == kSpeed) {
            return std::format(
                "while moving, hold {}: faster, {}: slower",
                pad_name(pad_type(), SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER),
                pad_name(pad_type(), SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)
            );
        }

        return setting == kNextTick ? pad_name(pad_type(), SDL_GAMEPAD_BUTTON_RIGHT_STICK) : "";
    }

    // A touch screen: Speed and Fine turn have buttons on the picture; the rows are tapped.
    if (now == Hand::Touch) {
        // Its button multiplies the row's speed.
        if (setting == kSpeed) {
            return "the Speed button: faster or slower";
        }

        return setting == kFineTurn ? "the button on the left" : "";
    }

    // The keyboard and mouse: the settings photo_mode_event and the camera's keys change.
    switch (setting) {
        case kMode:
            return "F";
        case kFov:
            return "the wheel";
        case kRoll:
            return "Z and C";
        case kSpeed:
            return "Shift: faster, Ctrl: slower";
        case kFineTurn:
            return "hold Ctrl";
        case kBlur:
            return "click the picture to focus";
        case kTime:
            return "T";
        case kNextTick:
            return "N";
        case kView:
            return "keys 1 to 4";
        case kKeepView:
            return "Shift+1 to 4, or right click a box";
        // The rest are changed on the panel only.
        default:
            return "";
    }
}

// The tip's words: the picked row's, or that the camera stopped at the limit.
std::string tip_text(int tip) {
    // The limit's own line, with how far it lets the camera go.
    if (tip == kLimitTip) {
        const float limit = choice(kLimit) == 0 ? kNearLimit : kFarLimit;

        return std::format(
            "At the limit: {:.0f} units from Ratchet's start. Limit Off frees it", limit
        );
    }

    const std::string keys = tip_keys(tip);

    // The device's own way to do it, where it has one, after the words for every device.
    return keys.empty() ? std::string(kSpecs[tip].tip)
                        : std::format("{} ({})", kSpecs[tip].tip, keys);
}

// The tip at `y`: what the picked row does, or the limit's line while the camera is held there;
// a new one fades in over the old.
void draw_tip(ImDrawList* list, const Panel& p, float y) {
    ImFont* body = menu_fonts.bar;
    const PhotoPose pose = DebugCamera::drawn_photo_pose();

    // Held back by the limit now: its line shows for a moment after.
    if (pose.limited && pose.serial == s.photo.serial) {
        g_motion.limited_at = ImGui::GetTime();
    }

    const bool limited = g_motion.limited_at >= 0.0
                         && ImGui::GetTime() - g_motion.limited_at < kLimitSeconds
                         && choice(kLimit) != 2;
    follow_tip(limited ? kLimitTip : picked());
    const float t = out_cubic(g_motion.tip_t);
    const float x = p.a.x + dp(kPad) + dp(4.0f);
    const float wrap = p.inner - dp(8.0f);

    // The tip going out, then the one coming in.
    if (g_motion.tip_from >= 0 && t < 1.0f) {
        const std::string old = tip_text(g_motion.tip_from);

        list->AddText(
            body,
            body->FontSize,
            ImVec2(x, y + dp(4.0f) - dp(6.0f) * t),
            ui_colors::fade(ui().soft, p.alpha * (1.0f - t)),
            old.c_str(),
            nullptr,
            wrap
        );
    }

    const std::string now = tip_text(g_motion.tip);
    const ImU32 ink = g_motion.tip == kLimitTip ? ui().gold : ui().soft;

    list->AddText(
        body,
        body->FontSize,
        ImVec2(x, y + dp(4.0f) + dp(6.0f) * (1.0f - t)),
        ui_colors::fade(ink, p.alpha * t),
        now.c_str(),
        nullptr,
        wrap
    );
}

// Lays action `n`'s button at `at`, `size` across; a press does what its key does. True while
// the pointer is over it.
bool action_button(int n, ImVec2 at, float size) {
    ImGui::SetCursorScreenPos(at);

    // Pressed: it does what its key does.
    if (ImGui::InvisibleButton(std::format("##photo_action{}", n).c_str(), ImVec2(size, size))) {
        press_action(n);
    }

    return ImGui::IsItemHovered();
}

// One of the foot's action buttons: which one, where, how large and whether it is lit.
struct ActionButton {
    int n;       // The action, by kActions's order: the HUD's switch, Hide, Leave.
    ImVec2 at;   // Top left, in pixels.
    float size;  // Its width and height, in pixels.
    bool on;     // True to light it (the HUD shown).
};

// An action's button at `button.at`: its icon, and under it its key where the device has keys.
// `button.on` lights it (the HUD shown).
void draw_action(ImDrawList* list, const Panel& p, const ActionButton& button) {
    const int n = button.n;
    const ImVec2 at = button.at;
    const float size = button.size;
    const bool on = button.on;
    constexpr std::array<Icon, 3> kActions = {Icon::Hud, Icon::Hide, Icon::Leave};

    const std::array<std::string, 3> keys = {
        key_for("U", SDL_GAMEPAD_BUTTON_NORTH),
        key_for("H", SDL_GAMEPAD_BUTTON_WEST),
        key_for("Esc", SDL_GAMEPAD_BUTTON_EAST),
    };
    // Only a live panel takes presses.
    const bool hovered = p.live && action_button(n, at, size);

    const float hover =
        lit(ImGui::GetID(std::format("##photo_action_hover{}", n).c_str()), hovered);
    const float lit_on = lit(ImGui::GetID(std::format("##photo_action_on{}", n).c_str()), on);

    const ImU32 ground = ui_colors::mix(
        ui_colors::mix(ui().control_card, ui().control_card_hi, hover),
        ui_colors::mix(ui().ink, ui().amber, 0.22f),
        lit_on
    );
    list->AddRectFilled(
        at, ImVec2(at.x + size, at.y + size), ui_colors::fade(ground, p.alpha), dp(kRound)
    );
    const std::string& key = keys[static_cast<std::size_t>(n)];
    const float icon_y = key.empty() ? at.y + size * 0.5f : at.y + size * 0.4f;
    const ImU32 ink = ui_colors::fade(ui_colors::mix(ui().text, ui().gold, lit_on), p.alpha);

    draw_icon(
        list,
        kActions[static_cast<std::size_t>(n)],
        ImVec2(at.x + size * 0.5f, icon_y),
        dp(20.0f),
        ink
    );

    // The key, small, under the icon.
    if (!key.empty()) {
        ImFont* small = menu_fonts.small;

        const ImVec2 place = centred_text(
            small, small->FontSize, key, ImVec2(at.x + size * 0.5f, at.y + size * 0.8f)
        );
        list->AddText(
            small, small->FontSize, place, ui_colors::fade(ui().soft, p.alpha), key.c_str()
        );
    }
}

constexpr int kLargestSide = 16384;  // pixels: a photo's frame side, even where the GPU allows more
constexpr int kSafeSide = 8192;      // pixels: the side every GPU the port runs on can draw

// What this device can draw for a photo: the GPU's largest texture side and kShotPixels.
photo_output::Limits shot_limits() {
    const int gpu = renderer::gpu::limits().texture_side;

    return {gpu > 0 ? std::min(gpu, kLargestSide) : kSafeSide, kShotPixels};
}

// The photo Enter makes now. A long exposure gathers the window's frames, so it is the window's
// size whatever Size says.
photo_output::Plan output_plan(int box_width, int box_height) {
    const int size = choice(kLongExposure) > 0 ? 0 : choice(kSize);

    return photo_output::plan(size, choice(kCrop), box_width, box_height, shot_limits());
}

// Each setting kept in the settings file by its name (Resolution, Shape, File type), with its key.
std::array<std::pair<int, std::string*>, 3> output_choices() {
    settings::Settings& kept = settings::get();

    return {{{kSize, &kept.photo_size}, {kCrop, &kept.photo_shape}, {kFormat, &kept.photo_file}}};
}

// Resolution, Shape and File type as the settings file has them; a name the list lacks is left as it is.
void read_output_choices() {
    // Each, by its name among the choice's names.
    for (const auto& [setting, name] : output_choices()) {
        const Spec& spec = kSpecs[setting];
        const auto end = spec.names.begin() + spec.count;

        const auto found =
            std::find_if(spec.names.begin(), end, [&](const char* n) { return *name == n; });

        // Known: picked.
        if (found != end) {
            value(setting) = static_cast<float>(found - spec.names.begin());
        }
    }
}

// Resolution, Shape and File type changed on the panel: kept in the settings file.
void keep_output_choices() {
    bool changed = false;

    // Each whose name differs from the file's.
    for (const auto& [setting, name] : output_choices()) {
        const std::string now = chip_value(setting);

        // Changed on the panel since the file was written.
        if (*name != now) {
            *name = now;
            changed = true;
        }
    }

    // One write for all of them.
    if (changed) {
        settings::save();
    }
}

// Lays the output chip of `setting`'s button at `at`, `size`. Let go on it, it moves to the next
// name, or back on its left arrow or the right button. True while the pointer is over it.
bool output_chip_button(int setting, ImVec2 at, ImVec2 size) {
    ImGui::SetCursorScreenPos(at);

    // Let go on it: the next name, or the last one on its left arrow or the right button.
    if (ImGui::InvisibleButton(
            std::format("##photo_output{}", setting).c_str(),
            size,
            ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight
        )) {
        const bool back = ImGui::IsMouseReleased(ImGuiMouseButton_Right)
                          || ImGui::GetIO().MousePos.x < at.x + dp(kChevronZone);

        step_setting(setting, back ? -1 : 1);
    }

    return ImGui::IsItemHovered();
}

// One of the output chips: its setting, where it is, its caption and whether the caption warns.
struct OutputChip {
    int setting;          // Resolution, Shape or File type, by Setting's order.
    ImVec2 at;            // Top left, in pixels.
    ImVec2 size;          // Width and height, in pixels.
    std::string caption;  // The small line over its value.
    bool warn;            // True to draw the caption gold.
};

// An output chip of `chip.setting` (Resolution, Shape, File type) at `chip.at`, `chip.size`:
// its caption small over its value, gold when `chip.warn`. A press moves it on; its left arrow or
// the right button moves it back.
void draw_output_chip(ImDrawList* list, const Panel& p, const OutputChip& chip) {
    const int setting = chip.setting;
    const ImVec2 at = chip.at;
    const ImVec2 size = chip.size;
    const std::string& caption = chip.caption;
    const bool warn = chip.warn;
    // Only a live panel takes presses.
    const bool hovered = p.live && output_chip_button(setting, at, size);

    const float hover =
        lit(ImGui::GetID(std::format("##photo_output_hover{}", setting).c_str()), hovered);
    ImFont* small = menu_fonts.small;
    ImFont* strong = menu_fonts.strong;
    const std::string value = chip_value(setting);
    const float middle_x = at.x + size.x * 0.5f;
    const float value_y = at.y + size.y * 0.66f;  // the value under the caption
    const ImU32 ink = ui_colors::fade(ui().text, p.alpha);

    list->AddRectFilled(
        at,
        ImVec2(at.x + size.x, at.y + size.y),
        ui_colors::fade(ui_colors::mix(ui().control_card, ui().control_card_hi, hover), p.alpha),
        dp(kRound)
    );
    list->AddText(
        small,
        small->FontSize,
        centred_text(small, small->FontSize, caption, ImVec2(middle_x, at.y + size.y * 0.3f)),
        ui_colors::fade(warn ? ui().gold : ui().soft, p.alpha),
        caption.c_str()
    );
    list->AddText(
        strong,
        strong->FontSize,
        centred_text(strong, strong->FontSize, value, ImVec2(middle_x, value_y)),
        ink,
        value.c_str()
    );

    // The arrows, where the value leaves room for them.
    if (text_width(strong, value) + dp(36.0f) <= size.x) {
        draw_chevron(list, ImVec2(at.x + dp(9.0f), value_y), -1.0f, ink);
        draw_chevron(list, ImVec2(at.x + size.x - dp(9.0f), value_y), 1.0f, ink);
    }
}

// What Enter saves, always in sight over the foot at `y`: the resolution (its caption gold when
// this device makes it smaller), the shape and the file type.
void draw_output(ImDrawList* list, const Panel& p, float y, const photo_output::Plan& plan) {
    const float gap = dp(kGap);
    const float w = (p.inner - gap * 2.0f) / 3.0f;
    const float h = dp(kSaveHeight);
    const float x = p.a.x + dp(kPad);

    draw_output_chip(list, p, {kSize, ImVec2(x, y), ImVec2(w, h), "Resolution", plan.limited});
    draw_output_chip(list, p, {kCrop, ImVec2(x + w + gap, y), ImVec2(w, h), "Shape", false});
    draw_output_chip(
        list, p, {kFormat, ImVec2(x + (w + gap) * 2.0f, y), ImVec2(w, h), "File", false}
    );
}

// The foot at `y`: the actions (the HUD's switch, Hide, Leave), then Take photo filling the rest,
// flat gold with a dark camera, its words and its key where they fit.
void draw_foot(ImDrawList* list, const Panel& p, float y) {
    const float size = dp(kFootHeight);
    const float gap = dp(kGap);

    // Each action.
    for (int n = 0; n < 3; ++n) {
        const float x = p.a.x + dp(kPad) + (size + gap) * static_cast<float>(n);

        draw_action(list, p, {n, ImVec2(x, y), size, n == 0 && s.photo.hud});
    }

    const float x = p.a.x + dp(kPad) + (size + gap) * 3.0f;
    const float w = p.a.x + dp(kPad) + p.inner - x;

    const float inset =
        take_photo_plate(list, {ImVec2(x, y), ImVec2(w, size), dp(kRound)}, p.alpha, p.live);
    ImFont* strong = menu_fonts.strong;
    const std::string key = key_for("Enter", SDL_GAMEPAD_BUTTON_SOUTH);
    const char* words = "Take photo";
    const float icon = dp(22.0f) - inset;
    const float key_w = key.empty() ? 0.0f : key_cap_width(key) + dp(8.0f);
    const bool room = icon + dp(8.0f) + text_width(strong, words) + key_w + dp(16.0f) <= w;
    const float content = icon + (room ? dp(8.0f) + text_width(strong, words) : 0.0f) + key_w;
    float cx = x + (w - content) * 0.5f;
    const float middle = y + size * 0.5f;
    const ImU32 ink = ui_colors::fade(ui().bar_ink, p.alpha);

    draw_icon(list, Icon::Camera, ImVec2(cx + icon * 0.5f, middle), icon, ink);
    cx += icon;

    // Its words, where they fit.
    if (room) {
        list->AddText(
            strong, strong->FontSize, ImVec2(cx + dp(8.0f), beside_caps(strong, middle)), ink, words
        );
        cx += dp(8.0f) + text_width(strong, words);
    }

    // Its key, where the device has keys.
    if (!key.empty()) {
        key_cap(list, cx + dp(8.0f), middle, key, p.alpha);
    }
}

// The panel on the right of the picture, on every device: the tab keys and the tabs on top, the
// open tab's rows in the middle (scrolled by the wheel, a drag or the pick), the picked row's tip,
// what Enter saves (`plan`), then the actions and Take photo at the foot. `appear` (0 to 1) slides
// it in from the right; `live`: it takes presses.
void draw_panel(float appear, bool live, const photo_output::Plan& plan) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    Panel p;

    p.width = std::min(dp(kPanelWidth), viewport->Size.x * kPanelShare);
    p.height = viewport->Size.y - dp(kMargin) * 2.0f;
    p.a = ImVec2(
        viewport->Pos.x + viewport->Size.x - dp(kMargin) - p.width
            + (1.0f - out_cubic(appear)) * (p.width + dp(kMargin)),
        viewport->Pos.y + dp(kMargin)
    );
    p.inner = p.width - dp(kPad) * 2.0f;
    p.alpha = appear;
    p.live = live;
    follow_tab();
    ImGui::SetNextWindowPos(p.a);
    ImGui::SetNextWindowSize(ImVec2(p.width, p.height));
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground
                             | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav
                             | ImGuiWindowFlags_NoFocusOnAppearing
                             | ImGuiWindowFlags_NoScrollWithMouse;

    // A panel on its way out takes nothing.
    if (!live) {
        flags |= ImGuiWindowFlags_NoInputs;
    }

    ImGui::Begin("##photo_panel", nullptr, flags);
    ImDrawList* list = ImGui::GetWindowDrawList();

    list->AddRectFilled(
        p.a,
        ImVec2(p.a.x + p.width, p.a.y + p.height),
        ui_colors::fade(ui().panel, 0.94f * p.alpha),
        dp(12.0f)
    );
    float y = p.a.y + dp(kPad);

    y += draw_tab_keys(list, p, y);
    y += draw_tabs(list, p, y) + dp(kGap) * 2.0f;
    const float foot_y = p.a.y + p.height - dp(kPad) - dp(kFootHeight);
    const float output_y = foot_y - dp(kGap) - dp(kSaveHeight);
    const float tip_y = output_y - dp(kGap) - dp(kTipHeight);

    draw_list(list, p, y, tip_y - dp(kGap));
    draw_tip(list, p, tip_y);
    draw_output(list, p, output_y, plan);
    draw_foot(list, p, foot_y);
    ImGui::End();
}

constexpr float kPictureButton = 64.0f;  // dp: a round button on the picture (touch)

// A round button on the picture at the bottom left, where the other thumb is.
struct PictureButton {
    const char* id;     // its ImGui window's name
    const char* label;  // the small word in it
    const char* value;  // the word over it in place of the icon; null: Fine turn's icon
    int place;          // 0 the lowest, 1 the one over it
    bool on;            // drawn lit
};

// Draws `button`; `appear` (0 to 1) fades it in with the panel; `live`: it takes presses. True
// when it was tapped.
bool draw_picture_button(const PictureButton& button, float appear, bool live) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float size = dp(kPictureButton);
    const float up = static_cast<float>(button.place) * (size + dp(kMargin));

    const ImVec2 at(
        viewport->Pos.x + dp(kMargin), viewport->Pos.y + viewport->Size.y - dp(kMargin) - size - up
    );
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground
                             | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav
                             | ImGuiWindowFlags_NoFocusOnAppearing;

    // A button on its way out takes nothing.
    if (!live) {
        flags |= ImGuiWindowFlags_NoInputs;
    }

    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(ImVec2(size, size));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin(button.id, nullptr, flags);
    ImGui::PopStyleVar();
    ImGui::SetCursorScreenPos(at);

    const bool tapped = ImGui::InvisibleButton("##button", ImVec2(size, size));
    const float on = lit(ImGui::GetID("##on"), button.on);

    const ImU32 ground =
        ui_colors::mix(ui().panel, ui_colors::mix(ui().ink, ui().amber, 0.22f), on);
    const ImU32 ink = ui_colors::fade(ui_colors::mix(ui().text, ui().gold, on), appear);
    const ImVec2 centre(at.x + size * 0.5f, at.y + size * 0.5f);
    const ImVec2 top(centre.x, at.y + size * 0.4f);
    ImDrawList* list = ImGui::GetWindowDrawList();
    ImFont* small = menu_fonts.small;
    ImFont* strong = menu_fonts.strong;

    list->AddCircleFilled(centre, size * 0.5f, ui_colors::fade(ground, 0.94f * appear));

    // Its value, or its icon.
    if (button.value != nullptr) {
        const ImVec2 place = centred_text(strong, strong->FontSize, button.value, top);

        list->AddText(strong, strong->FontSize, place, ink, button.value);
    } else {
        draw_icon(list, Icon::Fine, top, dp(22.0f), ink);
    }

    list->AddText(
        small,
        small->FontSize,
        centred_text(small, small->FontSize, button.label, ImVec2(centre.x, at.y + size * 0.74f)),
        ink,
        button.label
    );
    ImGui::End();

    return tapped;
}

// On a touch screen, Fine turn's switch on the picture, lit while it is on; `appear` and `live` as
// for draw_picture_button.
void draw_fine_button(float appear, bool live) {
    const PictureButton button{"##photo_fine", "Fine", nullptr, 0, choice(kFineTurn) == 1};

    // Tapped: on or off.
    if (draw_picture_button(button, appear, live)) {
        step_setting(kFineTurn, 1);
    }
}

// On a touch screen, the speed two fingers move the camera at, over the Fine button; lit when it is
// not 1x. `appear` and `live` as for draw_picture_button.
void draw_speed_button(float appear, bool live) {
    int& speed = s.photo.touch_speed;
    const char* value = kTouchSpeedNames[static_cast<std::size_t>(speed)];
    const PictureButton button{"##photo_speed", "Speed", value, 1, speed != 0};

    // Tapped: the next speed, round the end.
    if (draw_picture_button(button, appear, live)) {
        speed = (speed + 1) % static_cast<int>(kTouchSpeeds.size());
    }
}

// With the bar hidden: what brings it back and what takes the photo (`plan`, the file type), at
// `alpha`.
void draw_hint(float alpha, const photo_output::Plan& plan) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* list = ImGui::GetForegroundDrawList();
    ImFont* bar = menu_fonts.bar;
    const std::string show = key_for("H", SDL_GAMEPAD_BUTTON_WEST);
    const std::string take = key_for("Enter", SDL_GAMEPAD_BUTTON_SOUTH);
    const char* line = show.empty() ? "Tap to show the panel" : "Show the panel";

    const std::string take_line =
        std::format("Take photo ({} {})", photo_output::pixels_text(plan), photo_format().name);
    const float h = dp(36.0f);

    const float w = dp(24.0f) + text_width(bar, line)
                    + (show.empty() ? 0.0f
                                    : key_cap_width(show) + dp(20.0f) + key_cap_width(take)
                                          + text_width(bar, take_line) + dp(12.0f));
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
            take_line.c_str()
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

// Reads the game's camera into `eye`: its own data where the game gives it, else the eye last
// drawn. False when neither is there.
bool game_eye(float (&eye)[3]) {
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

    return has_eye;
}

// Sets free flight with no limit when a scene plays or the game's camera is far from the pivot
// already set, so photo mode starts from the game's own framing.
void start_from_game_view() {
    float eye[3]{};
    const bool has_eye = game_eye(eye);

    // A scene plays (a cutscene, a landing: the game offers its skip), or the game's camera is far
    // from Ratchet (a wide shot): free flight with no limit, from that camera, so the scene's own
    // framing is where the photo starts. Ratchet may be hidden or elsewhere in a scene.
    const bool scene = openrac_game_skip_buttons != nullptr && openrac_game_skip_buttons() != 0;

    const float reach =
        std::hypot(eye[0] - s.photo.pivot[0], eye[1] - s.photo.pivot[1], eye[2] - s.photo.pivot[2]);

    // Free flight from the game's view.
    if (scene || (has_eye && reach > kFarLimit)) {
        value(kMode) = 1.0f;
        value(kLimit) = 2.0f;
    }
}

// Puts the bar's motion at its start: the lens as the game's, and its parts in their places at
// once.
void reset_motion() {
    // The lens starts as the game's; the bar's parts take their places at once.
    g_motion.zoom = 1.0f;
    g_motion.roll = 0.0f;
    g_motion.tab = s.photo.tab;
    g_motion.tab_t = 1.0f;
    g_motion.scroll = 0.0f;
    g_motion.slide = 0.0f;
    g_motion.follow = true;
    g_motion.press_row = -1;
    g_motion.tip = -1;
    g_motion.shoot_armed = false;
    g_motion.hold = {};
    s.photo.touch_speed = 0;
}

// Holds the game and turns the freecam on. Needs a world in the last tick. Developer mode
// also permits a scene without a playable hero, using the drawn camera as its starting point.
void enter_photo_mode() {
    float position[3]{};
    float rotation[3]{};
    std::int32_t state = 0;

    // On already.
    if (s.photo.on) {
        return;
    }

    // The match cannot wait, and a free camera would show where the others are.
    if (online_match()) {
        notify({.id = "photo", .title = "No photo mode in an online match", .seconds = 3.0});
        return;
    }

    const bool has_hero =
        openrac_game_hero != nullptr && openrac_game_hero(position, rotation, &state) != 0;
    // Developer tools can inspect a world such as the title screen without a playable hero.
    const auto scene_eye = !has_hero && s.developer ? DebugCamera::drawn_game_eye() : std::nullopt;

    if (!has_hero && !scene_eye) {
        notify({.id = "photo", .title = "Photo mode works in a level", .seconds = 3.0});
        return;
    }

    // The game's pause menu (or another screen of its own) is up: no world to frame.
    if ((s.draws & kLevelLayers) == 0) {
        notify({.id = "photo", .title = "Close the game's menu first", .seconds = 3.0});
        return;
    }

    // The first start: every setting at its start; later ones keep the player's.
    if (!s.photo.values_set) {
        reset_settings(0, static_cast<int>(kTabs.size()) - 1);
        s.photo.values_set = true;
    }

    // Photo details and the photo's size, shape and file type are kept in the settings file, for
    // every game and run.
    value(kDetails) = settings::get().photo_metadata ? 1.0f : 0.0f;
    read_output_choices();
    // The menu gives the pause back as it closes (set_menu): the pause it keeps is photo mode's.
    s.photo.paused_before = s.menu_open ? s.keep_paused : s.paused;
    s.keep_paused = true;
    s.paused = true;
    s.held_frames = 0;
    s.photo.on = true;
    s.photo.level = s.level;

    if (scene_eye) {
        s.photo.pivot = *scene_eye;
        value(kMode) = 1.0f;
        value(kLimit) = 2.0f;
    } else {
        s.photo.pivot = scene::Vec3{position[0], position[1], position[2] + kChest};
        start_from_game_view();
    }

    s.photo.hidden = false;
    s.photo.zoom = 1.0f;
    value(kRoll) = 0.0f;
    ++s.photo.serial;
    reset_motion();
    set_freecam_enabled(true);
    s.camera_tools.mode = CameraDebugMode::FreeLook;
    hold_back_input();
    dismiss("status.speed");
    // One tick runs with the free camera on, so the held picture keeps what the game's camera
    // left out (a moby behind it), as the freecam's own ticks do; it is shown as a glide.
    s.step = true;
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
    s.photo.shot_frame = {};
    s.photo.shot_frames = 0;
    s.photo.pending_shot.reset();
    s.photo.details.clear();

    // The gallery goes with it.
    if (photo_gallery_open()) {
        photo_gallery_toggle();
    }

    g_motion.shoot_armed = false;
    g_motion.press_row = -1;
    g_motion.hold = {};
    s.photo.press.reset();
    s.photo.fingers.clear();
    settings::set_quiet(false);
    exit_freecam();
    hold_back_input();
    s.paused = s.photo.paused_before;
    s.keep_paused = s.photo.paused_before;
}

namespace {

// Whether class `oclass` is one of the game's ships (openrac_front_end's ship_classes).
bool ship_class(int oclass) {
    // Each range, up to the one that ends them.
    for (const auto& range : openrac_game_front_end->ship_classes) {
        // A range whose last is 0 ends them.
        if (range[1] <= 0) {
            break;
        }

        if (oclass >= range[0] && oclass <= range[1]) {
            return true;
        }
    }

    return false;
}

// Adds every moby of the hero to `out`: his body, his items and the small mobys on him.
void add_hero_mobys(std::vector<std::uint32_t>& out) {
    // The game lists none: the frame goes by its own reading of the hero.
    if (openrac_game_front_end == nullptr || openrac_game_front_end->hero_mobys == nullptr) {
        return;
    }

    std::array<gaddr, 32> mobys{};  // more than a hero's seven items and his extras need
    const unsigned count = openrac_game_front_end->hero_mobys(mobys.data(), mobys.size());

    out.insert(out.end(), mobys.begin(), mobys.begin() + std::min<std::size_t>(count, 32));
}

// Adds the level's live creatures (enemies, people) when `creatures`, and its ships when `ships`,
// to `out`.
void add_level_mobys(std::vector<std::uint32_t>& out, bool creatures, bool ships) {
    constexpr int kMostMobys = 4096;  // more than any level holds at once
    std::vector<openrac_game_moby_state> mobys(kMostMobys);
    const int count = openrac_game_play_host->mobys(mobys.data(), kMostMobys);

    // Each one's address, by its slot.
    for (int i = 0; i < std::min(count, kMostMobys); ++i) {
        const openrac_game_moby_state& m = mobys[static_cast<std::size_t>(i)];

        // A creature: its class says so (OPENRAC_MOBY_CREATURE).
        if ((creatures && (m.flags & kCreatureFlag) != 0) || (ships && ship_class(m.oclass))) {
            out.push_back(static_cast<std::uint32_t>(openrac_game_play_host->moby_at(m.slot)));
        }
    }
}

// The addresses of every moby the picture leaves out, sorted.
std::vector<std::uint32_t> hidden_addresses() {
    std::vector<std::uint32_t> out;
    const bool creatures = choice(kEnemies) == 1 && knows_creatures();
    const bool ships = choice(kShip) == 1 && knows_ships();

    // Ratchet hidden.
    if (choice(kHideHero) == 1) {
        add_hero_mobys(out);
    }

    // The level's list is read only when something of it is hidden.
    if (creatures || ships) {
        add_level_mobys(out, creatures, ships);
    }

    std::sort(out.begin(), out.end());

    return out;
}

// The freecam's settings, from photo mode's Camera tab: its speed, its culling view and how it
// leaves.
void camera_settings() {
    CameraDebugSettings& tools = s.camera_tools;

    tools.speed = value(kSpeed);
    tools.return_mode = choice(kLeaveBy) == 0 ? CameraReturn::Glide : CameraReturn::Jump;
    tools.return_seconds = value(kGlideTime);
    tools.face_distance = value(kFaceDistance);
    tools.face_height = value(kFaceHeight);
    const int culling = s.developer ? choice(kCulling) : 0;

    tools.mode = culling == 0 ? CameraDebugMode::FreeLook : CameraDebugMode::CullingInspection;
    tools.culling_target = std::max(0, culling - 1);
}

// Returns how far the camera may go from where Ratchet stood: Limit's near or far distance, or 0
// for Off.
float limit_distance() {
    // Limit's first choice is the near distance.
    if (choice(kLimit) == 0) {
        return kNearLimit;
    }

    // Its second is the far one.
    if (choice(kLimit) == 1) {
        return kFarLimit;
    }

    return 0.0f;
}

}  // namespace

std::optional<PhotoView> photo_view() {
    // Off: the freecam flies as it does for a developer.
    if (!s.photo.on) {
        return std::nullopt;
    }

    PhotoView view;

    view.orbit = choice(kMode) == 0;
    view.pivot = s.photo.pivot;
    view.limit = limit_distance();
    view.walls = choice(kWalls) == 1;
    view.zoom = g_motion.zoom;
    view.roll = radians(g_motion.roll);
    // Fingers move the camera by the Speed row and the Speed button; at the row's start, 1x.
    const float touch =
        value(kSpeed) / kStartSpeed * kTouchSpeeds[static_cast<std::size_t>(s.photo.touch_speed)];
    const std::array<float, 2> pan = std::exchange(s.photo.pan, {});

    view.nearer = std::exchange(s.photo.nearer, 0.0f) * touch;
    view.pan = {pan[0] * touch, pan[1] * touch};
    view.hide_hero = choice(kHideHero) == 1;
    view.depth_blur = g_motion.depth;
    view.depth_range = value(kFocusSize);
    view.focus = s.photo.focus;

    // The depth blur works on the flat picture, before the panorama is bent from it.
    if (choice(kProjection) == 1) {
        view.focus = renderer::ui::photo_projection::flat_point(
            s.photo.focus, unzoomed_tangent() / g_motion.zoom
        );
    }

    view.go_to = s.photo.go_to;
    view.go_serial = s.photo.go_serial;
    view.shot_width = s.photo.shot_frame[0];
    view.shot_height = s.photo.shot_frame[1];
    const int pose = std::min(static_cast<int>(std::lround(value(kPose))), hero_pose_count());

    // A pose of his own (1 on), or the game's (0).
    if (pose > 0) {
        view.pose = PoseChoice{pose - 1, value(kPoseFrame)};
    }

    view.shot = std::exchange(s.photo.pending_shot, std::nullopt);
    view.serial = s.photo.serial;
    view.hidden_mobys = hidden_addresses();
    camera_settings();

    return view;
}

float photo_turn(bool held) {
    return held || choice(kFineTurn) == 1 ? value(kFineSpeed) : 1.0f;
}

// Takes `key` or pad button `b` while a photo is being taken: Esc or the east button stops a long
// exposure; nothing else changes the picture until it is done.
void key_while_shooting(SDL_Keycode key, int b) {
    // Stop the long exposure; a large photo is only a few frames.
    if (s.photo.exposing && (key == SDLK_ESCAPE || b == SDL_GAMEPAD_BUTTON_EAST)) {
        stop_exposure();
    }
}

// Takes `key` or pad button `b` as one of photo mode's actions: leave, take the photo, hide the
// panel, the game's HUD or the next tick. True when it was one.
bool action_key(SDL_Keycode key, int b) {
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

    // Hide or show the panel: H or the west button.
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

    return false;
}

// Takes `key` or pad button `b` as a view, Time, the mode or a tab; `shift` keeps a view instead
// of going to it, and goes back a tab. True when it was one.
bool setting_key(SDL_Keycode key, int b, bool shift) {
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

    return false;
}

// Returns the way `key` or pad button `b` moves across a row: -1 left, 1 right, 0 for neither.
int across_of(SDL_Keycode key, int b) {
    // Left or the pad's left.
    if (key == SDLK_LEFT || b == SDL_GAMEPAD_BUTTON_DPAD_LEFT) {
        return -1;
    }

    // Right or the pad's right.
    if (key == SDLK_RIGHT || b == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
        return 1;
    }

    return 0;
}

// Returns the way `key` or pad button `b` moves along the rows: 1 down, -1 up, 0 for neither.
int along_of(SDL_Keycode key, int b) {
    // Down or the pad's down.
    if (key == SDLK_DOWN || b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) {
        return 1;
    }

    // Up or the pad's up.
    if (key == SDLK_UP || b == SDL_GAMEPAD_BUTTON_DPAD_UP) {
        return -1;
    }

    return 0;
}

// Takes `key` or button `b` of `pad` as a move: up and down pick a row, left and right change it
// (with the panel shown), again while it is held (repeat_hold). True when it was one.
bool move_key(SDL_Keycode key, int b, SDL_JoystickID pad) {
    const int across = across_of(key, b);
    const int along = along_of(key, b);

    // Up and down pick a row, left and right change it (with the panel shown).
    if ((across != 0 || along != 0) && !s.photo.hidden) {
        // Along the list, round its ends; or the picked row's value.
        if (along != 0) {
            move_pick(along);
        } else {
            step_setting(picked(), across);
        }

        g_motion.hold =
            {.across = along != 0 ? 0 : across,
             .along = along,
             .setting = picked(),
             .key = key,
             .button = b,
             .pad = pad};

        return true;
    }

    return false;
}

// Lets go of the held direction when `e` is its release, its pad went away or the window lost the
// focus.
void release_hold(const SDL_Event& e) {
    const Hold& hold = g_motion.hold;

    const bool key = e.type == SDL_EVENT_KEY_UP && e.key.key == hold.key;

    const bool button = e.type == SDL_EVENT_GAMEPAD_BUTTON_UP && e.gbutton.button == hold.button
                        && e.gbutton.which == hold.pad;
    const bool gone = e.type == SDL_EVENT_GAMEPAD_REMOVED && e.gdevice.which == hold.pad;

    // Any of them ends the repeats.
    if (key || button || gone || e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        g_motion.hold = {};
    }
}

// Returns how many times `hold` has repeated by now: rows and choices steadily, a slider faster
// the longer it is held, an action or a slot never.
int hold_repeats(const Hold& hold) {
    // Along the rows.
    if (hold.along != 0) {
        return held_repeat::steady(hold.seconds, held_repeat::kRowRate);
    }

    const Spec& spec = kSpecs[hold.setting];

    // A choice's names pass slowly enough to read.
    if (spec.kind == Kind::Choice) {
        return held_repeat::steady(hold.seconds, held_repeat::kChoiceRate);
    }

    // A slider is crossed in the same time whatever its length.
    if (spec.kind == Kind::Slider) {
        const float steps = (slider_high(hold.setting) - spec.low) / spec.step;

        return held_repeat::growing(hold.seconds, steps);
    }

    return 0;
}

// Repeats the direction held down, once a frame. `live`: photo mode shows its panel and takes keys.
void repeat_hold(bool live) {
    Hold& hold = g_motion.hold;

    // Nothing held.
    if (hold.across == 0 && hold.along == 0) {
        return;
    }

    // The panel is away, or a press elsewhere picked another row: the hold is over.
    if (!live || (hold.across != 0 && picked() != hold.setting)) {
        hold = {};
        return;
    }

    hold.seconds += frame_seconds();
    const int due = hold_repeats(hold);
    const int more = due - std::exchange(hold.repeats, due);

    // None due this frame.
    if (more <= 0) {
        return;
    }

    // Along the rows, a slider's steps at once, or a choice's next name.
    if (hold.along != 0) {
        move_pick(hold.along);
    } else if (kSpecs[hold.setting].kind == Kind::Slider) {
        step_slider(hold.setting, hold.across * more);
    } else {
        step_setting(hold.setting, hold.across);
    }
}

// Takes a left button press or release `e` over the picture, `over_bar` when the pointer is over
// the bar. The left button dragged turns the camera; a click that stays put focuses the lens blur
// there. True when the event was photo mode's own.
bool left_button_event(const SDL_Event& e, bool over_bar) {
    const bool press = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;

    if (press) {
        // The picker needs the left press in ImGui. Right drag and Alt still turn the camera.
        if (over_bar || picker_enabled()) {
            return false;
        }

        s.camera_right_mouse = true;
        s.photo.press = ImVec2(e.button.x, e.button.y);
        return true;
    }

    if (!s.photo.press) {
        return false;
    }

    s.camera_right_mouse = false;

    // A click that did not move, with the blur on: the sharp point goes there.
    if (choice(kBlur) != 0 && s.photo.box_size.x > 0.0f
        && std::hypot(e.button.x - s.photo.press->x, e.button.y - s.photo.press->y) < kTapSlop) {
        s.photo.focus = {
            std::clamp((e.button.x - s.photo.box_at.x) / s.photo.box_size.x, 0.0f, 1.0f),
            std::clamp(1.0f - (e.button.y - s.photo.box_at.y) / s.photo.box_size.y, 0.0f, 1.0f),
        };
    }

    s.photo.press.reset();

    return false;
}

// Keys and buttons while photo mode is on and the menu is shut. True when the event was its own.
bool photo_mode_event(const SDL_Event& e) {
    const bool down = e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat;
    const bool button = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;

    release_hold(e);

    // A key or a button: what photo mode does with it.
    if (down || button) {
        s.menu_motion.pad = button;
        const SDL_Keycode key = down ? e.key.key : SDLK_UNKNOWN;
        const bool shift = down && (e.key.mod & SDL_KMOD_SHIFT) != 0;
        const int b = button ? e.gbutton.button : -1;

        // A photo being taken: Esc or the east button stops a long exposure; nothing else
        // changes the picture until it is done.
        if (s.photo.exposing || s.photo.shoot || s.photo.pending_shot
            || s.photo.shot_frame[0] > 0) {
            key_while_shooting(key, b);
            return true;
        }

        // While the camera moves or the panel is hidden, the shoulders are its speed (camera.cpp).
        if ((b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER || b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)
            && photo_shoulders_set_speed(SDL_GetGamepadFromID(e.gbutton.which))) {
            return true;
        }

        // An action, a setting's key or a move, in that order.
        return action_key(key, b) || setting_key(key, b, shift)
               || move_key(key, b, button ? e.gbutton.which : 0);
    }

    const ImGuiIO* io = s.initialised ? &ImGui::GetIO() : nullptr;
    const bool over_bar = io != nullptr && io->WantCaptureMouse;

    // The wheel over the picture zooms the lens, as a camera's ring does.
    if (e.type == SDL_EVENT_MOUSE_WHEEL && e.wheel.which != SDL_TOUCH_MOUSEID && !over_bar) {
        const bool held = (SDL_GetModState() & SDL_KMOD_CTRL) != 0;

        set_fov(lens_fov() - e.wheel.y * kFovStep * photo_turn(held));
        return true;
    }

    // The left button dragged over the picture turns the camera, as the right one does
    // (camera_debug_event); a click that stays put focuses the lens blur there.
    if ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP)
        && e.button.button == SDL_BUTTON_LEFT && e.button.which != SDL_TOUCH_MOUSEID) {
        return left_button_event(e, over_bar);
    }

    return false;
}

// Whether a setting goes into a photo's details: what drew the photo, not how the bar was used
// (the grid is not in the photo, the speed only moves the camera, the slots only fill the rest).
bool in_details(int setting) {
    return kSpecs[setting].kind != Kind::Action && setting != kGrid && setting != kSpeed
           && setting != kFineTurn && setting != kFineSpeed && setting != kView
           && setting != kMyLook && setting != kDetails;
}

// Adds the camera's line to `out`, as last drawn for this start of photo mode.
void add_camera_details(std::string& out) {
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
}

// Adds Ratchet's place, rotation and state to `out`, where the game has him.
void add_hero_details(std::string& out) {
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
}

// Adds each setting that drew the photo to `out`, by its name in photo_mode.ini.
void add_setting_details(std::string& out) {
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
        "photo = {}x{}\n"
        "frame = {}\n",
        build_info::version(),
        build_info::commit(),
        s.game,
        s.level,
        openrac_game_has_level(s.level) ? std::format(" ({})", openrac_game_level_name(s.level))
                                        : std::string(),
        s.tick,
        shown.box_width,
        shown.box_height,
        s.photo.shot_size[0],
        s.photo.shot_size[1],
        s.photo.shot_frame[0] > 0
            ? std::format("{}x{}", s.photo.shot_frame[0], s.photo.shot_frame[1])
            : std::string("window")
    );
    add_camera_details(out);
    out += std::format("focus = {} {}\n", s.photo.focus[0], s.photo.focus[1]);
    add_hero_details(out);
    add_setting_details(out);

    return out;
}

// Keeps what the bar changed this frame: the game's sound off while photo mode steps it or runs it
// slowly, and the details and output choices in the settings file.
void keep_settings() {
    // The game's sound is off while photo mode steps it or runs it slowly: only Live plays it.
    settings::set_quiet(s.photo.on && choice(kTime) != 0);

    // Photo details changed on the bar: kept in the settings file.
    if (const bool details = choice(kDetails) == 1;
        s.photo.on && details != settings::get().photo_metadata) {
        settings::get().photo_metadata = details;
        settings::save();
    }

    // Size, Shape or File type changed on the panel: kept in the settings file.
    if (s.photo.on) {
        keep_output_choices();
    }
}

// Gives up a large photo that never came back after kShotWaitFrames: the world goes back to the
// window's size and the player is told.
void give_up_large_photo() {
    // A large photo that never came back (the frame was not drawn: a minimized window, the
    // menu): the world goes back to the window's size and the player is told.
    if (s.photo.shot_frame[0] > 0 && !g_motion.shoot_armed && !s.photo.shoot
        && ++s.photo.shot_frames > kShotWaitFrames) {
        s.photo.shot_frame = {};
        s.photo.shot_frames = 0;
        s.photo.pending_shot.reset();
        s.photo.details.clear();
        notify(
            {.title = "The large photo could not be taken", .tone = Tone::Error, .seconds = 6.0}
        );
    }
}

// Eases the lens's zoom, roll and depth blur toward what the settings ask; `on` while photo mode
// shows. The depth blur is set at once while the photo is about to be taken.
void ease_lens(bool on) {
    // Another projection keeps the field across, so its lens changes.
    if (g_motion.projection != choice(kProjection)) {
        const float fov = projection_fov(g_motion.projection);

        g_motion.projection = choice(kProjection);
        set_fov(fov);
    }

    ease(g_motion.zoom, s.photo.zoom, kLensRate);
    ease(g_motion.roll, value(kRoll), kLensRate);
    const float depth = on && choice(kBlur) == kDepthBlur ? value(kBlurStrength) : 0.0f;

    // The photo is taken the frame after: the world's blur is as set by then.
    if (g_motion.shoot_armed) {
        g_motion.depth = depth;
    } else {
        ease(g_motion.depth, depth, kLookRate);
    }
}

// Keeps the picture's box for a click's focus, and turns the picture while Z or C is held.
void roll_keys(const Shown& shown) {
    const auto [bx, by, bw, bh] = picture_box(shown);
    s.photo.box_at = ImVec2(bx, by);
    s.photo.box_size = ImVec2(bw, bh);
    const bool* keys = SDL_GetKeyboardState(nullptr);
    const bool typing = ImGui::GetIO().WantTextInput;

    // Z and C held turn the picture.
    if (!typing && (keys[SDL_SCANCODE_Z] || keys[SDL_SCANCODE_C])) {
        const float rate = kRollRate * photo_turn((SDL_GetModState() & SDL_KMOD_CTRL) != 0);

        set_slider(
            kRoll, value(kRoll) + (keys[SDL_SCANCODE_C] ? 1.0f : -1.0f) * rate * frame_seconds()
        );
    }
}

// Takes the photo over two frames: in the first the lens lands, in the second a long exposure
// starts, a large photo goes to the render worker, or the window's photo is asked of draw().
void take_shot(const Shown& shown) {
    // The first frame: the lens lands.
    if (!g_motion.shoot_armed) {
        g_motion.zoom = s.photo.zoom;
        g_motion.roll = value(kRoll);
        g_motion.shoot_armed = true;
        const photo_output::Plan plan = output_plan(shown.box_width, shown.box_height);

        s.photo.shot_size = {plan.width, plan.height};
        s.photo.shot_frame = {plan.frame_width, plan.frame_height};
        return;
    }

    g_motion.shoot_armed = false;
    s.photo.shoot = false;
    g_motion.flash = 1.0f;
    s.photo.details = photo_details(shown);
    const float aspect =
        static_cast<float>(shown.box_width) / static_cast<float>(std::max(shown.box_height, 1));
    const auto [width, height] = s.photo.shot_size;
    // The window's photo: the shape's middle part of the picture, top row first.
    const std::array<int, 4> crop{
        shown.box_x + (shown.box_width - width) / 2,
        shown.window_height - shown.box_y - shown.box_height + (shown.box_height - height) / 2,
        width,
        height,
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
        s.photo.shot_frame = {};
        g_motion.flash = 0.0f;
        return;
    }

    // Larger than the window: the render worker takes it from the next frame, drawn as large
    // (photo_capture.h); draw() writes it once it comes.
    if (s.photo.shot_frame[0] > 0) {
        s.photo.pending_shot =
            PhotoShot{look_now(aspect), s.photo.shot_size, ++s.photo.shot_serial};
        return;
    }

    s.shot_tick = s.tick;
    s.shot_crop = crop;
}

// Eases the bar, the hint, the grid and the flash toward what they should be now, and draws
// them; `on` while photo mode shows.
void draw_overlays(const Shown& shown, bool on) {
    // Everything eases toward what it should be now: the bar in or out, the hint for a few
    // seconds after the bar hides, the grid, the flash.
    const bool hint_wanted =
        on && s.photo.hidden && ImGui::GetTime() - s.photo.hidden_at < kHintSeconds;
    ease(
        g_motion.appear, on && !s.photo.hidden && !photo_gallery_open() ? 1.0f : 0.0f, kAppearRate
    );
    ease(g_motion.hint, hint_wanted ? 1.0f : 0.0f, kAppearRate);
    ease(g_motion.grid, on && choice(kGrid) == 1 ? 1.0f : 0.0f, kUiRate);
    ease(g_motion.flash, 0.0f, kFlashRate);

    // The flash after a photo, fading.
    if (g_motion.flash > 0.0f) {
        draw_flash(shown);
    }

    // The grid fades as it is turned on or off.
    if (g_motion.grid > 0.0f) {
        draw_grid(shown, smooth(g_motion.grid));
    }

    // What Enter saves now, for the panel and the hint.
    const photo_output::Plan plan = output_plan(shown.box_width, shown.box_height);

    // The hint comes up and goes.
    if (g_motion.hint > 0.0f) {
        draw_hint(smooth(g_motion.hint), plan);
    }

    // The panel, while it shows at all; only one that is in place takes presses.
    if (g_motion.appear > 0.002f) {
        draw_panel(smooth(g_motion.appear), on && !s.photo.hidden, plan);

        // A touch screen has no keys to hold for Fine turn or the speed.
        if (hand() == Hand::Touch) {
            draw_fine_button(smooth(g_motion.appear), on && !s.photo.hidden);
            draw_speed_button(smooth(g_motion.appear), on && !s.photo.hidden);
        }
    }
}

// Once a frame while photo mode is on: Z and C roll the picture; the bar, the grid and the hint
// are drawn, except in the frame the photo is taken in.
void photo_mode_frame(const Shown& shown) {
    // The level changed under it (a level select): the pivot is gone, so photo mode ends.
    if (s.photo.on && s.level != s.photo.level) {
        leave_photo_mode();
    }

    const bool on = s.photo.on && !s.menu_open;

    keep_settings();

    // The menu over a long exposure stops it: its frames would be in the photo.
    if (s.photo.exposing && s.menu_open) {
        stop_exposure();
    }

    // A held direction repeats only on a panel that takes keys, with no photo under way.
    repeat_hold(
        on && !s.photo.hidden && !photo_gallery_open() && !s.photo.shoot && !s.photo.exposing
        && !s.photo.pending_shot && s.photo.shot_frame[0] == 0
    );
    give_up_large_photo();
    ease_lens(on);

    // On and in view: the picture's box for a click's focus, and Z and C roll it.
    if (on) {
        roll_keys(shown);
    }

    // The photo: first a frame for the lens to land where it is going (zoom and roll put there
    // at once), then the photo's own frame with nothing of the port's over it; draw() writes the
    // window, cut to the picture and its crop. The shutter flashes after it.
    if (on && s.photo.shoot) {
        take_shot(shown);
        return;
    }

    // A long exposure under way: nothing of the port's over the picture.
    if (s.photo.exposing) {
        return;
    }

    draw_overlays(shown, on);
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
    // Live, Still, off or under the menu: no slow ticks.
    if (!s.photo.on || s.menu_open || choice(kTime) < 2) {
        return std::nullopt;
    }

    constexpr double kTick = 1.0 / 60.0;
    constexpr int kFirstSlow = 2;  // Time's first slow name: Slow 1/4

    return kTick * static_cast<double>(4 << (choice(kTime) - kFirstSlow));
}

bool photo_live() {
    return s.photo.on && !s.menu_open && choice(kTime) == 0;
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

const photo_output::Format& photo_format() {
    return photo_output::format_at(choice(kFormat));
}

bool photo_mode_busy() {
    return s.photo.on || photo_gallery_busy() || g_motion.appear > 0.0f || g_motion.hint > 0.0f
           || g_motion.flash > 0.0f || !renderer::ui::photo_look::neutral(g_motion.look);
}

void photo_mode_look(const Shown& shown) {
    // No picture to draw on.
    if (shown.box_width <= 0 || shown.box_height <= 0) {
        return;
    }

    // The look the settings ask for; none once photo mode is off or under the menu, so the look
    // fades out as it faded in.
    renderer::ui::photo_look::Look target =
        s.photo.on && !s.menu_open
            ? look_now(static_cast<float>(shown.box_width) / static_cast<float>(shown.box_height))
            : renderer::ui::photo_look::Look{};

    target.lens_tangent = unzoomed_tangent() / g_motion.zoom;

    // The photo is the look as set, not part way to it.
    if (s.photo.shoot) {
        g_motion.look = target;
    } else {
        g_motion.look = renderer::ui::photo_look::mix(g_motion.look, target, ease_share(kLookRate));
    }

    // The lens as drawn, which the panorama is bent by; a sized photo has its own (scene_frame.cpp).
    g_motion.look.lens_tangent = target.lens_tangent;

    // Near enough: it lands.
    if (renderer::ui::photo_look::distance(g_motion.look, target) < 1e-3f) {
        g_motion.look = target;
    }

    // Nothing to change.
    if (renderer::ui::photo_look::neutral(g_motion.look)) {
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
            g_motion.look
        );
    });
}

// A finger while photo mode is on, not on the bar: one drags the view round, two pinch the camera
// nearer or further and drag it sideways, up or down. A quick tap with the bar hidden shows it again. True: the finger is photo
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
        // Dragged together, the scene follows; each finger brings half of the way.
        s.photo.pan[0] -= (at.x - before.x) * 0.5f * kPinchUnits;
        s.photo.pan[1] += (at.y - before.y) * 0.5f * kPinchUnits;
    } else {
        s.camera_look_x += (at.x - before.x) * kTouchLook;
        s.camera_look_y += (at.y - before.y) * kTouchLook;
    }

    it->moved = it->moved || std::hypot(at.x - it->start.x, at.y - it->start.y) > dp(10.0f);
    it->at = at;

    return true;
}

}  // namespace openrac::frontend::debug_overlay
