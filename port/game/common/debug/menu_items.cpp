// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What each of the menu's entries (menu_catalog.h) shows and does, and the entries drawn as rows
// (debug/menu_ui.h). Both menus draw them through here, so an entry behaves the same in each.
//
// An entry's `case` is required in both switches below: a missing one does not compile.

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <imgui.h>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>

#include "common/log.h"
#include "common/slow_cpu.h"
#include "debug/menu_ui.h"
#include "enhanced/fsr3/fsr3.h"
#include "frontend.h"
#include "game/common/frontend/active_input.h"
#include "mod_touch.h"
#include "mods.h"
#include "options_menu.h"
#include "renderer/gl/gl.h"
#include "renderer/textures/pcsx2_pack.h"
#include "renderer/textures/texture_pack.h"
#include "renderer/ui/menu_icons.h"
#include "settings.h"

#pragma clang diagnostic error "-Wswitch"

namespace openrac::frontend::debug_overlay {

namespace {

using menu::Id;

// What an entry shows now.
struct Item {
    bool shown = true;      // false: the entry is left out
    bool enabled = true;    // false: drawn greyed out, takes no press
    std::string label;      // empty: the catalog's
    bool on = false;        // a switch
    bool selected = false;  // an action whose settings match
    std::string value;      // a choice's value, a note's line
    bool can_lower = true;  // a choice: whether it can be moved back and on
    bool can_raise = true;
};

// Returns the preset of the Enhanced preset entry `id`: the three entries follow EnhancedLow in the
// preset's order.
settings::EnhancedPreset enhanced_preset(Id id) {
    return static_cast<settings::EnhancedPreset>(
        static_cast<int>(id) - static_cast<int>(Id::EnhancedLow)
    );
}

// True when the program was built with the enhanced renderer (OPENRAC_ENHANCED_RENDERING).
constexpr bool kEnhancedBuilt =
#if defined(OPENRAC_ENHANCED_RENDERING) && OPENRAC_ENHANCED_RENDERING
    true;
#else
    false;
#endif

// What a setting changed outside change_setting needs: saved, and marked for the window to apply.
void changed() {
    settings::save();
    s.settings_changed = true;
}

// Whether the enhanced graphics' own rows can be used now: built, started with Vulkan, the level's
// lighting prepared.
bool enhanced_ready() {
    return kEnhancedBuilt && gl::enhanced_rendering_enabled() && gl::enhanced_rendering_available()
           && enhanced_graphics_available();
}

// Its rows past the main switch: with it on.
bool enhanced_on() {
    return enhanced_ready() && settings::get().enhanced_graphics;
}

// A value in steps of `step` within [lo, hi], as a percentage.
std::string percent(float v) {
    return std::format("{:.0f}%", v * 100.0f);
}

// Returns `v` moved `by` steps of `step`, rounded to a whole step and kept within [lo, hi].
float stepped(float v, float step, int by, float lo, float hi) {
    return std::clamp(std::round((v + step * static_cast<float>(by)) / step) * step, lo, hi);
}

// The freecam's fly speeds, in the game's units a second (its slider's range, 1 to 200).
constexpr std::array<float, 13> kFlySpeeds = {1, 2, 5, 10, 15, 20, 30, 40, 50, 75, 100, 150, 200};

// Returns the index of the fly speed nearest `speed`.
int fly_speed_index(float speed) {
    int best = 0;

    // The nearest of the listed speeds; a tie keeps the slower one.
    for (int i = 1; i < static_cast<int>(kFlySpeeds.size()); ++i) {
        // A speed nearer than the best so far takes its place.
        if (std::abs(kFlySpeeds[i] - speed) < std::abs(kFlySpeeds[best] - speed)) {
            best = i;
        }
    }

    return best;
}

// Steps for the freecam's return time, face distance and face height.
constexpr float kReturnStep = .5f;
constexpr float kFaceDistanceStep = .5f;
constexpr float kFaceHeightStep = .25f;

// The names of the culling inspection's targets: the main camera and the four shadow cascades.
constexpr std::array<const char*, 5> kInspectNames =
    {"Main camera", "Shadow cascade 1", "Shadow cascade 2", "Shadow cascade 3", "Shadow cascade 4"};

// HDR's paper whites: 0 is the system's SDR white.
constexpr std::array<int, 13> kWhites =
    {0, 80, 100, 120, 160, 203, 250, 300, 400, 500, 600, 800, hdr::kPaperWhiteMax};
// HDR's peaks: 0 is the display's. Up to PQ's 10000 nits, what the brightest screens are sold at.
constexpr std::array<int, 13> kPeaks =
    {0, 400, 600, 800, 1000, 1400, 2000, 2500, 3000, 4000, 5000, 6000, hdr::kPeakMax};

// The step of `steps` at `value`, or the first above it (a value the file set between steps).
template <std::size_t N>
int step_index(const std::array<int, N>& steps, int value) {
    int at = 0;

    // The first step at or above `value`, or the last one.
    while (at < static_cast<int>(N) - 1 && steps[at] < value) {
        ++at;
    }

    return at;
}

// A slider's setting and its range in percent.
struct Slider {
    int* value;   // the setting in settings::get()
    int minimum;  // the lowest value, in percent
    int maximum;  // the highest
    int step;     // one step of an arrow or a key
};

// The HDR look's slider step. The settings file takes any percent.
constexpr int kHdrLookStep = 5;

// Returns the setting and range of the slider entry `id`; any other entry gets the field of view's.
Slider slider_of(Id id) {
    settings::Settings& set = settings::get();

    // The HDR look's sliders run 0 to 100 %; the field of view has its own range.
    switch (id) {
        case Id::HdrHighlights:
            return {&set.hdr_highlights, 0, 100, kHdrLookStep};
        case Id::HdrSdrHue:
            return {&set.hdr_sdr_hue, 0, 100, kHdrLookStep};
        case Id::HdrSdrChroma:
            return {&set.hdr_sdr_chroma, 0, 100, kHdrLookStep};
        case Id::HdrBlowout:
            return {&set.hdr_blowout, 0, 100, kHdrLookStep};
        case Id::GameplayFov:
        default:
            return {
                &set.gameplay_fov,
                settings::kMinGameplayFov,
                settings::kMaxGameplayFov,
                settings::kGameplayFovStep
            };
    }
}

// Returns the step of kWhites at the paper white set now.
int white_index() {
    return step_index(kWhites, settings::get().hdr_paper_white);
}

// Returns the step of kPeaks at the peak set now.
int peak_index() {
    return step_index(kPeaks, settings::get().hdr_peak);
}

// The menu sizes the Menu size choice steps through, in percent.
constexpr auto kSizes = std::to_array(settings::kMenuSizes);

// Returns the step of kSizes at the menu size set now.
int size_index() {
    return step_index(kSizes, settings::get().menu_size);
}

// An options row (options_menu.h) as a choice.
Item row_choice(int row) {
    Item item;

    item.value = options_menu::value(row);
    return item;
}

// Why the enhanced graphics cannot be changed now, or nothing when they can.
const char* enhanced_reason() {
    // A build without the enhanced renderer has no reason to give: its rows are not shown at all.
    if (!kEnhancedBuilt) {
        return nullptr;
    }

    // Switched off in the launcher's Mods page.
    if (!gl::enhanced_rendering_enabled()) {
        return "Off. Switch it on under Mods in the launcher: bounced light, modern shadows and "
               "ambient occlusion, from the game's next start.";
    }

    // Started with OpenGL, which has no enhanced renderer.
    if (!gl::enhanced_rendering_available()) {
        return "It needs the Vulkan renderer, and this run draws with OpenGL. Vulkan 1.3 could not "
               "start on this device or driver.";
    }

    // The level's lighting has not been baked by the launcher yet.
    if (!enhanced_graphics_available()) {
        return "This level's lighting is not prepared yet. In the launcher, Mods, Enhanced "
               "graphics "
               "prepares it from your levels; the game shows the original lighting until then.";
    }

    return nullptr;
}

// Returns whether the game's window fills the screen now.
bool window_full_screen() {
    return s.window != nullptr && (SDL_GetWindowFlags(s.window) & SDL_WINDOW_FULLSCREEN) != 0;
}

// Returns what entry `id` shows now on `where` (menu::Where), before the mods have their say.
Item own_item(Id id, std::uint8_t where) {
    using namespace options_menu;
    settings::Settings& set = settings::get();
    Item it;

    // One case an entry; an entry with nothing of its own to show returns the default Item.
    switch (id) {
        // ---- Graphics ----
        case Id::FullScreen:
            it.on = window_full_screen();
            return it;
        case Id::DisplayMode:
            return row_choice(kDisplayMode);
        case Id::Monitor:
            return row_choice(kMonitor);
        case Id::MenuSize: {
            const int at = size_index();
            // 100 % is Auto: the size follows the screen.
            it.value =
                set.menu_size == 100 ? std::string("Auto") : std::format("{}%", set.menu_size);
            it.can_lower = at > 0;
            it.can_raise = at < static_cast<int>(kSizes.size()) - 1;
            return it;
        }
        case Id::Picture:
            it = row_choice(kAspect);

            // A phone has no window, so the window's shape is named Fill screen there.
            if (where == menu::kTouch && set.aspect == settings::Aspect::Window) {
                it.value = "Fill screen";  // a window's shape, said as a phone's
            }

            return it;
        case Id::GameplayFov:
            return it;
        case Id::Hud:
            it = row_choice(kHud);
            it.shown = set.aspect != settings::Aspect::Standard;
            return it;
        case Id::RenderScale:
            return row_choice(kRenderScale);
        case Id::Msaa:
            return row_choice(kMsaa);
        case Id::Anisotropy:
            return row_choice(kAnisotropy);
        case Id::DrawDistance:
            return row_choice(kDrawDistance);
        case Id::ActiveDistance:
            return row_choice(kActiveDistance);
        case Id::FrameRate:
            return row_choice(kFrameRate);
        case Id::FrameCap:
            it = row_choice(kFrameCap);
            it.shown = set.frame_rate == settings::FrameRate::Capped;
            it.can_lower = set.frame_cap > settings::kFrameCapMin;
            it.can_raise = set.frame_cap < settings::kFrameCapMax;
            return it;
        case Id::VSync:
            return row_choice(kVSync);
        case Id::FrameCounter:
            it.value = settings::name(set.show_fps);
            return it;
        case Id::FrameCounterPlace:
            it.value = settings::name(set.fps_place);
            it.shown = set.show_fps != settings::FrameCounter::Off;
            return it;
        case Id::Hdr:
            it.value = hdr::kModeNames[static_cast<int>(set.hdr)];
            return it;
        case Id::HdrPaperWhite: {
            it.shown = set.hdr != hdr::Mode::Off;
            const int at = white_index();
            it.value = set.hdr_paper_white == 0 ? std::string("System")
                                                : std::format("{} nits", set.hdr_paper_white);
            it.can_lower = at > 0;
            it.can_raise = at < static_cast<int>(kWhites.size()) - 1;
            return it;
        }
        case Id::HdrPeak: {
            it.shown = set.hdr != hdr::Mode::Off;
            const int at = peak_index();
            it.value =
                set.hdr_peak == 0 ? std::string("Display") : std::format("{} nits", set.hdr_peak);
            it.can_lower = at > 0;
            it.can_raise = at < static_cast<int>(kPeaks.size()) - 1;
            return it;
        }
        case Id::HdrHighlights:
        case Id::HdrSdrHue:
        case Id::HdrSdrChroma:
        case Id::HdrBlowout:
            it.shown = set.hdr != hdr::Mode::Off;
            return it;
        case Id::HdrStatus:
            it.shown = set.hdr != hdr::Mode::Off;
            it.value = frontend::hdr_status();
            return it;
        case Id::LowLatency:
            it.on = set.low_latency_frames;
            return it;
        case Id::ResponsiveControls:
            it.on = set.responsive_controls;
            return it;
        case Id::GpuBreadcrumbs:
            it.shown = gl::is_vulkan();
            it.on = set.gpu_breadcrumbs;
            return it;

        // ---- Enhanced ----
        case Id::EnhancedStatus: {
            const char* reason = enhanced_reason();
            it.shown = reason != nullptr;
            it.value = reason != nullptr ? reason : "";
            return it;
        }
        case Id::EnhancedGraphics:
            it.shown = enhanced_ready();
            it.on = set.enhanced_graphics;
            return it;
        case Id::ShadowFilter: {
            it.shown = enhanced_on() && set.enhanced_shadows;
            const int filter = static_cast<int>(set.shadow_filter);
            it.value = renderer::kShadowFilterNames[filter];
            it.can_lower = filter > 0;
            it.can_raise = filter < static_cast<int>(renderer::ShadowFilter::Count) - 1;
            return it;
        }
        case Id::EnhancedLow:
        case Id::EnhancedMedium:
        case Id::EnhancedHigh: {
            const auto preset = enhanced_preset(id);
            it.shown = enhanced_on();
            it.selected = set.enhanced_preset() == preset;
            return it;
        }
        case Id::ShadowQuality: {
            it.shown = enhanced_on();
            const int quality = set.shadow_quality_choice();
            it.value = quality == 0 ? "Off" : renderer::kShadowQualityNames[quality - 1];
            it.can_lower = quality > 0;
            it.can_raise = quality < static_cast<int>(renderer::ShadowQuality::Count);
            return it;
        }
        case Id::OcclusionQuality: {
            it.shown = enhanced_on();
            const int quality = set.occlusion_quality_choice();
            constexpr const char* names[] = {"Off", "Low", "Performance", "Quality"};
            it.value = names[quality];
            it.can_lower = quality > 0;
            it.can_raise = quality < static_cast<int>(renderer::GtaoQuality::Quality) + 1;
            return it;
        }
        // The hierarchy is relevant only while enhanced ambient occlusion is enabled.
        case Id::OcclusionHiZ:
            it.shown = enhanced_on();
            it.enabled = set.gtao;
            it.on = set.gtao_settings.hi_z;
            return it;
        case Id::TextureUpscaling: {
            it.shown = enhanced_on();
            const int filter = static_cast<int>(set.texture_filter);
            it.value = settings::name(set.texture_filter);
            it.can_lower = filter > 0;
            it.can_raise = filter < static_cast<int>(renderer::TextureFilter::Count) - 1;
            return it;
        }
        case Id::EffectsDetail: {
            it.shown = enhanced_on();
            constexpr const char* kNames[] = {"Low", "Medium", "High"};
            const int detail = static_cast<int>(set.effects_detail);
            it.value = kNames[detail];
            it.can_lower = detail > 0;
            // Effects detail has three steps: Low, Medium and High.
            it.can_raise = detail < 2;
            return it;
        }
        case Id::EarlyLightingQuality: {
            it.shown = enhanced_on();
            const bool high = set.early_lighting_quality == renderer::EarlyLightingQuality::High;
            it.value = renderer::kEarlyLightingQualityNames[high ? 1 : 0];
            it.can_lower = high;
            it.can_raise = !high;
            return it;
        }
        case Id::Upscaling: {
            it.shown = enhanced_on() && enhanced::Fsr3::available();
            const std::string_view upscaler = it.shown ? enhanced::Fsr3::active_upscaler() : "none";

            // An upscaler that runs names itself in the label.
            if (upscaler != "none") {
                it.label = std::format("Upscaling ({})", upscaler);
            }

            constexpr int kModes = static_cast<int>(renderer::TemporalQuality::Count);
            const int mode = static_cast<int>(set.temporal_quality);
            it.value = renderer::kTemporalNames[mode];
            it.can_lower = mode > 0;
            it.can_raise = mode < kModes - 1;
            return it;
        }
        case Id::Sharpening:
            it.shown = enhanced_on() && enhanced::Fsr3::available();
            it.enabled = set.temporal_quality != renderer::TemporalQuality::Off;
            it.value = percent(set.temporal_sharpness);
            // Sharpening moves in 5 % steps between 0 and 100 %.
            it.can_lower = set.temporal_sharpness > 0.025f;
            it.can_raise = set.temporal_sharpness < 0.975f;
            return it;
        case Id::MotionBlur:
            // In the upscaler's module (enhanced/fsr3), even with upscaling off.
            it.shown = enhanced_on() && enhanced::Fsr3::available();
            it.on = set.motion_blur;
            return it;
        case Id::MotionBlurQuality: {
            it.shown = enhanced_on() && enhanced::Fsr3::available() && set.motion_blur;
            const bool quality = set.motion_blur_settings.quality;
            it.value = quality ? "Quality" : "Performance";
            it.can_lower = quality;
            it.can_raise = !quality;
            return it;
        }
        case Id::ColorCorrection:
            it.shown = enhanced_on();
            it.on = set.agx_preview;
            return it;
        case Id::Brightness:
            it.shown = enhanced_on() && set.agx_preview;
            it.value = percent(set.agx_brightness);
            // Brightness moves in 5 % steps between 0 and 100 %.
            it.can_lower = set.agx_brightness > 0.025f;
            it.can_raise = set.agx_brightness < 0.975f;
            return it;
        case Id::EnhancedReset:
            it.shown = enhanced_ready();

            // A reset asked for once waits for the second press.
            if (s.menu_confirm_reset) {
                it.label = "Press again to reset";
            }

            return it;
        case Id::EnhancedAdvanced:
            it.shown = gl::enhanced_rendering_available();
            it.on = s.enhanced_settings;
            return it;
        case Id::EnhancedMaterials:
            it.shown = gl::enhanced_rendering_available();
            it.on = s.material_settings;
            return it;

        // ---- Game ----
        case Id::Volume:
            it.value = std::format("{}%", set.volume);
            it.can_lower = set.volume > 0;
            // The volume runs 0 to 100 %.
            it.can_raise = set.volume < 100;
            return it;
        case Id::MuteInBackground:
            it.on = set.mute_unfocused;
            return it;
        case Id::SkipCutscenes:
            it.on = set.skip_cutscenes;
            return it;
        case Id::CutsceneWidescreen:
            it.on = set.cutscene_widescreen;
            it.shown = set.aspect != settings::Aspect::Standard;
            return it;
        // hidden: Photo mode waits for a later release; the freecam is back until then.
        // case Id::PhotoMode:
        //     // The menu opened over photo mode ends it.
        //     if (s.photo.on) {
        //         it.label = "Leave photo mode";
        //     }
        //     return it;
        // hidden end

        // ---- Controls ----
        case Id::ControlsFile:
        case Id::ControlsPlayer:
        case Id::ControlsPlayerReset:
        case Id::ControlsStatus:
        case Id::ControllerBindings:
        case Id::LeftStick:
        case Id::RightStick:
        case Id::TriggerPoint:
        case Id::FaceButtons:
        case Id::PadBackground:
        case Id::RumbleStrength:
        case Id::RumbleStyle:
        case Id::RumbleTriggers:
        case Id::RumblePhone:
        case Id::ConnectedControllers:
        case Id::PlayersReset:
        case Id::PlayerOne:
        case Id::PlayerTwo:
        case Id::MenuOpen:
        case Id::ControlsReset: {
            // debug/menu_controls.cpp's.
            const ControlsRow r = controls_row(id);
            it.shown = r.shown;
            it.enabled = r.enabled;
            it.label = r.label;
            it.on = r.on;
            it.value = r.value;
            it.can_lower = r.can_lower;
            it.can_raise = r.can_raise;
            return it;
        }
        case Id::KeyboardMouse:
            it.shown = keyboard_mouse_shown();
            return it;
        case Id::Shortcuts:
            return it;  // its panel (debug/menu_controls.cpp)
        case Id::TouchActionButtons:
            it.on = set.touch_style == 0;
            return it;
        case Id::TouchButtonSize:
            it.value = std::format("{}%", set.touch_scale);
            it.can_lower = set.touch_scale > settings::kTouchScales[0];
            it.can_raise =
                set.touch_scale < settings::kTouchScales[std::size(settings::kTouchScales) - 1];
            return it;
        case Id::TouchCameraSpeed:
            it.value = std::format("{}%", set.touch_camera);
            it.can_lower = set.touch_camera > settings::kTouchCameraSpeeds[0];
            it.can_raise =
                set.touch_camera
                < settings::kTouchCameraSpeeds[std::size(settings::kTouchCameraSpeeds) - 1];
            return it;
        case Id::TouchMoveControls:
            return it;

        // ---- Developer ----
        case Id::DebugOverlay:
            it.on = s.visible;
            return it;
        case Id::MobyPicker:
            it.on = picker_enabled();
            return it;
        case Id::ObjectViewer:
            it.shown = s.developer;
            it.on = s.object_viewer.open;
            return it;
        case Id::MeatProxyReview:
            it.shown = s.developer;
            it.on = s.meat_proxy_review;
            return it;
        case Id::TexturePack:
            it.shown = renderer::texture_pack::has_pictures();
            it.on = renderer::texture_pack::shown();
            return it;
        case Id::TexturePackBackground:
            it.shown = renderer::pcsx2_pack::enabled();
            it.on = set.pcsx2_pack_background;
            return it;
        case Id::TexturePackPrecache:
            it.shown = renderer::pcsx2_pack::enabled();
            it.on = set.pcsx2_pack_precache;
            return it;
        case Id::LevelSelect:
            it.shown = s.developer;
            return it;
        case Id::KeepPaused:
            it.on = s.keep_paused;
            return it;
        case Id::StepTick:
            return it;
        case Id::Speed:
            // Back is slower, on is faster: full speed at the right end.
            it.value = s.stretch == 1.0 ? "Full" : std::format("1/{}", static_cast<int>(s.stretch));
            // Up to 1/16 of full speed.
            it.can_lower = s.stretch < 16.0;
            it.can_raise = s.stretch > 1.0;
            return it;
        case Id::Screenshot:
            return it;
        case Id::RecordGameplay:
            // A recording waiting to start can be called off; one running can be stopped.
            if (capture_pending()) {
                it.label = "Cancel recording";
            } else if (capture_busy()) {
                it.label = "Stop recording";
            }

            return it;
        case Id::RecordLength:
            it.shown = !capture_pending();
            it.value = capture_length_name();
            return it;
        case Id::RecordSweep:
            // With Enhanced graphics off it times the base game's options (capture.cpp).
            it.shown = !capture_pending();
            it.label = std::format("Graphics sweep ({:.0f} s)", settings_sweep_seconds());
            return it;
        case Id::SlowCpu:
            it.shown = slow_cpu::available();
            it.value = slow_cpu_name();
            return it;
        case Id::Freecam:
            it.on = s.camera_tools.enabled;
            return it;
        case Id::FreecamMode:
            it.value = s.camera_tools.mode == CameraDebugMode::FreeLook ? "Free look"
                                                                        : "Culling inspection";
            return it;
        case Id::FreecamInspect: {
            it.shown = s.camera_tools.mode == CameraDebugMode::CullingInspection;
            // Target 0 is the main camera, 1 to 4 the shadow cascades.
            const int target = std::clamp(s.camera_tools.culling_target, 0, 4);
            it.value = kInspectNames[static_cast<std::size_t>(target)];
            it.can_lower = target > 0;
            it.can_raise = target < 4;
            return it;
        }
        case Id::FreecamSpeed: {
            const int at = fly_speed_index(s.camera_tools.speed);
            it.value = std::format("{:.0f} units/s", s.camera_tools.speed);
            it.can_lower = at > 0;
            it.can_raise = at < static_cast<int>(kFlySpeeds.size()) - 1;
            return it;
        }
        case Id::FreecamReturn:
            it.value = s.camera_tools.return_mode == CameraReturn::Glide ? "Glide" : "Jump";
            return it;
        case Id::FreecamReturnTime:
            it.shown = s.camera_tools.return_mode == CameraReturn::Glide;
            it.value = std::format("{:.1f} s", s.camera_tools.return_seconds);
            // The return glide takes 0.5 to 5 s.
            it.can_lower = s.camera_tools.return_seconds > .5f;
            it.can_raise = s.camera_tools.return_seconds < 5;
            return it;
        case Id::FreecamFaceDistance:
            it.value = std::format("{:.1f} units", s.camera_tools.face_distance);
            // The face shot stands 1 to 10 units away (game units).
            it.can_lower = s.camera_tools.face_distance > 1;
            it.can_raise = s.camera_tools.face_distance < 10;
            return it;
        case Id::FreecamFaceHeight:
            it.value = std::format("{:.2f} units", s.camera_tools.face_height);
            // The face shot looks from 0 to 3 units above the hero (game units).
            it.can_lower = s.camera_tools.face_height > 0;
            it.can_raise = s.camera_tools.face_height < 3;
            return it;
        case Id::FreecamFace:
        case Id::FreecamReset:
        case Id::FreecamExit:
            return it;
        case Id::FreecamHelp:
            // The keys are drawn as a list (freecam_help); the words are only for culling.
            it.value = "";

            // The words explain only the culling inspection's colours.
            if (s.camera_tools.mode == CameraDebugMode::CullingInspection) {
                it.value = "Yellow: culling frustum. Shadow maps: red, green, blue, purple (near "
                           "to far). Objects not submitted by the game cannot be revealed here.";
            }

            return it;
        // hidden: Photo mode waits for a later release; the freecam is back until then.
        // case Id::PhotoModeKeys:
        //     // The keys are drawn as a list (photo_mode_keys); the words are only for culling.
        //     it.value = "";
        //     if (s.camera_tools.mode == CameraDebugMode::CullingInspection) {
        //         it.value = "Yellow: culling frustum. Shadow maps: red, green, blue, purple (near "
        //                    "to far). Objects not submitted by the game cannot be revealed here.";
        //     }
        //     return it;
        // hidden end

        // ---- Files ----
        case Id::FilePlaces:
            return it;  // its panel (debug/menu_files.cpp)

        // ---- Program ----
        case Id::Quit:
            return it;

        case Id::Count:
            break;
    }

    it.shown = false;

    return it;
}

// What an entry shows now, with what the mods set it to (openrac_api.menu_option_set).
// What the mods set entry `id` to, as the menu takes it: a panel or a note never changes, and the
// player's essentials (Quit, the volume, the window, the controls) are never turned off
// (sdk/docs/menu-options.md).
mods::MenuOptionState mods_state(Id id) {
    const menu::Entry& e = menu::entry(id);

    const bool settable = e.kind == menu::Kind::Switch || e.kind == menu::Kind::Choice
                          || e.kind == menu::Kind::Slider || e.kind == menu::Kind::Action;

    // A panel or a note has no state a mod could set.
    if (!settable) {
        return {};
    }

    mods::MenuOptionState state = mods::menu_option_state(menu::option_name(id));

    const bool essential = id == Id::Quit || id == Id::Volume || id == Id::FullScreen
                           || id == Id::DisplayMode || id == Id::Monitor || id == Id::MenuSize
                           || e.tab == menu::Tab::Controls;

    // A mod may not turn off one of the player's essentials.
    if (state.state == OPENRAC_MENU_OPTION_OFF && essential) {
        return {};
    }

    return state;
}

// What an entry shows now, with what the mods set it to (openrac_api.menu_option_set). A row a mod
// greyed out names the mod, so the player knows why.
Item item(Id id, std::uint8_t where) {
    Item it = own_item(id, where);
    const mods::MenuOptionState state = mods_state(id);

    // A mod turned the entry on, or greyed it out with its own name in the label.
    if (state.state == OPENRAC_MENU_OPTION_ON) {
        it.enabled = true;
    } else if (state.state == OPENRAC_MENU_OPTION_OFF) {
        it.enabled = false;
        const std::string label =
            it.label.empty() ? std::string(menu::entry(id).label) : std::move(it.label);
        it.label = std::format("{} (set by {})", label, state.by);
    }

    return it;
}

// Does what entry `id` does: a switch turns over, a choice moves `by`, an action runs. True when
// the menu should close for it (a window opens over the game, or it waits for the menu to go).
bool act(Id id, int by) {
    using namespace options_menu;
    settings::Settings& set = settings::get();

    // One case an entry: true when the menu closes for it.
    switch (id) {
        // ---- Graphics ----
        case Id::FullScreen:
            press(shortcuts::Id::FullScreen);
            return false;
        case Id::DisplayMode:
            change_setting(kDisplayMode, by);
            return false;
        case Id::MenuSize:
            set.menu_size = kSizes[static_cast<std::size_t>(
                std::clamp(size_index() + by, 0, static_cast<int>(kSizes.size()) - 1)
            )];
            changed();
            return false;
        case Id::Monitor:
            change_setting(kMonitor, by);
            return false;
        case Id::Picture:
            change_setting(kAspect, by);
            return false;
        case Id::GameplayFov:
            return false;
        case Id::Hud:
            change_setting(kHud, by);
            return false;
        case Id::RenderScale:
            change_setting(kRenderScale, by);
            return false;
        case Id::Msaa:
            change_setting(kMsaa, by);
            return false;
        case Id::Anisotropy:
            change_setting(kAnisotropy, by);
            return false;
        case Id::DrawDistance:
            change_setting(kDrawDistance, by);
            return false;
        case Id::ActiveDistance:
            change_setting(kActiveDistance, by);
            return false;
        case Id::FrameRate:
            change_setting(kFrameRate, by);
            return false;
        case Id::FrameCap:
            change_setting(kFrameCap, by);
            return false;
        case Id::VSync:
            change_setting(kVSync, by);
            return false;
        case Id::FrameCounter:
            change_setting(kShowFps, by);
            return false;
        case Id::FrameCounterPlace: {
            constexpr int count = static_cast<int>(settings::FrameCounterPlace::Count);
            set.fps_place = static_cast<settings::FrameCounterPlace>(
                (static_cast<int>(set.fps_place) + by % count + count) % count
            );
            changed();
            return false;
        }
        case Id::Hdr: {
            // From Off, it counts from the next start (frontend's apply_hdr says so).
            const int count = static_cast<int>(hdr::Mode::Count);
            set.hdr = static_cast<hdr::Mode>((static_cast<int>(set.hdr) + by + count) % count);
            changed();
            return false;
        }
        case Id::HdrPaperWhite:
            set.hdr_paper_white = kWhites[static_cast<std::size_t>(
                std::clamp(white_index() + by, 0, static_cast<int>(kWhites.size()) - 1)
            )];
            changed();
            return false;
        case Id::HdrPeak:
            set.hdr_peak = kPeaks[static_cast<std::size_t>(
                std::clamp(peak_index() + by, 0, static_cast<int>(kPeaks.size()) - 1)
            )];
            changed();
            return false;
        case Id::HdrHighlights:
        case Id::HdrSdrHue:
        case Id::HdrSdrChroma:
        case Id::HdrBlowout:
            return false;  // sliders (draw_entry)
        case Id::HdrStatus:
            return false;
        case Id::LowLatency:
            change_setting(kLowLatency, 1);
            return false;
        case Id::ResponsiveControls:
            change_setting(kResponsiveControls, 1);
            return false;
        case Id::GpuBreadcrumbs:
            set.gpu_breadcrumbs = !set.gpu_breadcrumbs;
            settings::save();
            return false;

        // ---- Enhanced ----
        case Id::EnhancedStatus:
            return false;
        case Id::EnhancedGraphics:
            set.enhanced_graphics = !set.enhanced_graphics;
            changed();
            return false;
        case Id::ShadowFilter: {
            const int last = static_cast<int>(renderer::ShadowFilter::Count) - 1;
            set.shadow_filter = static_cast<renderer::ShadowFilter>(
                std::clamp(static_cast<int>(set.shadow_filter) + by, 0, last)
            );
            changed();
            return false;
        }
        case Id::EnhancedLow:
        case Id::EnhancedMedium:
        case Id::EnhancedHigh: {
            set.apply_enhanced_preset(enhanced_preset(id));
            changed();
            return false;
        }
        case Id::ShadowQuality: {
            const int last = static_cast<int>(renderer::ShadowQuality::Count);
            set.set_shadow_quality_choice(std::clamp(set.shadow_quality_choice() + by, 0, last));
            changed();
            return false;
        }
        case Id::OcclusionQuality:
            set.set_occlusion_quality_choice(
                std::clamp(
                    set.occlusion_quality_choice() + by,
                    0,
                    static_cast<int>(renderer::GtaoQuality::Quality) + 1
                )
            );
            changed();
            return false;
        // Persist the hierarchy choice with the remaining ambient-occlusion options.
        case Id::OcclusionHiZ:
            set.gtao_settings.hi_z = !set.gtao_settings.hi_z;
            changed();
            return false;
        case Id::EffectsDetail:
            set.effects_detail = static_cast<renderer::render_opt::EffectsDetail>(
                // Effects detail has three steps: 0 Low to 2 High.
                std::clamp(static_cast<int>(set.effects_detail) + by, 0, 2)
            );
            changed();
            return false;
        case Id::EarlyLightingQuality: {
            const int last = static_cast<int>(renderer::EarlyLightingQuality::Count) - 1;
            set.early_lighting_quality = static_cast<renderer::EarlyLightingQuality>(
                std::clamp(static_cast<int>(set.early_lighting_quality) + by, 0, last)
            );
            changed();
            return false;
        }
        case Id::TextureUpscaling: {
            const int last = static_cast<int>(renderer::TextureFilter::Count) - 1;
            set.texture_filter = static_cast<renderer::TextureFilter>(
                std::clamp(static_cast<int>(set.texture_filter) + by, 0, last)
            );
            changed();
            return false;
        }
        case Id::Upscaling: {
            constexpr int kModes = static_cast<int>(renderer::TemporalQuality::Count);
            set.temporal_quality = static_cast<renderer::TemporalQuality>(
                std::clamp(static_cast<int>(set.temporal_quality) + by, 0, kModes - 1)
            );
            changed();
            return false;
        }
        case Id::Sharpening:
            // Sharpening moves in 5 % steps between 0 and 100 %.
            set.temporal_sharpness = stepped(set.temporal_sharpness, 0.05f, by, 0.0f, 1.0f);
            changed();
            return false;
        case Id::MotionBlur:
            set.motion_blur = !set.motion_blur;
            changed();
            return false;
        case Id::MotionBlurQuality:
            set.motion_blur_settings.quality = !set.motion_blur_settings.quality;
            changed();
            return false;
        case Id::ColorCorrection:
            set.agx_preview = !set.agx_preview;
            changed();
            return false;
        case Id::Brightness:
            // Brightness moves in 5 % steps between 0 and 100 %.
            set.agx_brightness = stepped(set.agx_brightness, 0.05f, by, 0.0f, 1.0f);
            changed();
            return false;
        case Id::EnhancedReset:
            // Asked twice, so a stray press keeps the player's choices.
            if (s.menu_confirm_reset) {
                reset_enhanced();
                changed();
            }

            s.menu_confirm_reset = !s.menu_confirm_reset;
            return false;
        case Id::EnhancedAdvanced:
            s.enhanced_settings = !s.enhanced_settings;
            return s.enhanced_settings;
        case Id::EnhancedMaterials:
            s.material_settings = !s.material_settings;
            return s.material_settings;

        // ---- Game ----
        case Id::Volume:
            // Volume moves in steps of 10 %.
            settings::set_volume(set.volume + by * 10);
            settings::save();
            return false;
        case Id::MuteInBackground:
            change_setting(kMuteUnfocused, 1);
            return false;
        case Id::SkipCutscenes:
            change_setting(kSkipCutscenes, 1);
            return false;
        case Id::CutsceneWidescreen:
            change_setting(kCutsceneWidescreen, 1);
            return false;
        // hidden: Photo mode waits for a later release; the freecam is back until then.
        // case Id::PhotoMode:
        //     // Photo mode starts or ends once the menu closes; it needs the picture free.
        //     if (s.photo.on) {
        //         leave_photo_mode();
        //     } else {
        //         enter_photo_mode();
        //     }
        //     return true;
        // hidden end

        // ---- Controls ----
        case Id::ControlsFile:
        case Id::ControlsPlayer:
        case Id::ControlsPlayerReset:
        case Id::ControlsStatus:
        case Id::ControllerBindings:
        case Id::LeftStick:
        case Id::RightStick:
        case Id::TriggerPoint:
        case Id::FaceButtons:
        case Id::PadBackground:
        case Id::RumbleStrength:
        case Id::RumbleStyle:
        case Id::RumbleTriggers:
        case Id::RumblePhone:
        case Id::ConnectedControllers:
        case Id::PlayersReset:
        case Id::PlayerOne:
        case Id::PlayerTwo:
        case Id::MenuOpen:
        case Id::ControlsReset:
            controls_act(id, by);
            return false;
        case Id::KeyboardMouse:
            return false;  // its rows (debug/menu_keyboard_mouse.cpp)
        case Id::Shortcuts:
            return false;  // its panel (debug/menu_controls.cpp)
        case Id::TouchActionButtons:
            set.touch_style = set.touch_style == 0 ? 1 : 0;
            settings::save();
            return false;
        case Id::TouchButtonSize:
            set.touch_scale = settings::step_listed(settings::kTouchScales, set.touch_scale, by);
            settings::save();
            return false;
        case Id::TouchCameraSpeed:
            set.touch_camera =
                settings::step_listed(settings::kTouchCameraSpeeds, set.touch_camera, by);
            settings::save();
            return false;
        case Id::TouchMoveControls:
            edit_touch(true);  // shuts the menu itself
            return false;

        // ---- Developer ----
        case Id::DebugOverlay:
            set_visible(!s.visible);
            return false;
        case Id::MobyPicker:
            set_picker_enabled(!picker_enabled());
            return false;
        case Id::ObjectViewer:
            s.object_viewer.open = !s.object_viewer.open;

            // The object viewer needs the picker to choose what it shows.
            if (s.object_viewer.open) {
                set_picker_enabled(true);
            }

            return false;
        case Id::MeatProxyReview:
            s.meat_proxy_review = !s.meat_proxy_review;
            return s.meat_proxy_review;
        case Id::TexturePack:
            renderer::texture_pack::set_shown(!renderer::texture_pack::shown());
            return false;
        case Id::TexturePackBackground:
            set.pcsx2_pack_background = !set.pcsx2_pack_background;
            settings::save();
            return false;
        case Id::TexturePackPrecache:
            set.pcsx2_pack_precache = !set.pcsx2_pack_precache;
            settings::save();
            return false;
        case Id::LevelSelect:
            press(shortcuts::Id::LevelSelect);
            return true;
        case Id::KeepPaused:
            s.keep_paused = !s.keep_paused;
            return false;
        case Id::StepTick:
            s.keep_paused = true;
            s.step = true;
            return false;
        case Id::Speed:
            // Back halves the speed, down to 1/16; on doubles it, up to full.
            s.stretch = by < 0 ? std::min(s.stretch * 2.0, 16.0) : std::max(s.stretch / 2.0, 1.0);
            return false;
        case Id::Screenshot:
            // Taken once the menu is out of the picture (menu_closed).
            s.shot_when_shut = true;
            return true;
        case Id::RecordGameplay:
            // Pressed while waiting to start: the recording is called off.
            if (capture_pending()) {
                toggle_capture(true);  // calls it off
                return false;
            }

            // Pressed while recording: it stops.
            if (capture_busy()) {
                toggle_capture(false);
                return false;
            }

            toggle_capture(true);  // starts a moment after the menu has gone
            return true;
        case Id::RecordLength:
            step_capture_length(by);
            return false;
        case Id::RecordSweep:
            toggle_settings_sweep();
            return true;
        case Id::SlowCpu:
            step_slow_cpu(by);
            return false;
        case Id::Freecam:
            set_freecam_enabled(!s.camera_tools.enabled);
            return false;
        case Id::FreecamMode:
            s.camera_tools.mode = s.camera_tools.mode == CameraDebugMode::FreeLook
                                      ? CameraDebugMode::CullingInspection
                                      : CameraDebugMode::FreeLook;
            return false;
        case Id::FreecamInspect:
            // Target 0 is the main camera, 1 to 4 the shadow cascades.
            s.camera_tools.culling_target = std::clamp(s.camera_tools.culling_target + by, 0, 4);
            return false;
        case Id::FreecamSpeed:
            s.camera_tools.speed = kFlySpeeds[static_cast<std::size_t>(std::clamp(
                fly_speed_index(s.camera_tools.speed) + by,
                0,
                static_cast<int>(kFlySpeeds.size()) - 1
            ))];
            return false;
        case Id::FreecamReturn:
            s.camera_tools.return_mode = s.camera_tools.return_mode == CameraReturn::Glide
                                             ? CameraReturn::Jump
                                             : CameraReturn::Glide;
            return false;
        case Id::FreecamReturnTime:
            s.camera_tools.return_seconds =
                // The return glide takes 0.5 to 5 s.
                stepped(s.camera_tools.return_seconds, kReturnStep, by, .5f, 5);
            return false;
        case Id::FreecamFace:
            face_the_hero();
            return true;  // closes the menu, so the shot is in view at once
        case Id::FreecamFaceDistance:
            s.camera_tools.face_distance =
                // The face shot stands 1 to 10 units away (game units).
                stepped(s.camera_tools.face_distance, kFaceDistanceStep, by, 1, 10);
            return false;
        case Id::FreecamFaceHeight:
            s.camera_tools.face_height =
                // The face shot looks from 0 to 3 units above the hero (game units).
                stepped(s.camera_tools.face_height, kFaceHeightStep, by, 0, 3);
            return false;
        case Id::FreecamReset:
            s.camera_reset = true;
            return false;
        case Id::FreecamExit:
            exit_freecam();
            return false;
        case Id::FreecamHelp:
            return false;
        // hidden: Photo mode waits for a later release; the freecam is back until then.
        // case Id::PhotoModeKeys:
        //     return false;
        // hidden end

        // ---- Files ----
        case Id::FilePlaces:
            return false;  // its panel (debug/menu_files.cpp)

        // ---- Program ----
        case Id::Quit:
            s.quit_asked = true;  // its confirmation first (draw_entry)
            s.quit_focus = true;
            return false;

        case Id::Count:
            break;
    }

    return false;
}

}  // namespace

bool enhanced_graphics_on() {
    return enhanced_on();
}

void note_hover(int entry) {
    // The focus a controller or the keyboard moves wins over a pointer left over another row.
    const bool moved = ImGui::GetIO().NavVisible;

    // The item drawn last is the one under the pointer or the focus: it owns the help now.
    if (moved ? ImGui::IsItemFocused() : ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        s.menu_hover = entry;
        s.menu_hover_section.clear();
        s.menu_hover_title.clear();
        s.menu_hover_help.clear();
    }
}

void note_hover_row(int entry, std::string section, std::string title, std::string help) {
    const bool moved = ImGui::GetIO().NavVisible;

    // The row drawn last is the one under the pointer or the focus: its own help takes the place.
    if (moved ? ImGui::IsItemFocused() : ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        s.menu_hover = entry;
        s.menu_hover_section = std::move(section);
        s.menu_hover_title = std::move(title);
        s.menu_hover_help = std::move(help);
    }
}

std::string entry_label(Id id, std::uint8_t where) {
    const Item it = item(id, where);

    return it.label.empty() ? std::string(menu::entry(id).label) : it.label;
}

// ---- The game's own Video pages ----

namespace {

// The kind of screen the game's pages are on, for the entries' Where.
std::uint8_t game_screen() {
    return drawer_possible() ? menu::kTouch : menu::kDesktop;
}

}  // namespace

std::vector<Id> game_page_entries() {
    std::vector<Id> ids;
    const std::uint8_t where = game_screen();

    // The entries the game's pages offer, in the catalog's order, that show now.
    for (const menu::Entry& e : menu::entries()) {
        // An entry marked for the game's pages, offered on this screen and shown now.
        if ((e.where & menu::kGamePage) != 0 && menu::offered(e, where)
            && item(e.id, where).shown) {
            ids.push_back(e.id);
        }
    }

    return ids;
}

std::string game_page_label(Id id) {
    // The menu's switch says what it does; the game's page names the setting.
    if (id == Id::EnhancedGraphics) {
        return "Enhanced graphics";
    }

    // Without the menu's "(set by ...)": the game's page is narrow, and its row is only greyed.
    const Item it = own_item(id, game_screen());

    return it.label.empty() ? std::string(menu::entry(id).label) : it.label;
}

std::string game_page_value(Id id) {
    const menu::Entry& e = menu::entry(id);
    const Item it = item(id, game_screen());

    // Each kind as the game's page writes it.
    switch (e.kind) {
        case menu::Kind::Switch:
            return it.on ? "On" : "Off";
        case menu::Kind::Slider: {
            // As a factor: the game's font draws a pad button for the percent sign.
            const int value = *slider_of(id).value;

            // The field of view at its default is the game's own.
            if (id == Id::GameplayFov && value == settings::kDefaultGameplayFov) {
                return "Original";
            }

            // A whole factor without decimals; any other with two.
            return value % 100 == 0 ? std::format("{}x", value / 100)
                                    : std::format("{:.2f}x", static_cast<float>(value) / 100.0f);
        }
        // A choice or a note: its value as the menu shows it.
        default:
            return it.value;
    }
}

void game_page_step(Id id, int by) {
    const menu::Entry& e = menu::entry(id);

    // An entry greyed out takes no step.
    if (!item(id, game_screen()).enabled) {
        return;  // greyed out, as in the menus
    }

    // A slider moves one step within its range.
    if (e.kind == menu::Kind::Slider) {
        const Slider slider = slider_of(id);

        const int next =
            std::clamp(*slider.value + by * slider.step, slider.minimum, slider.maximum);

        // A step that changes the value is saved and applied.
        if (next != *slider.value) {
            *slider.value = next;
            changed();
        }

        return;
    }

    // A choice at an end takes no step past it.
    if (e.kind == menu::Kind::Choice) {
        const Item it = item(id, game_screen());

        // The step would go past the choice's end.
        if ((by < 0 && !it.can_lower) || (by > 0 && !it.can_raise)) {
            return;
        }
    }

    act(id, by);
}

void quit_game() {
    // As the window's close button: the frame loop ends the program normally, so the launcher
    // sees an ordinary exit.
    log::info("exit: chosen in the menu, closing the game");
    SDL_Event quit;

    SDL_zero(quit);
    quit.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&quit);
}

void quit_confirm_rows(bool note) {
    // Unless the caller says the question elsewhere.
    if (note) {
        menu_note("Quit the game? Progress since the last save is lost.", ui().amber);
    }

    // A new page or a new question puts the focus on "Back to the game" first.
    if (s.quit_focus) {
        s.quit_focus = false;
        s.menu_focus_first = true;
    }

    // Back to the game: no quit, and the menu closes.
    if (menu_row("Back to the game")) {
        s.quit_asked = false;
        set_menu(false);
    }

    // Quit game: ends the game as the window's close button does.
    if (menu_row("Quit game", ui().err)) {
        quit_game();
    }
}

namespace {

// The freecam's keys, for the device in hand: the controller's (on Android always, it has no
// keys of its own) or the keyboard and mouse.
void freecam_help(std::uint8_t where) {
    // The Controls tab's sub tab says which, when it has a Keyboard and mouse one; else the device
    // used last.
    const bool sub_tabs = where == menu::kDesktop && keyboard_mouse_shown();

    // A touch screen, the Gamepad sub tab, or a controller used last: the controller's keys.
    if (where == menu::kTouch || (sub_tabs ? s.controls_sub_tab == 0 : s.menu_motion.pad)) {
        const SDL_GamepadType type = pad_type();

        const bool sony = type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4
                          || type == SDL_GAMEPAD_TYPE_PS5;
        const bool nintendo = type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO
                              || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
        // Each make's names for the triggers and stick presses: Sony, Nintendo, then Xbox.
        const std::string l2 = sony ? "L2" : nintendo ? "ZL" : "LT";
        const std::string r2 = sony ? "R2" : nintendo ? "ZR" : "RT";
        const std::string l3 = sony ? "L3" : "LS";
        const std::string r3 = sony ? "R3" : "RS";

        menu_key_rows({
            {{l3}, "Move"},
            {{r3}, "Look"},
            {{r2, l2}, "Up, down"},
            {{pad_name(type, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER),
              pad_name(type, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)},
             "Faster, slower"},
            {{l3, r3}, s.developer ? "Both: freecam on and off" : "Both: freecam off"},
        });
    } else {
        menu_key_rows({
            {{"W", "A", "S", "D"}, "Move"},
            {{"Alt"}, "Hold to look (or RMB)"},
            {{"E", "Q"}, "Up, down"},
            {{"Shift", "Ctrl"}, "Faster, slower"},
        });
    }
}

// hidden: Photo mode waits for a later release; the freecam is back until then.
// // Photo mode's keys, for the device in hand: the controller's (on Android always, it has no keys
// // of its own) or the keyboard and mouse.
// void photo_mode_keys(std::uint8_t where) {
//     // The Controls tab's sub tab says which, when it has a Keyboard and mouse one; else the device
//     // used last.
//     const bool sub_tabs = where == menu::kDesktop && keyboard_mouse_shown();
//     if (where == menu::kTouch || (sub_tabs ? s.controls_sub_tab == 0 : s.menu_motion.pad)) {
//         const SDL_GamepadType type = pad_type();
//         const bool sony = type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4
//                           || type == SDL_GAMEPAD_TYPE_PS5;
//         const bool nintendo = type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO
//                               || type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
//         const std::string l2 = sony ? "L2" : nintendo ? "ZL" : "LT";
//         const std::string r2 = sony ? "R2" : nintendo ? "ZR" : "RT";
//         const std::string l3 = sony ? "L3" : "LS";
//         const std::string r3 = sony ? "R3" : "RS";
//         const auto name = [type](SDL_GamepadButton b) {
//             return pad_name(type, b);
//         };
//         menu_key_rows({
//             {{l3}, "Move"},
//             {{r3}, "Look"},
//             {{r2, l2}, "Up, down"},
//             {{name(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER), name(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)},
//              "Tabs"},
//             {{name(SDL_GAMEPAD_BUTTON_DPAD_UP), name(SDL_GAMEPAD_BUTTON_DPAD_DOWN)}, "Pick a line"},
//             {{name(SDL_GAMEPAD_BUTTON_DPAD_LEFT), name(SDL_GAMEPAD_BUTTON_DPAD_RIGHT)},
//              "Change it"},
//             {{name(SDL_GAMEPAD_BUTTON_SOUTH)}, "Take photo"},
//             {{name(SDL_GAMEPAD_BUTTON_WEST)}, "Hide the panel"},
//             {{name(SDL_GAMEPAD_BUTTON_NORTH)}, "Game HUD"},
//             {{name(SDL_GAMEPAD_BUTTON_EAST)}, "Leave"},
//             {{l3, r3}, "Both: photo mode on and off"},
//         });
//     } else {
//         menu_key_rows({
//             {{"W", "A", "S", "D"}, "Move"},
//             {{"Mouse"}, "Drag to look (or hold Alt)"},
//             {{"E", "Q"}, "Up, down"},
//             {{"Shift", "Ctrl"}, "Faster, slower"},
//             {{"Wheel"}, "Zoom"},
//             {{"Z", "C"}, "Roll"},
//             {{"Tab"}, "Next tab (Shift: last)"},
//             {{"Up", "Down"}, "Pick a line"},
//             {{"Left", "Right"}, "Change it"},
//             {{"Enter"}, "Take photo"},
//             {{"H"}, "Hide the panel"},
//             {{"U"}, "Game HUD"},
//             {{"N"}, "Next tick"},
//             {{"G"}, "Your photos"},
//             {{"1", "4"}, "Go to a view (Shift: save)"},
//             {{"Esc"}, "Leave"},
//         });
//     }
// }
// hidden end

}  // namespace

bool option_off(Id id) {
    return mods_state(id).state == OPENRAC_MENU_OPTION_OFF;
}

void draw_entry(Id id, std::uint8_t where) {
    const menu::Entry& e = menu::entry(id);

    // An entry this screen does not offer draws nothing.
    if (!menu::offered(e, where)) {
        return;
    }

    // Quit asked for: its confirmation rows take its place.
    if (id == Id::Quit && s.quit_asked) {
        quit_confirm_rows();
        return;
    }

    const Item it = item(id, where);

    // An entry hidden now draws nothing.
    if (!it.shown) {
        return;
    }

    const std::string label = it.label.empty() ? std::string(e.label) : it.label;
    bool close = false;

    // Each kind of entry as its row; a press does what the entry does.
    switch (e.kind) {
        case menu::Kind::Switch:
            // A press turns the switch over.
            if (menu_switch(label.c_str(), it.on, it.enabled)) {
                close = act(id, 1);
            }

            break;
        case menu::Kind::Choice:
            // The upscaler name can change as it starts. Keep focus tied to the catalog entry.
            if (const int by = menu_choice(
                    label.c_str(), it.value, it.can_lower, it.can_raise, it.enabled, e.label
                )) {
                close = act(id, by);
            }

            break;
        case menu::Kind::Slider: {
            const Slider slider = slider_of(id);
            int& value = *slider.value;
            const int next = menu_percent_slider(
                label.c_str(), value, slider.minimum, slider.maximum, slider.step, it.enabled
            );
            // Apply live and save once the mouse drag ends, or immediately for a discrete step.
            const bool edited = next != value;

            // A move shows at once; the file is written below.
            if (edited) {
                value = next;
                s.settings_changed = true;
            }

            // Saved when the drag ends, or at once for a step from a key or a tap.
            if (ImGui::IsItemDeactivated() || (edited && !ImGui::IsMouseDown(0))) {
                settings::save();
            }

            break;
        }
        case menu::Kind::Action: {
            // Greyed out, picked (an action whose settings match), Quit in red, else the plain
            // text.
            const auto ink = !it.enabled      ? ui().dim
                             : it.selected    ? ui().gold
                             : id == Id::Quit ? ui().err
                                              : ui().text;
            ImGui::BeginDisabled(!it.enabled);

            // A greyed-out row takes no press.
            if (menu_row(label.c_str(), ink) && it.enabled) {
                close = act(id, 1);
            }

            ImGui::EndDisabled();
            break;
        }
        case menu::Kind::Note:
            // The freecam's help draws its keys first, then its words if it has any.
            if (id == Id::FreecamHelp) {
                freecam_help(where);

                // No words: nothing more to draw, and no help to note.
                if (it.value.empty()) {
                    return;
                }
            }

            menu_note(it.value.c_str());
            return;
        case menu::Kind::Panel:
            draw_controls_panel(id);
            return;
    }

    note_hover(static_cast<int>(id));

    // An entry that opens a window over the game, or waits for the menu to go, closes it.
    if (close) {
        set_menu(false);
    }
}

namespace {

// Returns whether entry `e` is offered on `where` and shown now.
bool shown_now(const menu::Entry& e, std::uint8_t where) {
    return menu::offered(e, where) && item(e.id, where).shown;
}

}  // namespace

bool tab_shown(menu::Tab tab, std::uint8_t where) {
    // Any entry of the tab shown now.
    for (const menu::Entry& e : menu::entries()) {
        // One shown entry is enough.
        if (e.tab == tab && shown_now(e, where)) {
            return true;
        }
    }

    return false;
}

std::vector<std::string_view> shown_sections(menu::Tab tab, std::uint8_t where) {
    std::vector<std::string_view> sections;

    // The sections in the catalog's order, each once.
    for (const menu::Entry& e : menu::entries()) {
        // A shown entry whose section differs from the last one kept starts a new section.
        if (e.tab == tab && shown_now(e, where)
            && (sections.empty() || sections.back() != std::string_view(e.section))) {
            sections.emplace_back(e.section);
        }
    }

    return sections;
}

bool controller_section(std::string_view section) {
    return section != "Touch controls" && section != "Menu";
}

bool draw_tab(menu::Tab tab, std::uint8_t where, const SectionFilter& only) {
    const auto all = menu::entries();
    bool any = false;

    // One section at a time: its entries run together in the catalog.
    for (std::size_t i = 0; i < all.size();) {
        const menu::Entry& first = all[i];
        // The section's entries: those after it with its tab and heading.
        std::size_t end = i + 1;

        // The section ends at the first entry with another tab or heading.
        while (end < all.size() && all[end].tab == first.tab
               && std::string_view(all[end].section) == first.section) {
            ++end;
        }

        // A section of this tab that the filter lets through.
        if (first.tab == tab && (!only || only(first.section))) {
            bool shown = false;

            // The section shows if any of its entries does.
            for (std::size_t k = i; k < end && !shown; ++k) {
                shown = shown_now(all[k], where);
            }

            // A section with nothing shown gets no heading and no card.
            if (shown) {
                menu_heading(first.section);
                card_begin();

                // Each entry of the section on its card.
                for (std::size_t k = i; k < end; ++k) {
                    draw_entry(all[k].id, where);
                }

                card_end();
                any = true;
            }
        }

        i = end;
    }

    return any;
}

namespace {

// The Hotkeys sub tab's sections: the keys of OpenRAC's own actions (a screenshot, full screen,
// the texture pack...) and the key and button that open this menu, none of them a game action.
constexpr std::string_view kPortKeys = "Hotkeys";
constexpr std::string_view kMenu = "Menu";
// The freecam's keys: the Keyboard and mouse sub tab shows the keyboard's, the Gamepad one the
// controller's.
constexpr std::string_view kFreecam = "Freecam";

// Returns whether `section` is on the Hotkeys sub tab.
bool hotkeys(std::string_view section) {
    return section == kPortKeys || section == kMenu;
}

// The Gamepad sub tab's sections before the gyro's: the controller's own, its sticks and vibration.
// The players and Reset come after it.
bool before_gyro(std::string_view section) {
    return section == "Controller" || section == "Buttons" || section == "Left stick"
           || section == "Right stick" || section == "Triggers and buttons"
           || section == "Vibration";
}

// The Controls tab's sub tabs, by what they hold (overlay.h's controls_sub_tab).
enum SubTab : int {
    kGamepad = 0,
    kKeyboardMouse = 1,
    kHotkeys = 2
};

}  // namespace

bool draw_controls_tab(std::uint8_t where) {
    // The touch screen's drawer shows the tab as one page.
    if (where != menu::kDesktop) {
        return draw_tab(menu::Tab::Controls, where);
    }

    const bool kbm_shown = keyboard_mouse_shown();

    // One sub tab: which, its name, and its help.
    struct Sub {
        SubTab id;         // which sub tab
        const char* name;  // its button's name
        const char* help;  // the help pane's words for it
    };

    static constexpr const char* kGamepadHelp =
        "The controller's buttons, sticks, vibration and gyro, and the players.";
    static constexpr const char* kKeyboardMouseHelp =
        "The mouse's feel and the key for each action. The tab opens on the device you used last.";
    static constexpr const char* kHotkeysHelp =
        "Keys for OpenRAC itself, not the game: the menu, a screenshot, full screen, the texture "
        "pack and the developer's tools.";
    static constexpr Sub kAll[] = {
        {kGamepad, "Gamepad", kGamepadHelp},
        {kKeyboardMouse, "Keyboard and mouse", kKeyboardMouseHelp},
        {kHotkeys, "Hotkeys", kHotkeysHelp},
    };
    // The sub tabs shown now, at most three.
    const char* names[3];
    const char* helps[3];
    SubTab ids[3];
    int count = 0;

    // The Keyboard and mouse sub tab only with the built-in keyboard and mouse.
    for (const Sub& sub : kAll) {
        // No built-in keyboard and mouse: no sub tab for it.
        if (sub.id == kKeyboardMouse && !kbm_shown) {
            continue;
        }

        names[count] = sub.name;
        helps[count] = sub.help;
        ids[count] = sub.id;
        ++count;
    }

    // Opened, or come to from another tab: the device in use picks.
    if (s.menu_focus || s.controls_sub_tab < 0
        || (s.controls_sub_tab == kKeyboardMouse && !kbm_shown)) {
        s.controls_sub_tab =
            kbm_shown && frontend::keyboard_mouse_in_use() ? kKeyboardMouse : kGamepad;
    }

    int current = 0;

    // The place of the open sub tab among those shown.
    for (int i = 0; i < count; ++i) {
        // This one is open.
        if (ids[i] == s.controls_sub_tab) {
            current = i;
        }
    }

    const int picked =
        menu_sub_tabs(names, helps, count, current, static_cast<int>(menu::Id::KeyboardMouse));

    // Another sub tab picked: it opens at its top.
    if (picked != current) {
        s.controls_sub_tab = ids[picked];
        s.menu_motion.scroll_target = 0.0f;  // the other page from its top
    }

    // Hotkeys: OpenRAC's own keys and the menu's.
    if (s.controls_sub_tab == kHotkeys) {
        draw_tab(menu::Tab::Controls, where, hotkeys);
        return true;
    }

    // Keyboard and mouse: its panel, then the freecam's keys.
    if (s.controls_sub_tab == kKeyboardMouse) {
        // Its panel's first card (the presets, the reset) right under the sub tabs, as the
        // launcher's page has them; its own sections follow with their headings.
        ImGui::Dummy(ImVec2(0.0f, dp(16.0f)));
        card_begin();
        draw_entry(menu::Id::KeyboardMouse, where);
        card_end();
        // The freecam's keys, after the game's.
        draw_tab(menu::Tab::Controls, where, [](std::string_view section) {
            return section == kFreecam;
        });
        return true;
    }

    // No sub tabs: everything but the hotkeys on one page.
    if (!kbm_shown) {
        draw_tab(menu::Tab::Controls, where, [](std::string_view section) {
            return !hotkeys(section);
        });
        return true;
    }

    const std::string_view kbm = menu::entry(menu::Id::KeyboardMouse).section;

    draw_tab(menu::Tab::Controls, where, [kbm](std::string_view section) {
        return before_gyro(section) && section != kbm;
    });
    keyboard_mouse_gyro();
    draw_tab(menu::Tab::Controls, where, [kbm](std::string_view section) {
        return !before_gyro(section) && section != kbm && !hotkeys(section);
    });

    return true;
}

int mod_menu_count() {
    return static_cast<int>(mods::developer_menus().size());
}

std::string mod_menu_title(int index) {
    const auto& menus = mods::developer_menus();

    return index >= 0 && index < static_cast<int>(menus.size())
               ? menus[static_cast<std::size_t>(index)].title
               : std::string();
}

// A mod's menu: its items without a group on one card, then a heading and a card for each group,
// in the order they first come. A press queues the item's action for the mod; a switch is turned
// over and a choice moved at once (1.19), the game paused as it is, and queue it too.
void draw_mod_menu(int index) {
    const auto& menus = mods::developer_menus();

    // An index past the mods' menus draws nothing.
    if (index < 0 || index >= static_cast<int>(menus.size())) {
        return;
    }

    const mods::DeveloperMenu& menu = menus[static_cast<std::size_t>(index)];
    // The mods' icons (touch_icon), for the rows that show one (1.28), when they changed.
    // The icons' generation last taken; ~0 until the first.
    static unsigned icons_known = ~0u;

    // New or changed icons since the last frame go to the menu's atlas.
    if (mods::touch::Snapshot icons = mods::touch::snapshot(icons_known); icons.files) {
        renderer::ui::menu_icons::set(icons.icons);
        icons_known = icons.generation;
    }

    // Draws one item as its row and handles its press, on the menu's thread.
    const auto row = [&](const mods::DeveloperMenuItem& item) {
        const std::string label =
            item.shortcut.empty() ? item.label : std::format("{}  ({})", item.label, item.shortcut);
        // Its look (developer_menu_look): dim when locked, an icon, a progress bar.
        const ImU32 ink = item.locked ? ui().dim : ui().text;
        RowExtra extra;
        extra.progress = item.progress;
        extra.dim = item.locked;

        // An item with a known icon draws it before its label, white and its accent.
        if (const auto icon = renderer::ui::menu_icons::find(item.icon)) {
            const auto texture = static_cast<ImTextureID>(renderer::ui::menu_icons::texture());
            const ImU32 accent = item.locked ? ui().dim : ui().amber;

            // menu_row calls this while drawing the row.
            extra.icon =
                [icon = *icon, texture, ink, accent](ImDrawList* list, ImVec2 a, float size) {
                    const ImVec2 b(a.x + size, a.y + size);
                    const auto& w = icon.white;
                    const auto& o = icon.accent;
                    list->AddImage(texture, a, b, ImVec2(w.u0, w.v0), ImVec2(w.u1, w.v1), ink);
                    list->AddImage(texture, a, b, ImVec2(o.u0, o.v0), ImVec2(o.u1, o.v1), accent);
                };
        }

        // Only a row with an icon or a bar needs the extra.
        const RowExtra* more = extra.icon || extra.progress >= 0.0f ? &extra : nullptr;
        // A row the cursor still reaches, drawn dim, its value at the right: a locked one refuses
        // a press, a row to read takes none (a disabled switch or choice would be passed over).
        // Draws a row the cursor reaches but that changes nothing; true when it was pressed.
        const auto still_row = [&](const std::string& value) {
            const float value_width = value.empty() ? 0.0f : ImGui::CalcTextSize(value.c_str()).x;
            const ImU32 value_ink = item.locked ? ui().dim : ui().gold;
            RowRight right;

            // A value to show goes at the row's right.
            if (!value.empty()) {
                // menu_row calls this while drawing the row.
                right = [&value, value_width, value_ink](ImDrawList* list, ImVec2 at) {
                    list->AddText(
                        ImVec2(at.x - value_width, at.y - ImGui::GetFontSize() * 0.5f),
                        value_ink,
                        value.c_str()
                    );
                };
            }

            extra.quiet = true;
            const bool pressed = menu_row(label.c_str(), ink, right, value_width, nullptr, &extra);

            // A locked row refuses a press with the Denied sound.
            if (pressed && item.locked) {
                menu_sound(MenuSound::Denied);
            }

            return pressed;
        };
        ImGui::PushID(&item);

        // A locked switch or choice is drawn as a press row that shows its value.
        switch (item.locked && item.kind != mods::MenuItemKind::Press ? mods::MenuItemKind::Press
                                                                      : item.kind) {
            case mods::MenuItemKind::Switch:
                // A press turns the switch over for the mod.
                if (menu_switch(label.c_str(), item.value != 0, true, more)) {
                    mods::set_developer_menu_value(menu.mod, item.action, item.value != 0 ? 0 : 1);
                }

                break;
            case mods::MenuItemKind::Choice: {
                const int last = static_cast<int>(item.values.size()) - 1;
                const int at = std::clamp(item.value, 0, last);

                // A move sends the new value to the mod.
                if (const int by = menu_choice(
                        label.c_str(),
                        item.values[static_cast<std::size_t>(at)],
                        at > 0,
                        at < last,
                        true,
                        nullptr,
                        more
                    )) {
                    // menu_choice moves no value past either end.
                    mods::set_developer_menu_value(menu.mod, item.action, at + by);
                }

                break;
            }
            case mods::MenuItemKind::Press: {
                // A locked switch or choice shows its state as text: "On", "Off", its value.
                std::string value = item.look_value;

                // A switch shows On or Off; a choice its value, kept in range.
                if (item.kind == mods::MenuItemKind::Switch) {
                    value = item.value != 0 ? "On" : "Off";
                } else if (item.kind == mods::MenuItemKind::Choice && !item.values.empty()) {
                    value = item.values[static_cast<std::size_t>(
                        std::clamp(item.value, 0, static_cast<int>(item.values.size()) - 1)
                    )];
                }

                // A locked row or one to read is drawn still.
                if (item.locked || item.info) {
                    still_row(value);
                    break;
                }

                // Its value at the right in the accent's gold, as the Game tab's.
                const float value_width =
                    value.empty() ? 0.0f : ImGui::CalcTextSize(value.c_str()).x;
                RowRight right;

                // A value to show goes at the row's right.
                if (!value.empty()) {
                    // menu_row calls this while drawing the row.
                    right = [&value, value_width](ImDrawList* list, ImVec2 at) {
                        list->AddText(
                            ImVec2(at.x - value_width, at.y - ImGui::GetFontSize() * 0.5f),
                            ui().gold,
                            value.c_str()
                        );
                    };
                }

                // A press queues the item's action for the mod.
                if (menu_row(label.c_str(), ink, right, value_width, nullptr, &extra)) {
                    mods::queue_developer_menu_action(menu.mod, item.action);
                }

                break;
            }
        }

        ImGui::PopID();

        // A mod's item has no help of the catalog's.
        if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
            s.menu_hover = -1;
        }
    };
    // Whether any item has no group: those go first, on a card under the menu's title.
    const bool loose = std::any_of(menu.items.begin(), menu.items.end(), [](const auto& item) {
        return item.group.empty();
    });

    // The items with no group, under the menu's title.
    if (loose) {
        menu_heading(menu.title.c_str());
        card_begin();

        // Only the items with no group.
        for (const auto& item : menu.items) {
            // This item has no group.
            if (item.group.empty()) {
                row(item);
            }
        }

        card_end();
    }

    // Each group, in the order its first item comes.
    for (std::size_t i = 0; i < menu.items.size(); ++i) {
        const std::string& group = menu.items[i].group;

        // The first item of a group not seen before.
        const bool first = !group.empty()
                           && std::none_of(
                               menu.items.begin(),
                               menu.items.begin() + static_cast<std::ptrdiff_t>(i),
                               [&](const auto& prior) { return prior.group == group; }
                           );

        // A group already drawn.
        if (!first) {
            continue;
        }

        menu_heading(group.c_str());
        card_begin();

        // The group's items on its card.
        for (const auto& item : menu.items) {
            // This item is in the group.
            if (item.group == group) {
                row(item);
            }
        }

        card_end();
    }
}

}  // namespace openrac::frontend::debug_overlay
