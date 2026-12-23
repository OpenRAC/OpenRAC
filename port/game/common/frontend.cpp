// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Part of frontend.h's window: opening and closing it, the full-screen pictures shown straight to
// it (show_picture), the notes the game's draws leave for the frame (mobys_drawn, world_drawn), and
// the text lookup for the port's own rows. It also holds the frontend's shared state and the small
// helpers frontend/state.h declares from here. The rest of frontend.h is in frontend/*.cpp.

#include "frontend.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

#include "common/breadcrumbs.h"
#include "common/env.h"
#include "common/log.h"
#include "common/stats.h"
#include "debug_menu.h"
#include "debug_overlay.h"
#include "enhanced/game/scripted_moby_colour.h"
#include "exit_menu.h"
#include "frame_pacing.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/pacing.h"
#include "game/common/frontend/scene_frame_internal.h"
#include "game/common/frontend/state.h"
#include "game/common/frontend/ui_images.h"
#include "game/common/key_labels.h"
#include "game/common/particle_texture_cache.h"
#include "game/common/profile.h"
#include "mod_menu.h"
#include "mod_overlay.h"
#include "mod_ui.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "options_menu.h"
#include "platform/gpu_driver.h"
#include "platform/input.h"
#include "platform/key_layout.h"
#include "platform/launcher_session.h"
#include "platform/performance_hint.h"
#include "platform/pump.h"
#include "platform/window.h"
#include "renderer/direct/direct.h"
#include "renderer/effects/effects.h"
#include "renderer/effects/shadows.h"
#include "renderer/frame/colour_transfer.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/gl_stats.h"
#include "renderer/gl/gl_warmup.h"
#include "renderer/gl/precise_depth.h"
#include "renderer/renderer.h"
#include "renderer/textures/pcsx2_pack.h"
#include "renderer/textures/texture_pack.h"
#include "renderer/textures/texture_pool.h"
#include "renderer/ui/fps_counter.h"
#include "renderer/ui/picture_bars.h"
#include "renderer/ui/touch_overlay.h"
#include "scene/hero_shadow.h"
#include "scene/level.h"
#include "scene/level_renderer.h"
#include "scene/moby_pose.h"
#include "scene/moby_shadow.h"
#include "scene/screenshot.h"
#include "settings.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

extern "C" int openrac_game_loaded_overlay(void);

#include <stb_image.h>

// NOLINTBEGIN(readability-identifier-naming): cmake/Games.cmake generates these C symbols by name
extern "C" {
extern const unsigned char openrac_icon_png[];
extern const unsigned int openrac_icon_png_size;
}
// NOLINTEND(readability-identifier-naming)

// The game's name and version, "Ratchet & Clank (PAL)" (cmake/Games.cmake).
#ifndef OPENRAC_GAME_TITLE
#define OPENRAC_GAME_TITLE "OpenRAC"
#endif

namespace openrac::frontend {

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the frontend's free functions carry no state pointer (11.4)

// The frontend's state (frontend/state.h).
std::unique_ptr<State> g;

// When frames reach the display (frontend/state.h).
Pacing pacing;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the value `var` was set to as a string of its own, or nothing when it is unset. For the
// reads below that hand the value to the C library (a file to open, a script for sscanf), which
// wants a string that ends in a NUL: env::value's view need not.
std::optional<std::string> env_string(env::Var var) {
    const std::optional<std::string_view> found = env::value(var);

    // An unset variable stays nothing, which differs from the empty string.
    if (!found) {
        return std::nullopt;
    }

    return std::string(*found);
}

// Returns the frame number `var` names, read as std::strtoull reads it, or nothing when it is
// unset. The frame numbers (OPENRAC_DUMP_RAM, OPENRAC_FX_DUMP, OPENRAC_SHOT_FROM) have always been
// read so: env::integer reads as std::strtoll, which differs for a negative value past -2^63
// (strtoull wraps it to a frame number, strtoll holds it to -2^63).
std::optional<std::uint64_t> env_frame(env::Var var) {
    const std::optional<std::string> text = env_string(var);

    // An unset variable names no frame.
    if (!text) {
        return std::nullopt;
    }

    // Frame numbers are written in base 10.
    return std::strtoull(text->c_str(), nullptr, 10);
}

// Returns OPENRAC_SHOT read, once. EVERY is read as std::atoll read it (std::strtoll), and a
// negative one wraps to a large period, as it always did.
const Shots& shots() {
    static const Shots read = [] {
        Shots result;
        const std::optional<std::string_view> value = env::value(env::Var::Shot);

        // Without a ':' there is no path to write to, and no shot.
        const std::size_t colon = value ? value->find(':') : std::string_view::npos;

        // A shot needs a path after the colon; EVERY is the number before it.
        if (colon != std::string_view::npos) {
            result.every = static_cast<std::uint64_t>(env::read_integer(value, 10, 0));
            result.prefix = std::string(value->substr(colon + 1));
        }

        return result;
    }();

    return read;
}

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the frontend's free functions carry no state pointer (11.4)

// Where a scripted run is (frontend/state.h).
Route g_route;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Whether Start would skip what is playing now: a level's in-game scene (mode 2), or the flight
// between planets (the boot program's mode 6).
bool skippable() {
    return (g_route.level >= 0 && g_route.mode == 2) || (g_route.level < 0 && g_route.mode == 6);
}

namespace {

// The shape shown now instead of the player's `aspect`, if any: a movie's (set_movie_playing), or
// the widest a cutscene is shown in (Kept::scene_aspect).
std::optional<float> own_aspect(float aspect) {
    // A movie has its own shape, whatever the player's.
    if (g != nullptr && g->movie_playing) {
        return movie_aspect(aspect);
    }

    // The tick kept decides, so the frames drawn between ticks keep its shape. A narrower picture
    // keeps its own.
    return g != nullptr && g->kept && g->kept->scene_aspect && *g->kept->scene_aspect < aspect
               ? g->kept->scene_aspect
               : std::nullopt;
}

}  // namespace

float picture_aspect(int window_width, int window_height) {
    const float aspect = settings::aspect_ratio(settings::get(), window_width, window_height);

    return own_aspect(aspect).value_or(aspect);
}

Box picture_box(int window_width, int window_height) {
    const float aspect = settings::aspect_ratio(settings::get(), window_width, window_height);
    const Box picture = frame_box(window_width, window_height, aspect);
    const std::optional<float> own = own_aspect(aspect);

    // A shape of its own stays inside the player's picture.
    return own ? box_inside(picture, *own) : picture;
}

PicturePlace picture_place(int window_width, int window_height) {
    return {
        picture_box(window_width, window_height),
        window_width,
        window_height,
        settings::get().picture_bars == settings::PictureBars::Blurred
    };
}

// The development switches that keep one frame a tick whatever the settings say.
bool one_frame_a_tick() {
    static const bool on = env::flag(env::Var::Uncapped) || env::flag(env::Var::NoBlend);

    return on;
}

// Whether a swap waits for a refresh: the player's vsync setting, when frames are drawn between
// ticks. With one frame a tick (the "Original" frame rate, a rate as fast as the tick's;
// OPENRAC_UNCAPPED, OPENRAC_NO_BLEND) nothing waits for the display: the tick paces the frames,
// and 50 of them a second each held for a refresh of a 60 or 120 Hz display would hold the tick
// up with them.
platform::SwapInterval wanted_swap() {
    const settings::Settings& s = settings::get();

    // The tick paces these frames, or the player turned vsync off: no swap waits.
    if (!interpolating() || s.vsync == settings::VSync::Off) {
        return platform::SwapInterval::Immediate;
    }

    // Adaptive vsync shows a late frame at once instead of holding it a refresh.
    return s.vsync == settings::VSync::Adaptive ? platform::SwapInterval::Adaptive
                                                : platform::SwapInterval::VSync;
}

platform::DisplayMode window_mode(settings::DisplayMode mode) {
    // The settings' modes map one to one onto the platform's.
    switch (mode) {
        // A window covering the desktop.
        case settings::DisplayMode::Borderless:
            return platform::DisplayMode::Borderless;
        // Windowed, and Count, which no setting holds: a window, returned below.
        case settings::DisplayMode::Windowed:
        case settings::DisplayMode::Count:
            break;
    }

    return platform::DisplayMode::Windowed;
}

// OPENRAC_HDR_FRAME: every 60th frame, how much of the HDR frame (half floats) lies above white
// and its brightest value, in the log. A frame that is not in half floats is not read.
void log_hdr_frame(unsigned framebuffer, int width, int height) {
    using namespace gl;
    static int frames = 0;

    // Off unless asked; only every 60th frame is read, which keeps the log short.
    if (!env::flag(env::Var::HdrFrame) || ++frames % 60 != 0 || width <= 0 || height <= 0) {
        return;
    }

    // Four floats a pixel; -1 marks a frame the read left unfilled.
    std::vector<float> pixels(static_cast<std::size_t>(width) * height * 4, -1.0f);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_FLOAT, pixels.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    std::size_t above = 0;
    std::size_t below = 0;
    float brightest = 0.0f;

    // Counts pixels past white and below black, with a margin of 1/512 for rounding.
    for (std::size_t n = 0; n < pixels.size(); n += 4) {
        const float m = std::max({pixels[n], pixels[n + 1], pixels[n + 2]});

        above += m > 1.0f + 1.0f / 512.0f ? 1 : 0;
        below += std::min({pixels[n], pixels[n + 1], pixels[n + 2]}) < -1.0f / 512.0f ? 1 : 0;
        brightest = std::max(brightest, m);
    }

    // A frame still as filled was not read: it is not in half floats.
    if (pixels[0] < 0.0f && brightest == 0.0f) {
        return;  // not read: an 8-bit frame
    }

    const double count = static_cast<double>(pixels.size()) / 4.0;

    log::info(
        "hdr frame {}: {:.2f}% of pixels above white, brightest {:.3f}, {:.3f}% below black",
        frames,
        100.0 * static_cast<double>(above) / count,
        brightest,
        100.0 * static_cast<double>(below) / count
    );
}

// Shows `framebuffer` (width x height) at `place` in the window, bars around it; `flip`: its first
// row is the top (an uploaded picture) rather than the bottom (a rendered frame).
// NOLINTNEXTLINE(readability-function-size): its parameters are declared in frontend/state.h, which interpolation.cpp calls
void present(unsigned framebuffer, int width, int height, const PicturePlace& place, bool flip) {
    using namespace gl;
    namespace bars = renderer::ui::picture_bars;
    const Box& box = place.box;
    const bars::Shown shown{
        framebuffer,
        width,
        height,
        place.window_width,
        place.window_height,
        {box.x, box.y, box.width, box.height},
        flip
    };

    // The bars' blur is made before the window is drawn into: on a tiled GPU a pass between the
    // window's copies would store and load the whole window again.
    if (place.blurred_bars) {
        bars::prepare(shown);
    } else {
        bars::release();
    }

    // Only a rendered frame is an HDR frame to measure; an uploaded picture is not.
    if (!flip) {
        log_hdr_frame(framebuffer, width, height);
    }

    // A flipped picture's first row is the top, so its box's rows swap.
    const int y0 = flip ? box.y + box.height : box.y;
    const int y1 = flip ? box.y : box.y + box.height;

    renderer::blit_colour(
        "window picture",
        framebuffer,
        0,
        {{0, 0},
         {width, height},
         {box.x, y0},
         {box.x + box.width, y1},
         true,
         std::array{0.0f, 0.0f, 0.0f, 1.0f}}
    );

    // Black is what the copy left around the picture.
    if (place.blurred_bars) {
        bars::draw(shown);
    }
}

// OpenRAC's icon on the window (the taskbar's, and the title bar's where there is one): the
// launcher's picture, embedded by cmake/Games.cmake.
void set_window_icon(platform::Window& window) {
    int width = 0;
    int height = 0;
    int channels = 0;

    // stb is asked for 4 channels, RGBA.
    unsigned char* rgba = stbi_load_from_memory(
        openrac_icon_png, static_cast<int>(openrac_icon_png_size), &width, &height, &channels, 4
    );

    // An icon that does not decode leaves the system's own.
    if (rgba == nullptr) {
        return;
    }

    window.set_icon(rgba, width, height);
    stbi_image_free(rgba);
}

// Android is Linux too, but has no desktop to show icons or entries.
#if (defined(__linux__) && !defined(__ANDROID__)) || defined(__FreeBSD__)
namespace {

// Whether the file at `path` already holds the `size` bytes of `data`. A file that cannot be read,
// or reads short, does not.
bool holds_bytes(const std::filesystem::path& path, const void* data, std::size_t size) {
    std::error_code ec;

    // Only a file of the same size may already hold these bytes.
    if (!std::filesystem::exists(path, ec) || std::filesystem::file_size(path, ec) != size) {
        return false;
    }

    std::ifstream current(path, std::ios::binary);

    // A file that cannot be read is written over.
    if (!current) {
        return false;
    }

    std::vector<char> buffer(size);

    // A short read counts as different.
    if (!current.read(buffer.data(), static_cast<std::streamsize>(size))) {
        return false;
    }

    // The same bytes: the desktop's caches need no refresh.
    return std::memcmp(buffer.data(), data, size) == 0;
}

// Writes `size` bytes of `data` to `path`, making its folders. True when the file changed; false
// when it already held those bytes or cannot be written.
bool write_file_if_changed(const std::filesystem::path& path, const void* data, std::size_t size) {
    // A file that already holds these bytes is not written.
    if (holds_bytes(path, data, size)) {
        return false;
    }

    std::error_code ec;

    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);

    // A file that cannot be created is left as it was.
    if (!out) {
        return false;
    }

    out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));

    return out.good();
}

// Writes the game's icon under `icon_dir`, named for `app_id` and for `prog_id`. True when either
// file changed.
bool write_icons(
    const std::filesystem::path& icon_dir, const std::string& app_id, const std::string& prog_id
) {
    bool changed = false;

    // A build without an embedded icon writes none.
    if (openrac_icon_png_size > 0) {
        changed |= write_file_if_changed(
            icon_dir / (app_id + ".png"), openrac_icon_png, openrac_icon_png_size
        );
        changed |= write_file_if_changed(
            icon_dir / (prog_id + ".png"), openrac_icon_png, openrac_icon_png_size
        );
    }

    return changed;
}

// Returns the running program's path for the desktop entry, or `prog_id` (run through PATH) when
// /proc cannot say.
std::filesystem::path program_path(const std::string& prog_id) {
    std::error_code ec;
    std::filesystem::path exe_path = std::filesystem::canonical("/proc/self/exe", ec);

    // Without /proc, the entry runs the program by its name through PATH.
    if (ec || exe_path.empty()) {
        exe_path = prog_id;
    }

    return exe_path;
}

// Builds a .desktop entry that runs `exe_path` with the icon `app_id` and whose StartupWMClass is
// `wm_class`; `hidden` keeps it out of the menus.
std::string desktop_entry(
    const std::filesystem::path& exe_path,
    const std::string& app_id,
    const std::string& wm_class,
    bool hidden
) {
    std::string entry = "[Desktop Entry]\n";

    entry += "Type=Application\n";
    entry += "Name=";
    entry += OPENRAC_GAME_TITLE;
    entry += "\nComment=Play ";
    entry += OPENRAC_GAME_TITLE;
    entry += " with OpenRAC\n";
    entry += "Exec=\"";
    entry += exe_path.string();
    entry += "\"\n";
    entry += "Icon=" + app_id + "\n";
    entry += "Terminal=false\n";
    entry += "Categories=Game;\n";
    entry += "StartupNotify=true\n";
    entry += "StartupWMClass=" + wm_class + "\n";

    // The entry for the program's own name stays out of the menus.
    if (hidden) {
        entry += "NoDisplay=true\n";
    }

    return entry;
}

// Refreshes the desktop's caches: the icon cache under `icons_base` when the icons changed, and
// the desktop's database for `app_dir` and KDE's cache when entries or icons did.
void refresh_desktop_caches(
    const std::filesystem::path& icons_base,
    const std::filesystem::path& app_dir,
    bool icons_changed,
    bool entries_changed
) {
    // Refresh system caches if files were added or modified
    if (icons_changed) {
        // std::system(nullptr) says whether there is a shell to run the command.
        if (std::system(nullptr)) {
            const std::string cmd =
                "gtk-update-icon-cache -f -t \"" + icons_base.string() + "\" >/dev/null 2>&1 &";
            (void)std::system(cmd.c_str());
        }
    }

    // The desktop's database and KDE's cache learn of changed entries and icons.
    if (entries_changed || icons_changed) {
        // std::system(nullptr) says whether there is a shell to run the commands.
        if (std::system(nullptr)) {
            const std::string cmd1 =
                "update-desktop-database \"" + app_dir.string() + "\" >/dev/null 2>&1 &";
            (void)std::system(cmd1.c_str());
            const std::string cmd2 = "kbuildsycoca6 >/dev/null 2>&1 &";

            (void)std::system(cmd2.c_str());
        }
    }
}

// Writes the game's icon and .desktop entries under ~/.local/share, so Linux desktops show the
// game's icon, and refreshes the desktop's caches when they changed.
void ensure_linux_desktop_integration(const std::string& game_id) {
    const std::optional<std::string> home = env::system_variable("HOME");

    // Without a home folder there is nowhere to put the icon.
    if (!home || home->empty()) {
        return;
    }

    const std::filesystem::path home_path = *home;
    const std::filesystem::path icons_base = home_path / ".local/share/icons/hicolor";
    const std::filesystem::path app_dir = home_path / ".local/share/applications";

    bool entries_changed = false;

    // The game's icon for the desktop and taskbar (KDE Plasma, GNOME, etc.).
    // Wayland compositors identify windows by their app_id (dev.openrac.<game_id>)
    // and match them against .desktop files in ~/.local/share/applications/ and
    // icons in ~/.local/share/icons/hicolor/.
    const std::filesystem::path icon_dir = icons_base / "512x512/apps";
    const std::string app_id = "dev.openrac." + game_id;
    const std::string prog_id = "openrac-" + game_id;
    const bool icons_changed = write_icons(icon_dir, app_id, prog_id);

    // Resolve current executable path for desktop entry.
    const std::filesystem::path exe_path = program_path(prog_id);
    const std::string dev_entry = desktop_entry(exe_path, app_id, app_id, false);
    const std::string prog_entry = desktop_entry(exe_path, app_id, prog_id, true);

    entries_changed |=
        write_file_if_changed(app_dir / (app_id + ".desktop"), dev_entry.data(), dev_entry.size());
    entries_changed |= write_file_if_changed(
        app_dir / (prog_id + ".desktop"), prog_entry.data(), prog_entry.size()
    );
    refresh_desktop_caches(icons_base, app_dir, icons_changed, entries_changed);
}

}  // namespace
#endif

namespace {

// Hands the recorder its game images (openrac_frame_ui_item, _picture_image) from one cache,
// decoded once per content; a new tick lets the game's addresses hold something else.
void install_image_resolver() {
    recorder::set_image_resolver(
        [cache = std::make_shared<UiImageCache>(), tick = std::uint64_t{0}](
            std::span<const std::uint8_t> ram, const openrac_game_ui_image& image
        ) mutable {
            // A new tick lets the game's addresses hold new pictures, so the cache starts its next
            // tick.
            if (g && g->index != tick) {
                tick = g->index;
                cache->next_tick();
                cache->set_keep_indexed(renderer::pcsx2_pack::enabled());
            }
            return cache->find(ram, image);
        }
    );
}

// Takes `game_id`'s profile: what the renderer, the scene and the pad read from it.
void use_profile(const std::string& game_id) {
    g->render.game = game_id;
    g->render.profile = &host::game_profile(game_id);
    scene::set_moby_anim_fields(g->render.profile->moby_anim_fields());
    scene::set_moby_layer_records(g->render.profile->moby_layer_records());
    const auto [inner, span] = g->render.profile->stick_dead_zone();
    g->input.set_stick_dead_zone({inner, span});
}

// Names the program to the desktop and starts SDL's video, pads and sound. False, with `error`
// saying why, when SDL does not start.
bool start_sdl(const std::string& game_id, std::string& error) {
    // Before SDL starts: on Wayland the app id names the program to the desktop, and a machine
    // with two graphics cards is asked for the fast one.
    const std::string app_id = "dev.openrac." + game_id;
#if (defined(__linux__) && !defined(__ANDROID__)) || defined(__FreeBSD__)
    ensure_linux_desktop_integration(game_id);
#endif
    platform::set_app_metadata(OPENRAC_GAME_TITLE, app_id.c_str());
    platform::prefer_discrete_gpu();
    platform::prepare_gpu_driver();
#if defined(__ANDROID__)
    // Back opens and shuts the options drawer instead of leaving the game (debug_overlay.h), from
    // the first moment the window is there.
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
#endif
    g->sdl = std::make_unique<platform::Platform>(
        platform::kVideo | platform::kGamepad | platform::kAudio
    );

    // Without SDL's video, pads and sound there is no window to open.
    if (!g->sdl->ok()) {
        error = g->sdl->error();
        return false;
    }

    return true;
}

// Sets `config`'s size: the window as the player left it in `chosen`, else 1280 by 960 or a window
// of the picture's shape.
void size_window(platform::WindowConfig& config, const settings::Settings& chosen) {
    // A 4:3 window of 1280 by 960 until the settings say otherwise.
    config.width = 1280;
    config.height = 960;

    // The window opens as the player left it, unless that size is too small to use (under 320 by
    // 240).
    if (chosen.window_width >= 320 && chosen.window_height >= 240) {
        // The window as the player left it.
        config.width = chosen.window_width;
        config.height = chosen.window_height;
    } else if (chosen.aspect != settings::Aspect::Standard
               && chosen.aspect != settings::Aspect::Window) {
        // A window of the picture's shape.
        config.width =
            static_cast<int>(std::lround(static_cast<float>(config.height) * picture_aspect(0, 0)));
    }
}

// Sets `config`'s graphics from `chosen`: the display mode and monitor, the software renderer
// refused, HDR, and where the Vulkan device's work runs.
void choose_graphics(
    platform::WindowConfig& config, const settings::Settings& chosen, bool vulkan_on_game_thread
) {
    config.mode = window_mode(chosen.display_mode);
    config.display = chosen.monitor;
    // The game is drawn by a graphics card or not at all: a software rasteriser shows a level at a
    // few frames a second, which looks like a broken port (OPENRAC_SOFTWARE_GL=1: run it anyway).
    config.software = env::flag(env::Var::SoftwareGl) ? platform::SoftwareRenderer::Allow
                                                      : platform::SoftwareRenderer::Refuse;
    // HDR output may be turned on later only when it was not off at start (common/hdr.h).
    config.hdr = chosen.hdr != hdr::Mode::Off;
#if defined(OPENRAC_VULKAN)
    // HDR output needs the Vulkan renderer, so HDR at start picks it.
    if (config.hdr && config.gl_api != platform::GlApi::Vulkan) {
        log::info("HDR output is on: drawing with Vulkan, the renderer that has it");
        config.gl_api = platform::GlApi::Vulkan;
    }
#endif
    config.gpu_breadcrumbs = chosen.gpu_breadcrumbs;
    g->hdr_at_start = config.hdr;

    // When Vulkan does not run on the game's thread, the device's work goes to the render thread.
    if (!vulkan_on_game_thread) {
        config.vulkan_device_work = [](std::function<void()> job) {
            run_vulkan_graphics(std::move(job));
        };
    }
}

// Returns the window's config: the title, the size, the graphics, hidden when asked. A first start
// (not on Android) covers the screen unless `offscreen` or hidden.
platform::WindowConfig window_config([[maybe_unused]] bool offscreen, bool vulkan_on_game_thread) {
    platform::WindowConfig config;

    config.title = OPENRAC_GAME_TITLE;

    // A custom map's name goes in the title.
    if (openrac_game_map != nullptr) {
        config.title += std::string(" - ") + openrac_game_map->name;
    }

    // The game ticks 60 times a second (main.cpp, every version) and the window draws at the
    // display's, the frames between ticks moving the scene on (between), each shown at a refresh
    // when the player's vsync is on (wanted_swap).
    config.vsync = false;  // set below, as asked
    config.hidden = env::flag(env::Var::Hidden);
#if !defined(__ANDROID__)
    // A first start covers the screen; checks and tools (a hidden window, no real display) keep
    // their window.
    if (settings::first_start_display(config.hidden || offscreen)) {
        log::info("first start: the game covers the screen (display_mode = borderless)");
    }
#endif
    const settings::Settings& chosen = settings::get();

    size_window(config, chosen);
    choose_graphics(config, chosen, vulkan_on_game_thread);

    return config;
}

// Notes the display settings the window opened with, from `chosen`.
void keep_display_settings(const settings::Settings& chosen) {
    g->display_mode = chosen.display_mode;
    g->monitor = chosen.monitor;
    g->aspect = chosen.aspect;
    g->aspect_custom_x = chosen.aspect_custom_x;
    g->aspect_custom_y = chosen.aspect_custom_y;
}

// Sets up the newly opened window: the menus, the icon, the keys' names, the swap, low latency and
// HDR.
void set_up_window() {
    platform::install_app_menus(env::flag(env::Var::Developer));
    set_window_icon(*g->window);
    // The keys' names as the player's keyboard layout prints them (key_labels.h).
    platform::refresh_key_layout();
    keys::set_layout(&platform::key_layout_char);
    g->swap_asked = wanted_swap();
    g->swap = g->window->set_swap_interval(g->swap_asked);
    g->window->set_low_latency(settings::get().low_latency_frames);
    apply_hdr();
}

// The window's state for the log: offscreen, hidden, borderless fullscreen or windowed.
const char* window_state_name(bool offscreen, SDL_WindowFlags flags) {
    // An offscreen or dummy driver shows nothing.
    if (offscreen) {
        return "offscreen";
    }

    // A hidden window, then a fullscreen one.
    if ((flags & SDL_WINDOW_HIDDEN) != 0) {
        return "hidden";
    }

    return (flags & SDL_WINDOW_FULLSCREEN) != 0 ? "borderless fullscreen" : "windowed";
}

// Logs the window's state after the startup settings applied; the preferences can differ from it.
void log_display_startup(std::string_view driver, bool offscreen) {
    // Read SDL's window state after applying startup settings. The preferences can differ from it.
    SDL_Window* const window = g->window->sdl();
    const auto flags = SDL_GetWindowFlags(window);
    const char* mode = window_state_name(offscreen, flags);
    const auto display = SDL_GetDisplayForWindow(window);

    const char* const name = display ? SDL_GetDisplayName(display) : nullptr;
    // SDL's Windows video driver never sets SDL_WINDOW_OCCLUDED.
    const char* occlusion = (flags & SDL_WINDOW_OCCLUDED) != 0 ? "yes" : "no";

    // SDL's Windows driver cannot say.
    if (driver == "windows") {
        occlusion = "unknown";
    }

    int width = 0;
    int height = 0;

    g->window->drawable_size(width, height);
    log::info(
        "display startup: {} (SDL driver {}, display {}, {}x{} drawable, keyboard focus {}, "
        "minimized {}, occlusion {})",
        mode,
        driver,
        name ? name : "none",
        width,
        height,
        g->window->focused() ? "yes" : "no",
        (flags & SDL_WINDOW_MINIMIZED) ? "yes" : "no",
        occlusion
    );
}

// The name of the blocks texture pack pictures are kept as, for the log.
const char* block_format_name(renderer::BlockFormat blocks) {
    // BC7 and ASTC 4x4 are compressed; anything else is plain RGBA8.
    if (blocks == renderer::BlockFormat::Bc7) {
        return "BC7";
    }

    return blocks == renderer::BlockFormat::Astc4x4 ? "ASTC 4x4" : "RGBA8";
}

// What the swap does, for the log.
const char* swap_name(platform::SwapInterval swap) {
    // An immediate swap waits for nothing.
    if (swap == platform::SwapInterval::Immediate) {
        return "does not wait";
    }

    return swap == platform::SwapInterval::Adaptive ? "waits for the display (adaptive)"
                                                    : "waits for the display";
}

// Sets up the renderer's GL: its functions, its counters and warm up, the programs Vulkan keeps.
// False, with `error` saying why, when GL functions are missing.
bool start_gl(std::string& error) {
    std::string missing;

    // Without the renderer's GL functions nothing can be drawn.
    if (!gl::load(platform::Window::gl_loader(), missing)) {
        error = "OpenGL functions missing: " + missing;
        return false;
    }

    // [debug tools] The renderer's GL calls counted from here on (renderer/gl/gl_stats.h).
    renderer::gl_stats::install(platform::Window::gl_loader());
    // OpenGL's drawn states noted, to draw them again at each level's load
    // (renderer/gl/gl_warmup.h).
    renderer::gl_warmup::install(platform::Window::gl_loader());
#if defined(OPENRAC_VULKAN)
    // A level's load deletes and links the same shader programs: their pipelines are kept
    // (vk-program-keep), so only a run's first level makes them.
    if (gl::is_vulkan()) {
        vkgl::keep_programs(true);
    }
#endif

    return true;
}

// Chooses the blocks texture packs' pictures are kept as for this GPU, and logs them with the
// GPU's samples, anisotropy, swap and depth path.
void choose_texture_blocks() {
    // A texture pack's KTX2 pictures are transcoded, as they load, to the blocks this GPU reads.
    const renderer::BlockFormat blocks = renderer::TexturePool::gpu_block_format();

    renderer::texture_pack::set_block_format(blocks);
    log::info("graphics: texture pack KTX2 pictures kept as {}", block_format_name(blocks));
    // A PCSX2 pack's DDS pictures with mip levels stay in their own BC1 to BC3 blocks where the GPU
    // reads them, as PCSX2 keeps them; else they are decoded to RGBA8.
    const bool s3tc = renderer::TexturePool::takes_blocks(renderer::BlockFormat::Bc1);

    renderer::pcsx2_pack::take_blocks(s3tc);
    log::info("graphics: PCSX2 pack DDS pictures kept as {}", s3tc ? "BC1-BC3" : "RGBA8");
    log::info(
        "graphics: up to {} samples a pixel, anisotropy up to {:.0f}; the swap {}",
        renderer::FrameBuffer::max_samples(),
        renderer::TexturePool::max_anisotropy(),
        swap_name(g->swap)
    );
    log::info(
        "graphics: world depth uses the {} path", renderer::precise_depth() ? "precise" : "normal"
    );
}

}  // namespace

bool open(
    const std::string& game_id,
    const std::filesystem::path& levels,
    bool vulkan_on_game_thread,
    std::string& error
) {
    g = std::make_unique<State>();
    install_image_resolver();
    use_profile(game_id);
    g->levels = levels;

    // Without SDL there is no window to open.
    if (!start_sdl(game_id, error)) {
        return false;
    }

    const char* video_driver = SDL_GetCurrentVideoDriver();
    const std::string_view driver = video_driver ? video_driver : "unknown";
    const bool offscreen = driver == "offscreen" || driver == "dummy";
    const platform::WindowConfig config = window_config(offscreen, vulkan_on_game_thread);

    g->window = platform::Window::open(config, error);

    // A window that does not open leaves `error` saying why.
    if (!g->window) {
        return false;
    }
#if defined(__APPLE__)
    g->hdr_at_start = g->window->gl_api() == platform::GlApi::Vulkan;
#endif
    set_up_window();
    log_display_startup(driver, offscreen);
    keep_display_settings(settings::get());

    // Without the renderer's GL functions nothing can be drawn.
    if (!start_gl(error)) {
        return false;
    }

    choose_texture_blocks();

    // A weak GPU draws as the console did by default: no multisampling, its own distances.
    if (settings::first_start_graphics(g->window->gl_renderer(), config.hidden || offscreen)) {
        log::info("graphics: a low-end GPU, so no multisampling and the game's own draw distance");
    }
#if defined(OPENRAC_IOS)
    platform::set_background_handler(drain_graphics_for_background);
#endif

    return true;
}

std::uint32_t draw_buffer_block() {
    return g != nullptr && g->render.profile != nullptr ? g->render.profile->draw_buffer_block()
                                                        : 0;
}

void mobys_drawn(std::span<const std::uint8_t> ram, std::uint32_t first, int count) {
    // Without a window there are no cameras to note.
    if (!g) {
        return;
    }

    const int level = openrac_game_loaded_overlay();
    const host::GameState camera = g->render.profile->read_state(ram, level);

    // Moby records are 0x100 bytes apart, so the drawn ones follow `first` at that step (assumed).
    for (int i = 0; i < count; ++i) {
        g->moby_cameras.emplace_back(first + static_cast<std::uint32_t>(i) * 0x100u, camera);
    }
}

void world_hidden(std::span<const std::uint32_t> mobys) {
    // Without a window there is no world to leave them out of.
    if (!g) {
        return;
    }

    // Each view of a split screen draws the world: the mobys any of them found hidden, in order for
    // the world's pose to look up.
    g->world_hidden.insert(g->world_hidden.end(), mobys.begin(), mobys.end());
    std::sort(g->world_hidden.begin(), g->world_hidden.end());
}

void world_under_menu() {
    // Without a window there is nothing to note.
    if (g) {
        g->world_under_menu = true;
    }
}

void world_drawn(std::span<const std::uint8_t> ram) {
    // Without a window, or once this frame's world camera is read, there is nothing to do.
    if (!g || g->world_camera) {
        return;
    }

    const int level = openrac_game_loaded_overlay();

    g->world_camera = g->render.profile->read_state(ram, level);
    g->world_shrubs.reset();

    // The game's own draw distance needs the shrubs it drew this frame.
    if (settings::get().original_draw_distance()) {
        g->world_shrubs = g->render.profile->shrub_draws(ram, level);
    }
}

void set_movie_playing(bool on) {
    // Without a window there is nothing to note.
    if (g) {
        g->movie_playing = on;
    }
}

void set_scene_crop(bool wanted) {
    // Without a window there is nothing to note.
    if (g) {
        g->scene_crop_wanted = wanted;
    }
}

namespace {

// Hands the window's events of this frame to the game's input, the debug overlay's to it. False
// when the window was closed.
bool picture_events() {
    SDL_Event event;

    // Ends when the window has no more events for this frame.
    while (platform::poll_event(event)) {
        // A closed window ends the pictures; the caller learns it from false.
        if (event.type == SDL_EVENT_QUIT) {
            return false;
        }

        // The debug overlay's own events do not reach the game.
        if (debug_overlay::event(event)) {
            continue;  // [debug tools]
        }

        g->input.handle_event(event);
    }

    return true;
}

// Returns a copy of the RGBA picture `rgba` (width x height), faded `black` of the way to black.
std::vector<std::uint8_t> faded_picture(
    const std::uint8_t* rgba, int width, int height, float black
) {
    // The fade, on the bytes as the chip's black quad blends them: C * (1 - coverage).
    std::vector<std::uint8_t> pixels(rgba, rgba + static_cast<std::size_t>(width) * height * 4);

    // With no fade the picture is shown as it is.
    if (black > 0.0f) {
        // A full fade keeps nothing of the picture.
        const float keep = black >= 1.0f ? 0.0f : 1.0f - black;

        // Four bytes a pixel.
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            // Only the three colour bytes fade; alpha stays.
            for (int c = 0; c < 3; ++c) {
                pixels[i + c] = static_cast<std::uint8_t>(static_cast<float>(pixels[i + c]) * keep);
            }
        }
    }

    return pixels;
}

// [debug tools] Draws the debug overlay over a picture (width x height) in a window of
// window_width x window_height (no renderer or camera then).
void draw_picture_overlay(int window_width, int window_height, int width, int height) {
    const Box box = frame_box(window_width, window_height);
    debug_overlay::Shown shown{};

    shown.window = g->window->sdl();
    shown.window_width = window_width;
    shown.window_height = window_height;
    shown.box_x = box.x;
    shown.box_y = box.y;
    shown.box_width = box.width;
    shown.box_height = box.height;
    shown.frame_width = width;
    shown.frame_height = height;
    shown.vsync = g->swap != platform::SwapInterval::Immediate;
    debug_overlay::draw(shown);
}

// OPENRAC_SHOT: writes the picture frame `index` (`pixels`, width x height) to a PNG when its period
// comes round, taking `pixels`.
void shoot_picture(std::uint64_t index, int width, int height, std::vector<std::uint8_t>& pixels) {
    // Only a frame the period comes round to is written.
    if (shots().due(index)) {
        const std::string path = shots().prefix + std::to_string(index) + ".png";

        scene::write_png_later(
            path,
            width,
            height,
            std::move(pixels),
            std::format("frame {} written to {}", index, path)
        );
    }
}

}  // namespace

bool show_picture(const std::uint8_t* rgba, int width, int height, float black) {
    // Movie frames also share the graphics context with pending world recording.
    if (!finish_render()) {
        return false;
    }

    // Without a window, or with no picture, there is nothing to show, and the game goes on.
    if (!g || width <= 0 || height <= 0) {
        return true;
    }

    // A closed window ends the pictures; the caller learns it from false.
    if (!picture_events()) {
        return false;
    }

    apply_mouse_capture();
    g->input.update();
    const crash::BreadcrumbScope breadcrumbs(static_cast<std::int64_t>(g->index));

    crash::breadcrumb(black > 0.0f ? "picture fade frame" : "picture frame");
    stats::begin_frame(stats::FrameKind::Picture, g->index);  // [debug tools]
    std::vector<std::uint8_t> pixels = faded_picture(rgba, width, height, black);
    int window_width = 0;
    int window_height = 0;

    g->window->drawable_size(window_width, window_height);
    // These pictures are 4:3, and stay inside the picture the player chose.
    PicturePlace place = picture_place(window_width, window_height);

    place.box = box_inside(place.box, kTvAspect);
    const std::uint64_t index = g->index++;
    const auto frame = static_cast<std::int64_t>(index);

    // Runs on the render thread when there is one (run_graphics).
    run_graphics(
        [&] {
            std::string error;

            // The picture's target is made again when the movie's size changes.
            if (g->picture.width() != width || g->picture.height() != height) {
                g->picture.create(width, height, error);
            }
            renderer::upload_rgba8(g->picture.colour_texture(), width, height, pixels);
            // Movie rows run from top to bottom, so presentation flips them.
            present(g->picture.id(), width, height, place, true);
        },
        frame
    );

    shoot_picture(index, width, height, pixels);

    // The intro's logo stands alone on black.
    if (!g->intro_playing) {
        draw_touch_pad(window_width, window_height);
        draw_picture_overlay(window_width, window_height, width, height);
    }
    swap_rendered_frame(frame);

    return true;
}

std::uint32_t text(int id) {
    // The mods' pages' texts and a question in the memory card prompt's place (mod_ui.h), the
    // port's Exit and its question (exit_menu.h), the port's own rows' texts, else the mods' menu
    // entries' labels (mod_menu.h).
    if (const std::uint32_t page = mod_ui::text(id); page != 0) {
        return page;
    }

    // Then the port's Exit and its question.
    if (const std::uint32_t page = exit_menu::text(id); page != 0) {
        return page;
    }

    // Then the port's own rows, else the mods' menu entries.
    if (const std::uint32_t own = options_menu::text(id); own != 0) {
        return own;
    }

    return mod_menu::text(id);
}

std::int64_t since_control() {
    // -1 without a window, or until the scripted run has given the player control.
    return g && g_route.control >= 0 ? static_cast<std::int64_t>(g->index) - g_route.control : -1;
}

void close() {
    // The launcher comes back while the window is let go, and may take the focus.
    platform::launcher_session::leaving();
#if defined(OPENRAC_IOS)
    platform::set_background_handler(nullptr);
#endif
    // Without a window there is nothing to close.
    if (g) {
        const bool finished = finish_render();

        // Keep the mod's game-thread policy through teardown, after release_views clears it.
        const bool release_on_worker =
            finished && g->render_worker && !mods::vulkan_needs_game_thread();
        // Runs a release job on the render worker, unless a mod needs it on the game's thread.
        const auto release_graphics = [release_on_worker](std::function<void()> job) {
            // The worker frees what it made with the context it holds.
            if (release_on_worker) {
                run_graphics(std::move(job));
            } else {
                job();
            }
        };
        debug_overlay::release();
        settings::save();  // the window's size, if it was changed
        release_graphics([] {
            renderer::ui::fps_counter::release();
            renderer::ui::picture_bars::release();
            renderer::ui::touch_overlay::release();
            debug_menu::release();
            mod_menu::release();
            mod_overlay::release();
            release_photo_targets(g->render.photo_dof);
        });
        // A mod's views: it lets go of what it made with the context, while the context is there.
        release_views(g->render);
        // Temporal histories reference the target and scene, so retire them before either owner.
        release_graphics([] {
            g->render.temporal.reset();
            g->render.bloom.release();
            g->render.agx.release();
            g->render.haze.release();
            g->render.frame.release();
            g->picture.release();
            g->render.last_world.release();
            release_split_views(g->render);
            g->render.renderer.reset();
            g->render.scene.release();

            // A window that never opened has no Vulkan to close.
            if (g->window) {
                g->window->close_vulkan();
            }
        });
        g->render_worker.reset();
        g.reset();
    }
}

}  // namespace openrac::frontend
