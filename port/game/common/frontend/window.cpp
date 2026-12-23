// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The window's own side of the frontend, a slice of frontend/state.h: the player's display settings
// applied to the window (apply_settings), and the window's events and keys, which the game never
// sees (window_key).
//
// The window's opening (open), its icon and the Linux desktop entries are in frontend.cpp: they
// read the icon's bytes through an extern "C" declaration, which a new C++ file may only hold when
// it is named for a C contract (CODING_CONVENTIONS.md, section 14).

#include <cmath>
#include <format>
#include <string>
#include <utility>

#include <SDL3/SDL.h>

#include "common/log.h"
#include "debug_overlay.h"
#include "frontend.h"
#include "frontend/shortcuts.h"
#include "game/common/frontend/state.h"
#include "program/program.h"
#include "renderer/gl/gl.h"
#include "settings.h"

namespace openrac::frontend {

namespace {

// A window the player sizes: never on Android, where the game covers the screen whatever the
// settings say (Window::set_display_mode).
bool windowed() {
#if defined(__ANDROID__)
    return false;
#else
    return g->display_mode == settings::DisplayMode::Windowed;
#endif
}

// Whether the window's renderer supports HDR output.
bool renderer_has_hdr() {
    return g->window->gl_api() == platform::GlApi::Vulkan;
}

// The renderer HDR output needs, named in the log and the HDR status line.
#if defined(__APPLE__)
constexpr const char* kHdrRenderer = "Metal";
#else
constexpr const char* kHdrRenderer = "Vulkan";
#endif

// The window's own events, which the game never sees: the window moved to another display or its
// display changed mode (the refresh rate is read again), it was sized (the size is kept for the
// next start), it lost or got the keyboard (the player's "mute in the background").
void window_event(const SDL_Event& event) {
    // Only the window's events are handled here; every other event passes through.
    switch (event.type) {
        // Another display or display mode: the refresh rate is read again at the next frame.
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
        case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
        case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
        case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
            pacing.interval_stale = true;

            // A window moved to another display may move to one with other HDR.
            if (event.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED) {
                apply_hdr();
            }

            break;
        // The window was sized: its new size is the start size of the next run.
        case SDL_EVENT_WINDOW_RESIZED:
            // Remembered in memory; written with the next setting saved and when the window closes.
            // A full screen size, or one under 320 by 240, is not kept.
            if (windowed() && event.window.data1 >= 320 && event.window.data2 >= 240) {
                settings::get().window_width = event.window.data1;
                settings::get().window_height = event.window.data2;
            }

            break;
        // The window lost or got the keyboard: the player's "mute in the background" follows.
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            g->muted = event.type == SDL_EVENT_WINDOW_FOCUS_LOST;
            break;
        // Back from the background (a phone's app switch): the sound device starts fresh.
        case SDL_EVENT_DID_ENTER_FOREGROUND:
            program::reopen_sound();
            break;
        // The display's HDR turned on or off, or another display: HDR output follows (On).
        case SDL_EVENT_WINDOW_HDR_STATE_CHANGED:
            apply_hdr();
            break;
        // Every other event is not the window's.
        default:
            break;
    }

    const bool muted = g->muted && settings::get().mute_unfocused;

    settings::set_muted(muted);
}

// The enhanced graphics key: turns them on or off, unless a mod greys the option out or the
// renderer cannot draw them.
void toggle_enhanced_graphics() {
    // A mod greys the option out: the key is taken and does nothing.
    if (debug_overlay::option_off(menu::Id::EnhancedGraphics)) {
        return;
    }

    // The renderer cannot draw them: the player is told why nothing changes.
    if (!enhanced_graphics_available()) {
        debug_overlay::notify({
            .id = "enhanced",
            .title = "Enhanced graphics are not available",
            .text = "They need the Vulkan renderer.",
            .tone = debug_overlay::Tone::Warning,
            .seconds = 6.0,
        });
        return;
    }

    auto& graphics = settings::get();

    graphics.enhanced_graphics = !graphics.enhanced_graphics;
    settings::save();
    log::info("enhanced graphics {}", graphics.enhanced_graphics ? "on" : "off");
}

// The volume keys: the volume up (`louder`) or down a tenth (10 of 100), unless a mod greys the
// option out.
void step_volume(bool louder) {
    // A mod greys the option out: the key is taken and does nothing.
    if (debug_overlay::option_off(menu::Id::Volume)) {
        return;
    }

    settings::set_volume(settings::get().volume + (louder ? 10 : -10));
    settings::save();
    log::info("volume {}", settings::get().volume);
}

// The full screen key: between the window and borderless full screen, unless a mod greys full
// screen or the display mode out.
void toggle_full_screen() {
    // A mod greys full screen or the display mode out: the key is taken and does nothing.
    if (debug_overlay::option_off(menu::Id::FullScreen)
        || debug_overlay::option_off(menu::Id::DisplayMode)) {
        return;
    }

    // Between the window and borderless full screen.
    settings::Settings& s = settings::get();

    s.display_mode = s.display_mode == settings::DisplayMode::Windowed
                         ? settings::DisplayMode::Borderless
                         : settings::DisplayMode::Windowed;
    settings::save();
    apply_settings();
}

}  // namespace

// The window as the player's settings want it: its display mode and display, its
// shape, and each swap waiting for a refresh or not. Called when they may have changed; all of
// them take effect at once (the frame's size, its samples and the textures' filter follow the
// settings by themselves, in draw_kept).
void apply_settings() {
    const settings::Settings& s = settings::get();

    // A new display mode or display is set on the window, and the refresh rate read again.
    if (s.display_mode != g->display_mode || s.monitor != g->monitor) {
        g->window->set_display_mode(window_mode(s.display_mode), s.monitor);
        g->display_mode = s.display_mode;
        g->monitor = s.monitor;
        pacing.interval_stale = true;
        // A change of mode may leave the driver's swap interval at its default: asked again below.
        // The ternary records the other interval, so the check below finds a change.
        g->swap_asked = wanted_swap() == platform::SwapInterval::Immediate
                            ? platform::SwapInterval::VSync
                            : platform::SwapInterval::Immediate;
    }

    // A new picture shape is kept, and the window takes it.
    if (s.aspect != g->aspect || s.aspect_custom_x != g->aspect_custom_x
        || s.aspect_custom_y != g->aspect_custom_y) {
        g->aspect = s.aspect;
        g->aspect_custom_x = s.aspect_custom_x;
        g->aspect_custom_y = s.aspect_custom_y;
        // A window takes the picture's new shape, at the height it has.
        int w = 0;
        int h = 0;

        // Only a window the player sizes, with a shape of its own and a size SDL can read.
        if (windowed() && s.aspect != settings::Aspect::Window
            && SDL_GetWindowSize(g->window->sdl(), &w, &h) && h > 0) {
            SDL_SetWindowSize(
                g->window->sdl(),
                static_cast<int>(
                    std::lround(static_cast<float>(h) * settings::aspect_ratio(s, w, h))
                ),
                h
            );
        }
    }

    // A swap interval other than the one asked last is asked on the graphics thread.
    if (wanted_swap() != g->swap_asked) {
        g->swap_asked = wanted_swap();
        run_graphics([] { g->swap = g->window->set_swap_interval(g->swap_asked); });
        pacing.last_swap = {};
    }

    g->window->set_low_latency(s.low_latency_frames);
    apply_hdr();
}

void apply_hdr() {
    const settings::Settings& s = settings::get();
    const hdr::Display display = g->window->hdr_display();

    g->hdr_display = display;
    // macOS's EDR is linear (scRGB); HDR10 elsewhere, where it costs half the bandwidth.
#if defined(__APPLE__)
    constexpr bool kPreferScrgb = true;
#else
    constexpr bool kPreferScrgb = false;
#endif
    const hdr::Output wanted = hdr::wanted_output(s.hdr, display, kPreferScrgb);
    hdr::Levels levels = hdr::resolve_levels(s.hdr_paper_white, s.hdr_peak, display);

    levels.look =
        hdr::look_from_percent(s.hdr_highlights, s.hdr_sdr_hue, s.hdr_sdr_chroma, s.hdr_blowout);
    // Said once: HDR asked for where it cannot be had.
    static bool said = false;

    // HDR asked for and not said yet: why it cannot be had, if it cannot.
    if (s.hdr != hdr::Mode::Off && !said) {
        // The renderer in use has no HDR output.
        if (!renderer_has_hdr()) {
            log::info("HDR output needs {}; the picture stays SDR", kHdrRenderer);
            said = true;
        } else if (!g->hdr_at_start) {
            // HDR output is set up only at the start, so turning it on later waits for a restart.
            log::info("HDR output was off at start; it takes effect at the next start");
            said = true;
        }
    }

    g->window->set_hdr(wanted, levels);
    // In the log when it changes (settings are put into effect again on every change).
    static std::string last;

    // HDR on, and a status other than the one logged last.
    if (std::string status = hdr_status(); s.hdr != hdr::Mode::Off && status != last) {
        log::info("HDR: {}", status);
        last = std::move(status);
    }
}

std::string hdr_status() {
    const hdr::Display& d = g->hdr_display;
    std::string screen;

    // What the display says it shows, from the least known to the most.
    if (!d.known) {
        screen = "the system does not say whether the display shows HDR";
    } else if (d.relative) {
        // A display that gives HDR as headroom over SDR white (macOS's EDR).
        screen = std::format("the display gives {:.1f}x SDR white for HDR", d.headroom);
    } else if (d.hdr_enabled) {
        // HDR10, with its peak when the display gives one.
        screen = d.peak_nits > 0.0f
                     ? std::format("the display shows HDR10, peak {:.0f} nits", d.peak_nits)
                     : std::string("the display shows HDR10");
    } else {
        // The display is known to show SDR.
        screen = "the display shows no HDR";
    }

    const hdr::Output shown = g->window->hdr_output();

    // SDR is named as such; an HDR output by its format's name.
    std::string sent = shown == hdr::Output::Sdr ? std::string("Sending SDR")
                                                 : std::format("Sending {}", hdr::name(shown));

    // HDR asked for: the reason it is not sent, when it is not.
    if (settings::get().hdr != hdr::Mode::Off) {
        // The renderer in use has no HDR output.
        if (!renderer_has_hdr()) {
            sent += std::format(" (HDR needs {})", kHdrRenderer);
        } else if (!g->hdr_at_start) {
            // HDR was off at start; it is set up only then.
            sent += " (HDR from the next start)";
        } else if (shown == hdr::Output::Sdr && !g->window->hdr_offered()) {
            // The swap chain offers no HDR format on this screen.
            sent += " (the screen offers no HDR format)";
        }
    }

    return sent + "; " + screen + ".";
}

// The window's own keys (frontend/shortcuts.h, changed in Controls, Hotkeys): full screen and
// the window, the port's volume down and up a tenth, the frame counter, the texture pack shown or
// hidden to compare it with the game's, and enhanced graphics; none of them while a mod greys its
// option out (option_off).
// True when the event was one of them.
bool window_key(const SDL_Event& event) {
    window_event(event);
    if (debug_overlay::chat_captures()) {
        return false;
    }

    // Only a key's first press: a held key's repeats do not toggle again.
    if (event.type != SDL_EVENT_KEY_DOWN || event.key.repeat) {
        return false;
    }

    using debug_overlay::option_off;
    using shortcuts::hit;
    using SId = shortcuts::Id;

    // The texture pack shown or hidden.
    if (hit(SId::TexturePack, event.key)) {
        debug_overlay::toggle_texture_pack();
        return true;
    }

    // The frame counter steps to its next mode, saved at once.
    // The frame counter, as the Video options' row. During an online match F2 is the Players
    // roster's (debug_overlay::event opens it), so a frame counter left on F2 waits for the end.
    if (hit(SId::FrameCounter, event.key) && !debug_overlay::chat_roster_key(event)) {
        // A mod greys the option out: the key is taken and does nothing.
        if (option_off(menu::Id::FrameCounter)) {
            return true;
        }

        settings::step_frame_counter(1);
        settings::save();
        return true;
    }

    // Enhanced graphics on or off, where the renderer has them.
    if (hit(SId::EnhancedGraphics, event.key) && gl::enhanced_rendering_available()) {
        toggle_enhanced_graphics();
        return true;
    }

    const bool louder = hit(SId::VolumeUp, event.key);

    // The volume up or down a tenth (10 of 100).
    if (louder || hit(SId::VolumeDown, event.key)) {
        step_volume(louder);
        return true;
    }

    // The last of the window's keys; any other key is not the window's.
    if (!hit(SId::FullScreen, event.key)) {
        return false;
    }

    toggle_full_screen();

    return true;
}

}  // namespace openrac::frontend
