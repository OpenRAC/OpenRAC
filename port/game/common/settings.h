// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The player's settings for a native game: what the port adds to the game's own options (the
// window and the display it is on, the picture's shape and resolution, anti-aliasing and texture
// filtering, how many frames are drawn and whether they wait for the display, how loud). They are
// kept in a small text file, `key = value` a line, beside the memory cards (`--settings FILE`
// names another), read once at start and written whenever one changes.
// docs/port/SETTINGS.md lists every key, and what OpenGOAL and ReRAC offer beside them.
#pragma once

#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "common/hdr.h"
#include "polaris/assets/textures/texture_filter.h"
#include "polaris/core/settings/bloom_settings.h"
#include "polaris/core/settings/cloud_shadow_settings.h"
#include "polaris/core/settings/early_lighting_settings.h"
#include "polaris/core/settings/gtao_settings.h"
#include "polaris/core/settings/motion_blur_settings.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/core/settings/shadow_settings.h"
#include "polaris/core/settings/temporal_settings.h"
#include "polaris/core/settings/volumetric_settings.h"
#include "polaris/features/ui/fps_counter.h"

namespace openrac::scene {
struct DirectionalLightDefaults;
struct LevelData;
}  // namespace openrac::scene

namespace openrac::settings {

// The F2 cycle: hidden, the existing frame counter, or separate CPU/GPU measurements.
using FrameCounter = renderer::ui::fps_counter::Mode;
// The picture's corner the frame counter sits in.
using FrameCounterPlace = renderer::ui::fps_counter::Corner;

// The window. Borderless covers the desktop at the desktop's mode (no exclusive full screen; an
// old file's `fullscreen` reads as borderless).
enum class DisplayMode {
    Windowed,
    Borderless,
    Count,
};

// The picture's shape. The game draws for a 4:3 television; a wider picture shows more of the
// world to the sides (the vertical field of view is the game's), with the 2D layer where it was.
enum class Aspect {
    Standard,   // 4:3, the game's own
    Wide16x10,  // 16:10
    Wide16x9,   // 16:9
    Wide21x9,   // 21:9
    Wide32x9,   // 32:9
    Window,     // whatever the window's shape is (never narrower than 4:3)
    Custom,     // Settings::aspect_custom_x : aspect_custom_y (the file's `aspect_custom`)
    Count,
};

// Where the game's HUD goes in a picture wider than the game's.
enum class Hud {
    Centre,  // where the game put it: inside the 4:3 picture in the middle
    Edges,   // what the game anchors to the screen's left or right goes out to the picture's sides
    Count,
};

// What fills the window around a picture of another shape.
enum class PictureBars {
    Black,
    Blurred,  // the picture itself, blurred and dark (polaris/features/ui/picture_bars.h)
    Count,
};

// Whether a frame waits for the display's refresh.
enum class VSync {
    Off,
    On,
    Adaptive,  // waits, but a late frame is shown at once (it tears) rather than a refresh later
    Count,
};

// How many frames are drawn. The game's tick stays its own (program::tick_rate()): the frames
// between two ticks move the camera, the mobys and their poses from one tick to the next.
enum class FrameRate {
    Original,   // one frame a tick
    Display,    // the display's refresh rate
    Capped,     // Settings::frame_cap frames a second
    Unlimited,  // as many as the machine draws
    Count,
};

// Gameplay field of view bounds and native value, in percent.
inline constexpr int kMinGameplayFov = 80;
inline constexpr int kDefaultGameplayFov = 100;
inline constexpr int kMaxGameplayFov = 120;
inline constexpr int kGameplayFovStep = 5;

// The presets of Enhanced graphics: the options that cost the most, set together. Custom is any
// other mix of them.
enum class EnhancedPreset {
    Classic,    // the game's own light with modern shadows: no bounced light, the cheapest
    Balanced,   // bounced light, fewer rendered pixels and smaller sun maps
    Cinematic,  // bounced light with every effect at its best
    Custom
};
// The presets' names on the options page, in EnhancedPreset's order.
inline constexpr const char* kEnhancedPresetNames[] =
    {"Classic", "Balanced", "Cinematic", "Custom"};

// Where Enhanced graphics start at the Balanced preset: phones, handhelds and Apple Silicon. The
// same effects at a lower cost; players can still pick Cinematic.
#if defined(__ANDROID__) || (defined(__APPLE__) && defined(__aarch64__))
inline constexpr bool kHandheldDefaults = true;
#else
inline constexpr bool kHandheldDefaults = false;
#endif

// The player's changes to one of enhanced rendering's directional lights (the sun or the fill),
// laid over the level's own (resolve()).
struct DirectionalLightSettings {
    // The most the intensity may be, as a factor.
    static constexpr float kMaxIntensity = 8.f;
    // True when azimuth and elevation replace the level's direction.
    bool direction_override = false;
    float azimuth = 0, elevation = 45;  // Light-source angles in degrees, Z up.
    // True when colour and intensity replace the level's; otherwise intensity scales the level's.
    bool colour_override = false;
    std::array<float, 3> colour{1, 1, 1};  // Linear RGB.
    float intensity = 1.f;
    // The reach of the light's shadows, in world units; unset keeps the level's.
    std::optional<float> shadow_distance;

    // Returns the direction the light travels along (away from its source); none without an
    // override of the direction.
    [[nodiscard]] std::optional<std::array<float, 3>> travel_direction() const;

    // Returns the player's colour; none without an override of it.
    [[nodiscard]] std::optional<std::array<float, 3>> direct_colour() const {
        // Without an override the level's colour stands.
        return colour_override ? std::optional{colour} : std::nullopt;
    }

    // Returns the level's light `defaults` with the player's changes laid over them.
    [[nodiscard]] scene::DirectionalLightDefaults resolve(
        const scene::DirectionalLightDefaults& defaults
    ) const;
};

// Returns the level's fill light, with a soft grey light from above for a level that has none.
scene::DirectionalLightDefaults fill_light_defaults(const scene::LevelData& level);

// The player's settings, all of them: what the file holds, plus a few the session sets and never
// saves. The program keeps one, get().
struct Settings {
    // Windowed or borderless.
    DisplayMode display_mode = DisplayMode::Windowed;
    int monitor = 0;       // 0: the display the window is on; n: the nth display, counted from 1
    int window_width = 0;  // the window's size when last windowed; 0 x 0: the port's default
    int window_height = 0;
    // The picture's shape.
    Aspect aspect = Aspect::Standard;
    // Aspect::Custom's width and height, 16:9 until the player sets them.
    int aspect_custom_x = 16;
    int aspect_custom_y = 9;
    // Where the HUD goes in a wide picture.
    Hud hud = Hud::Edges;
    PictureBars picture_bars = PictureBars::Black;
    int gameplay_fov =
        kDefaultGameplayFov;  // Vertical field of view as a percentage of the gameplay camera.
    int render_scale = 100;   // the frame's resolution, as a percentage of the window's picture
    int msaa = 4;             // samples a pixel: 1 (off), 2, 4, 8, 16
    // Online menus can show a map while the lobby runs. Phones keep the flat picture.
#if defined(__ANDROID__)
    bool live_map_backdrop = false;
#else
    bool live_map_backdrop = true;
#endif
    // Ambient occlusion's tuning, used while gtao is on.
    renderer::GtaoSettings gtao_settings;
    // Enhanced rendering at all (port/polaris/enhanced; the launcher's Mods entry): read at start, Vulkan
    // only. Off, nothing of it is made and the game draws as a build without it.
    bool enhanced_rendering = false;
    bool enhanced_graphics = true;  // F4 within it; retains individual feature preferences
    // Bounced light from the baked probes. Off keeps the game's own light (the Classic preset).
    bool bounced_light = true;
    // Reflections from the baked captures (the Cinematic preset). Off keeps the game's own chrome.
    bool reflection_probes = !kHandheldDefaults;
    // Enhanced water with waves and ripples. Off keeps the game's own water (the Classic preset).
    bool modern_water = true;
    std::optional<renderer::CloudShadowSettings> cloud_shadow_override;  // Session tuning.
    bool enhanced_shadows = true;  // cascades and Ratchet map; off restores original shadows
    // The enhanced shadows' quality, a step lower on handhelds where they cost more.
    renderer::ShadowQuality shadow_quality =
        kHandheldDefaults ? renderer::ShadowQuality::Medium : renderer::ShadowQuality::High;
    // The enhanced shadows' edge filter, early lighting's quality and volumetric light's quality.
    renderer::ShadowFilter shadow_filter = renderer::ShadowFilter::Soft;
    renderer::EarlyLightingQuality early_lighting_quality = renderer::EarlyLightingQuality::Normal;
    renderer::VolumetricQuality volumetric_quality = renderer::VolumetricQuality::Off;

    // The light enhanced rendering puts at each nanotech cluster (GameState::nanotech_orbs): on or
    // off, its linear RGB colour, its brightness and its range. The numbers are the port's look.
    struct NanotechLight {
        bool enabled = true;
        std::array<float, 3> colour{0.15f, 0.55f, 1.0f};
        float brightness = 1.20f;
        float range = 2.22f;
    } nanotech_light;

    // The menu puts Off before the renderer's quality levels.
    [[nodiscard]] int shadow_quality_choice() const {
        return enhanced_shadows ? static_cast<int>(shadow_quality) + 1 : 0;
    }

    // Sets the shadows from the menu's choice, 0 for Off, else a quality level plus one.
    void set_shadow_quality_choice(int choice) {
        enhanced_shadows = choice > 0;

        // Off keeps the last quality, so turning shadows on again restores it.
        if (enhanced_shadows) {
            shadow_quality = static_cast<renderer::ShadowQuality>(choice - 1);
        }
    }

    // A texture pack from <data>/texture_packs/<game id>/ (docs/port/TEXTURE_PACKS.md); takes
    // effect at the next start.
    bool texture_pack = true;
    // The player's own pack in that folder; off leaves only the PCSX2 pack and mods.
    bool own_texture_pack = true;
    // A PCSX2 pack's pictures are read on another thread (the original shows until then), and
    // optionally the whole pack at the start. Both take effect at the next start.
    bool pcsx2_pack_background = true;
    bool pcsx2_pack_precache = false;
    bool probe_spheres = false;          // diagnostic placement/fade overlay
    bool invalid_probe_slots = false;    // Session-only placement diagnostics.
    std::optional<bool> probe_coverage;  // Session override of the launch-time view.
    bool medial_axis_debug = false;      // Baked centre paths and junctions.
    bool ceiling_area_lights = false;    // Baked source rectangles and emitting-direction arrows.
    bool environment_probe_debug =
        false;  // Baked reflection capture positions and influence boxes.
    // Bounce light's strength as a factor, 0 to 5.
    float probe_gi_multiplier = 1.0f;
    // Transparent meshes draw their back faces before their front ones.
    bool transparent_back_faces_first = false;
    // The settings sweep's experiments alone (debug/capture.cpp); never saved.
    bool sweep_rim_light_off = false;
    bool sweep_probe_lighting_off = false;
    bool sweep_translucent_off = false;
    bool sweep_translucent_unlit = false;
    bool sweep_translucent_full = false;
    bool sweep_moby_blended_off = false;
    bool sweep_one_triangle = false;
    float probe_normal_bias = 0.5f;  // receiver offsets in world units
    float probe_view_bias = 0.5f;
    // The player's changes to the level's sun and fill lights.
    DirectionalLightSettings sun_light, fill_light;
    std::optional<bool> fill_light_override;  // Session override of the level profile.
    // The session's shadow cascades for the sun and the fill; unset uses the defaults.
    std::optional<renderer::DirectionalShadowCascades> shadow_cascade_override;

    // Returns whether the fill light is on: the session's override, else `level_default`.
    [[nodiscard]] bool fill_light_enabled(bool level_default) const {
        return fill_light_override.value_or(level_default);
    }

    // Returns the shadow cascades to draw; `level_fill` is whether the level has a fill light.
    [[nodiscard]] renderer::DirectionalShadowCascades shadow_cascades(
        const scene::LevelData* level
    ) const;
    // Returns the sun and fill lights as drawn in `level`, as JSON a level profile can hold.
    [[nodiscard]] std::string directional_lights_json(const scene::LevelData& level) const;
    // Restore this window's preferences without changing general graphics/audio or startup
    // enablement.
    void reset_enhanced();
    // Sets the options a preset covers (upscaling, shadow quality and filtering, occlusion
    // quality, motion blur, texture upscaling, effects detail, bounced light, colour correction,
    // draw distance)
    // and leaves the rest alone; Custom changes nothing.
    void apply_enhanced_preset(EnhancedPreset preset);
    // The preset those options match now, or Custom.
    [[nodiscard]] EnhancedPreset enhanced_preset() const;
    bool gtao = true;  // ground-truth ambient occlusion when enhanced rendering is enabled

    // Returns the menu's choice for ambient occlusion: Off first, then the quality levels.
    [[nodiscard]] int occlusion_quality_choice() const {
        return gtao ? static_cast<int>(gtao_settings.quality) + 1 : 0;
    }

    // Sets ambient occlusion from the menu's choice, 0 for Off, else a quality level plus one.
    void set_occlusion_quality_choice(int choice) {
        gtao = choice > 0;

        // Off keeps the last quality, so turning occlusion on again restores it.
        if (gtao) {
            gtao_settings.quality = static_cast<renderer::GtaoQuality>(choice - 1);
        }
    }

    renderer::TemporalQuality temporal_quality =  // Enhanced Vulkan only.
        kHandheldDefaults ? renderer::TemporalQuality::Balanced
                          : renderer::TemporalQuality::Quality;
    // Bloom's tuning.
    renderer::BloomSettings bloom;
    bool agx_preview = true;      // SDR-only AgX colour treatment experiment.
    float agx_exposure = 0.25f;   // Base exposure in stops, before AgX.
    float agx_brightness = 0.5f;  // 0..1 adds -0.8..+0.8 EV; midpoint is neutral.

    // Returns the exposure in stops with the brightness added: 0.5 adds nothing, each end 0.8.
    [[nodiscard]] float adjusted_agx_exposure() const {
        return agx_exposure + (agx_brightness - .5f) * 1.6f;
    }

    bool motion_blur = true;  // Motion relative to the tracking focus.
    // Motion blur's tuning.
    renderer::MotionBlurSettings motion_blur_settings;
    float lily_momentum = .25f;  // Tilt response time in seconds; zero follows waves immediately.
    float motion_blur_strength = 0.5f;  // Exposure strength in [0, 1].
    float temporal_sharpness = 0.2f;    // AMD RCAS strength in [0, 1].
    // How textures are filtered when drawn.
    renderer::TextureFilter texture_filter = renderer::TextureFilter::EdgeAware;
    // Effects detail allows more approximate rendering at Medium and Low.
    renderer::render_opt::EffectsDetail effects_detail =
        kHandheldDefaults ? renderer::render_opt::EffectsDetail::Medium
                          : renderer::render_opt::EffectsDetail::High;

    // Keep the player's choice while Low effects detail saves the extra map's memory.
    [[nodiscard]] bool show_map_backdrop() const {
#if defined(__ANDROID__)
        return false;
#else
        return live_map_backdrop && effects_detail != renderer::render_opt::EffectsDetail::Low;
#endif
    }

    int anisotropy = 0;  // 0: mode default; otherwise 1 (off), 2, 4, 8, 16
    // Draw distance: how far the game's own culls reach, in percent of the game's (100, Original:
    // each moby's, tie's and shrub's own distance, at most the level's caps; 400 the default); 0
    // Unlimited, no distance limit. What the game hides by its visibility mask or a bit of its
    // records stays hidden at any setting. Applied to the mobys, ties and shrubs of every game and
    // to Going Commando's terrain (rac1's ties and shrubs: scene::LevelScene::choose_scenery).
    int draw_distance = 400;

    // The draw distance's factor: 1 at Original, 0 Unlimited.
    [[nodiscard]] float draw_distance_scale() const {
        return static_cast<float>(draw_distance) / 100.0f;
    }

    // Original: the game's own distances, with its fades and billboards.
    [[nodiscard]] bool original_draw_distance() const { return draw_distance == 100; }

    // Active distance: what the far mobys the game leaves asleep do in the picture. The game runs
    // a moby only near the camera, as on the console, at any setting (its drawn flag +0x31 is game
    // logic). Match (the default) animates the sleeping ones the window draws farther away, in the
    // picture only (frontend/sleeping_mobys.h); Original draws them standing in their spawn pose.
    bool original_active_distance = false;

    // Returns the anisotropic samples to use: the player's, else 4 with `enhanced` rendering, 1
    // without.
    [[nodiscard]] int anisotropy_samples(bool enhanced) const {
        // 0 means the mode's default.
        if (anisotropy != 0) {
            return anisotropy;
        }

        // The mode's default: 4 with enhanced rendering, 1 without.
        return enhanced ? 4 : 1;
    }

    // HDR output (common/hdr.h, docs/port/HDR.md), off by default: the picture goes to the screen
    // as it always did. On (with the Vulkan renderer, or Metal on macOS), the same picture is shown
    // on an HDR screen with the game's white at paper white. From off, it takes effect at the next
    // start (at once on Metal).
    hdr::Mode hdr = hdr::Mode::Off;
    int hdr_paper_white = 0;  // nits of the game's white; 0: the system's SDR white, else 203
    int hdr_peak = 0;         // nits the screen is told it may show; 0: the display's, else 1000
    // How light above white looks, in percent (hdr::Look). The defaults are the plain HDR look.
    int hdr_highlights = 100;  // light above white: 0 as in SDR
    int hdr_sdr_hue = 0;       // take the SDR hue
    int hdr_sdr_chroma = 0;    // take the SDR saturation
    int hdr_blowout = 0;       // the brightest light fades to white

    // The menu's size in percent of the one fitted to the screen (debug/ui_scale.h): 100 is Auto.
    int menu_size = 100;

    // Whether a frame waits for the display, and how many frames are drawn.
    VSync vsync = VSync::On;
    FrameRate frame_rate = FrameRate::Display;
    int frame_cap = 60;                         // FrameRate::Capped's frames a second
    FrameCounter show_fps = FrameCounter::Off;  // Counter mode in the picture's corner.
    // The frame counter's corner.
    FrameCounterPlace fps_place = FrameCounterPlace::TopLeft;
    // The Vulkan device records GPU breadcrumbs, where the driver has them, for fault reports.
    bool gpu_breadcrumbs = true;
    // The key that opens and closes the menu, by its place on the keyboard: an SDL scancode name
    // ("`", the key under Escape; "F4", "M"), or "Alt" (either Alt pressed and let go by itself).
    std::string menu_bar_key = "`";
    // The key that shows and hides the texture pack: an SDL scancode name, with "Ctrl+" before it
    // when Ctrl is held ("Ctrl+F2").
    std::string texture_pack_key = "Ctrl+F2";
    // The controller button that does the same (settings.ini's menu_button): "start+back", Start
    // and Select pressed together, which the game never sees (platform/menu_chord.h); an SDL
    // gamepad button name ("paddle1", the Steam Controller's R4; "misc1"); or "none".
    std::string menu_bar_button = "start+back";
    bool mute_unfocused = false;  // silence while another window has the keyboard
    // Photo mode writes how each photo was made into its PNG (docs/port/PHOTO_MODE.md).
    bool photo_metadata = true;
    // Photo mode's photo, by the names on its panel: size, shape and file type.
    std::string photo_size = "Window";
    std::string photo_shape = "Picture";
    std::string photo_file = "PNG";
    bool skip_cutscenes =
        true;  // Start skips an in-game cutscene (without the game's L1 L2 R1 R2 hold)
    // Cutscenes use the whole of a wide picture. Off, they keep the frame they were made for: 4:3
    // in Ratchet & Clank, 16:9 in the later games (docs/port/WIDE_SCENES.md).
    bool expanded_cutscenes = false;
    // Lower input latency, off by default (the timing players know). Reads the pad again right
    // before each tick (frontend.h refresh_pads), and turns the camera in the frames between ticks
    // with the right stick as it is now (frontend/camera_latch.h, the picture only). The game's
    // ticks and logic are unchanged.
    bool responsive_controls = false;
    // Low-latency frames, off by default (only when frames are shown, never the game's ticks):
    // frames between ticks are not held half a tick back, and fewer finished frames queue for the
    // display. On Vulkan a frame between ticks starts (reads the time and input) as late as it can
    // while still being queued the moment the GPU is free, so the frame rate stays the same.
    bool low_latency_frames = false;
    int volume = 100;  // of everything the port plays, 0 (nothing at all) to 100 (as mixed)
    // The on-screen pad (platform/touch_pad.h): its controls' size and the camera's speed, in
    // percent of the pad's own, and where the player moved its groups (TouchPad::layout()).
    int touch_scale = 75;
    // Its buttons: 0 the game's actions as icons, changing with what the game is doing (the Arc
    // style, game/common/frontend/touch_controls.h), 1 the DualShock's (Classic).
    int touch_style = 0;
    // The on-screen pad's camera speed in percent, and where the player moved its groups.
    int touch_camera = 100;
    std::string touch_layout;
    bool verbose_log =
        false;  // the detailed log (as OPENRAC_LOG=verbose): level loads, pad changes, callers
    // Options the game keeps in its own memory, which a console forgets at power off (keys
    // game_*; game_host.h, openrac_game_option): the port remembers them between runs.
    std::map<std::string, int, std::less<>> game_options;
    // Empty slots use the game's localized quick messages.
    std::array<std::string, 8> quick_phrases;
    // What the player bound each pad button to (keys bind_*, values as platform/bindings.h names
    // them: "Space,PadSouth"). Kept as the file wrote them, so this file needs nothing of SDL;
    // platform::set_bindings reads the names. A button with no binding keeps the port's default.
    std::map<std::string, std::string, std::less<>> bindings;
    // The built-in keyboard and mouse's settings (docs/port/KEYBOARD_MOUSE.md): each key kbm_<its
    // key> of the mod's manifest, kept here without the prefix as the file wrote it, for the mod
    // loader to check (mods::Host::built_in_settings).
    std::map<std::string, std::string> keyboard_mouse;
};

// The settings file's prefix of the built-in keyboard and mouse's keys.
inline constexpr std::string_view kKeyboardMousePrefix = "kbm_";

// The settings in use.
Settings& get();

// Reads `file` (missing or unreadable: the defaults) and remembers it for save().
void load(const std::filesystem::path& file);

// A first start, the file load() read having no display_mode (nor the older fullscreen key): the
// game covers the screen (borderless) instead of opening a window. A file with either key keeps
// what it says, so a player's own setup never changes. `scripted` (a hidden window, an offscreen
// video driver: checks and tools) keeps the window. Returns whether the mode changed.
bool first_start_display(bool scripted);

// True for a GPU too weak for the port's default picture (multisampling 4x, four times the draw
// distance): phone GPUs (Adreno below 640, Mali-G below G71's line, Mali-T and Mali-400, PowerVR)
// and desktop ones (Intel HD, UHD and Iris, AMD's older integrated Radeon, NVIDIA's GeForce MX and
// GT). `renderer` is the graphics card's name ("Adreno (TM) 610", "Intel(R) UHD Graphics 620").
bool low_end_gpu(std::string_view renderer);

// A start on a low-end GPU (low_end_gpu): the keys the file load() read does not name draw as the
// console does, without multisampling (msaa 1) and at the game's own draw distance (Original). A
// file that names them keeps them, and `scripted` (checks and tools) changes nothing. Returns
// whether a setting changed.
bool first_start_graphics(std::string_view renderer, bool scripted);

// The settings in one line, for the log and its header.
std::string summary();

// The settings that change the picture, one `key = value` line each, as the settings file writes
// them. Photo mode puts them in each photo.
std::string picture_lines();

// Writes the settings to the file load() was given; nothing without one.
void save();
// Bracket the Enhanced developer window's edits. These are temporary, even when another control
// saves the player's ordinary settings. End returns true whenever any developer field changed.
// Returns the player settings underneath the current level's temporary edits.
Settings enhanced_developer_defaults();
void begin_enhanced_developer_edit();
bool end_enhanced_developer_edit();
// Restores the player's settings when the current level session ends.
bool reset_enhanced_developer_edits();
// The keyboard and mouse's lines (kbm_*) read again when another program (the launcher) changed
// the file since the port last read or wrote it: true when they changed.
bool reread_keyboard_mouse();

// Sets the volume (held to 0..100). output_gain() is it as a factor, for the sound's own thread;
// set_muted(true) holds the factor at 0 whatever the volume is (the window lost the keyboard).
void set_volume(int volume);

// HDR output's mode by its file name ("off", "on"), as OPENRAC_HDR asks for it over the file's:
// false, with nothing changed, for another word.
bool set_hdr_mode(std::string_view name);
// Holds output_gain() at 0 while `muted`, whatever the volume is.
void set_muted(bool muted);
// Holds output_gain() at 0 too while `quiet`, for a reason apart from set_muted's: photo mode runs
// the game's ticks one by one or slowly, and their sound would only stutter.
void set_quiet(bool quiet);
// Returns the volume as a gain factor, 0 while muted or quiet; read by the sound's thread.
float output_gain();

// The start of every key of Settings::game_options in the file.
inline constexpr std::string_view kGameOptionPrefix = "game_";

// The prefix of a key that binds a pad button (platform/bindings.h names the values).
inline constexpr std::string_view kBindPrefix = "bind_";

// Returns the game's option `key` (`game_` and a name, one of Settings::game_options), or
// `fallback` while none is remembered. openrac_game_option's body (program/game_host.cpp).
int game_option(std::string_view key, int fallback);

// Remembers `value` for the game's option `key` (one starting with kGameOptionPrefix) and writes
// the file when the value changed. openrac_game_set_option's body (program/game_host.cpp).
void set_game_option(std::string_view key, int value);

// Width over height of the picture for a window of that size.
float aspect_ratio(const Settings& settings, int window_width, int window_height);

// The frame caps the options page offers, in frames a second, and the ones a file may hold.
inline constexpr int kFrameCaps[] = {30, 60, 75, 90, 120, 144, 165, 240, 360};
inline constexpr int kFrameCapMin = 20;
inline constexpr int kFrameCapMax = 1000;

// The menu's sizes the menu offers, in percent of Auto (100), and the range a file may hold.
inline constexpr int kMenuSizes[] = {60, 70, 80, 90, 100, 110, 125, 150, 175, 200};
inline constexpr int kMenuSizeMin = 50;
inline constexpr int kMenuSizeMax = 250;

// The render scales, sample counts and anisotropies the options page offers.
inline constexpr int kRenderScales[] = {50, 75, 100, 125, 150, 200};
inline constexpr int kSampleCounts[] = {1, 2, 4, 8, 16};
inline constexpr int kAnisotropies[] = {1, 2, 4, 8, 16};
// Draw distance's steps, in percent of the game's; 0 is Unlimited, the last.
inline constexpr int kDrawDistances[] = {100, 150, 200, 400, 0};  // 400 the default

// What the drawer offers for the on-screen pad's size and camera speed, in percent; a file may
// hold any whole number between the first and the last.
inline constexpr int kTouchScales[] = {50, 60, 70, 75, 80, 90, 100, 110, 125, 150};
inline constexpr int kTouchCameraSpeeds[] = {25, 50, 75, 100, 125, 150, 200, 250, 300};

// The value `by` (-1 or 1) steps to from `now` in a list held in order: a value between two of the
// list's (a file's) steps to the nearer one that way, and the list's ends go no further.
int step_listed(std::span<const int> list, int now, int by);

// Advances the frame counter by `by` modes, wrapping in either direction.
void step_frame_counter(int by);

// What the options page shows for a value.
const char* name(FrameCounter mode);
const char* name(FrameCounterPlace place);
const char* name(DisplayMode mode);
const char* name(Aspect aspect);
const char* name(Hud hud);
const char* name(VSync vsync);
const char* name(renderer::TextureFilter filter);
// Returns what the options page shows for the frame rate: the cap's number when capped.
std::string frame_rate_name(const Settings& settings);

}  // namespace openrac::settings
