// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// openrac-viewer: one extracted level, drawn natively on the GPU with a free
// camera (docs/port/ROADMAP.md, P3). No game code runs; the level comes from
// the editor's port export:
//
//   python3 extractor/extract.py port baserom/SCES_509.16.iso build/port --level 0
//   openrac-viewer build/port/level_00
//
// Controls: W A S D move, Q and E down and up, Shift faster, the mouse wheel
// changes speed; hold the right mouse button to look around. 1 to 5 show or
// hide the sky, terrain, ties, shrubs and mobys; L toggles the lighting;
// F11 toggles borderless fullscreen; Escape quits.
//
// Headless check: --screenshot out.png --frames N draws N frames in a hidden
// window (SDL's offscreen driver when there is no display) and writes the
// last one.

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>

#include "common/log.h"
#include "enhanced/renderer/texture_upscale.h"
#include "enhanced/viewer/scene_lighting.h"
#include "game/rac1/game_state.h"
#include "platform/clock.h"
#include "platform/window.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"
#include "scene/level.h"
#include "scene/level_renderer.h"
#include "scene/screenshot.h"
#include "viewer/camera.h"

namespace {

using namespace openrac;

// The command line, as parse() reads it; the defaults are what the program does without options.
struct Options {
    std::filesystem::path level;  // The level directory the port export wrote.
    std::string screenshot;       // The PNG to write; empty for a window that stays open.
    int frames = 1;               // Frames drawn before the screenshot.
    int width = 1280;             // Window or screenshot width in pixels.
    int height = 720;             // Window or screenshot height in pixels.

    platform::DisplayMode mode = platform::DisplayMode::Windowed;  // The window's mode at start.
    bool vsync = true;               // True to wait for the display between frames.
    bool lighting = true;            // True to light the level; L toggles it.
    bool medial_axis = false;        // True to draw the baked centre paths and junctions.
    bool reflection_probes = false;  // True to draw the reflection spheres and their bounds.

    // The texture filter asked for; it applies only where enhanced rendering is available.
    renderer::TextureFilter texture_filter = renderer::TextureFilter::EdgeAware;

    bool camera_given = false;    // True when --camera set `camera`.
    float camera[5] = {};         // X, y, z in game units, then yaw and pitch in degrees.
    std::filesystem::path state;  // A 32 MB vanilla or up to 256 MB expanded memory picture.
};

// The text printed when the command line cannot be read.
constexpr const char* kUsage =
    "usage: openrac-viewer LEVEL_DIR [options]\n"
    "  LEVEL_DIR            a level written by `extractor/extract.py port` (OUT/level_NN)\n"
    "  --screenshot FILE    draw --frames frames without showing a window, write the last as PNG\n"
    "  --frames N           frames to draw before the screenshot (default 1)\n"
    "  --size WxH           window or screenshot size (default 1280x720)\n"
    "  --texture-filter MODE  normal or edge-aware (default; Vulkan only)\n"
    "  --camera X,Y,Z,YAW,PITCH   start here (game units; degrees) instead of framing the level\n"
    "  --fullscreen | --borderless\n"
    "  --no-vsync  --no-lighting\n"
    "  --medial-axis        show baked centre paths and junctions\n"
    "  --reflection-probes  show reflection spheres and all influence bounds\n"
    "  --state FILE         the game's main memory at one frame (32 to 256 MB): its camera and "
    "live "
    "mobys\n";

// Reads exactly `count` comma-separated floats from `text` into `out`. False when a part is empty
// or not wholly a number, or when there are more or fewer than `count` parts.
bool parse_floats(std::string_view text, float* out, int count) {
    // Each part runs up to the next comma, or to the end for the last one.
    for (int i = 0; i < count; ++i) {
        const std::size_t comma = text.find(',');
        const std::string part(text.substr(0, comma));
        char* end = nullptr;

        out[i] = std::strtof(part.c_str(), &end);

        // An empty part, or one with text after the number, is not a number.
        if (part.empty() || end != part.c_str() + part.size()) {
            return false;
        }

        // A part before the last needs a comma after it; the last must have none.
        if (i + 1 < count) {
            // Too few parts.
            if (comma == std::string_view::npos) {
                return false;
            }

            text.remove_prefix(comma + 1);
        } else if (comma != std::string_view::npos) {
            // Too many parts.
            return false;
        }
    }

    return true;
}

// Reads the command line into `o`. False when an option or its value is not understood, or when no
// level directory is given; an option with no value after it reads as an empty value.
bool parse(int argc, char** argv, Options& o) {
    // Each option is read in turn; an option with a value takes the next argument too.
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];

        // Takes the option's value, or an empty one when the line ends.
        auto next = [&]() -> std::string_view {
            return i + 1 < argc ? std::string_view(argv[++i]) : std::string_view();
        };

        // One branch per option; the order is the usage text's.
        if (arg == "--screenshot") {
            o.screenshot = std::string(next());
        } else if (arg == "--frames") {
            const std::string_view v = next();

            // At least one frame is drawn; from_chars stops at the first character not a digit.
            if (std::from_chars(v.data(), v.data() + v.size(), o.frames).ec != std::errc()
                || o.frames < 1) {
                return false;
            }
        } else if (arg == "--size") {
            const std::string_view v = next();
            const std::size_t x = v.find('x');

            // The form is WxH; a side under 16 pixels is refused.
            if (x == std::string_view::npos
                || std::from_chars(v.data(), v.data() + x, o.width).ec != std::errc()
                || std::from_chars(v.data() + x + 1, v.data() + v.size(), o.height).ec
                       != std::errc()
                || o.width < 16 || o.height < 16) {
                return false;
            }
        } else if (arg == "--texture-filter") {
            const auto value = next();

            // The two filters by name; any other name is refused.
            if (value == "normal") {
                o.texture_filter = renderer::TextureFilter::Normal;
            } else if (value == "edge-aware") {
                o.texture_filter = renderer::TextureFilter::EdgeAware;
            } else {
                return false;
            }
        } else if (arg == "--camera") {
            // X, y, z, yaw and pitch: five numbers.
            if (!parse_floats(next(), o.camera, 5)) {
                return false;
            }

            o.camera_given = true;
        } else if (arg == "--fullscreen" || arg == "--borderless") {
            // Both ask for the same borderless window over the whole display.
            o.mode = platform::DisplayMode::Borderless;
        } else if (arg == "--no-vsync") {
            o.vsync = false;
        } else if (arg == "--state") {
            o.state = std::filesystem::path(next());
        } else if (arg == "--medial-axis") {
            o.medial_axis = true;
        } else if (arg == "--reflection-probes") {
            o.reflection_probes = true;
        } else if (arg == "--no-lighting") {
            o.lighting = false;
        } else if (!arg.empty() && arg[0] != '-' && o.level.empty()) {
            // The first argument that is not an option is the level directory.
            o.level = std::filesystem::path(arg);
        } else {
            // An unknown option, or a second level directory.
            return false;
        }
    }

    return !o.level.empty();
}

// Loads the level, opens the window and draws until the player quits or, with --screenshot, until
// the last frame is written. Returns the exit status: 0, or 1 when something cannot be loaded,
// opened or written (the log says what).
int run(const Options& options) {
    const bool headless = !options.screenshot.empty();

    // A screenshot needs no screen: with no display, SDL draws offscreen.
    if (headless && !platform::Platform::display_available()) {
        platform::Platform::use_offscreen_video();
    }

    scene::LevelData level;
    std::string error;

    // The level comes first: without it there is nothing to open a window for.
    if (!scene::load_level(options.level, level, error)) {
        log::error("{}", error);
        return 1;
    }

    std::size_t placed = 0;

    // Logs what each layer places, and counts it for the summary.
    for (std::size_t layer = 0; layer < scene::kLayerCount; ++layer) {
        log::info(
            "{}: {} placed",
            scene::layer_name(static_cast<scene::Layer>(layer)),
            level.instances[layer].size()
        );
        placed += level.instances[layer].size();
    }

    // Three indices make a triangle.
    log::info(
        "level {}: {} models, {} vertices, {} triangles, {} textures ({} missing), {} placed",
        level.level,
        level.models.size(),
        level.vertices.size(),
        level.indices.size() / 3,
        level.images.size(),
        level.missing_images,
        placed
    );

    platform::Platform sdl(platform::kVideo);

    // SDL's video could not start.
    if (!sdl.ok()) {
        log::error("{}", sdl.error());
        return 1;
    }

    // A screenshot's window stays hidden, windowed and without vsync, so the frames do not wait.
    platform::WindowConfig config;

    config.title = std::format("OpenRAC level viewer: level {}", level.level);
    config.width = options.width;
    config.height = options.height;
    config.mode = headless ? platform::DisplayMode::Windowed : options.mode;
    config.vsync = options.vsync && !headless;
    config.hidden = headless;
    auto window = platform::Window::open(config, error);

    // No window, or no graphics context in it.
    if (!window) {
        log::error("{}", error);
        return 1;
    }

    std::string missing;

    // The renderer needs every GL function it calls.
    if (!gl::load(platform::Window::gl_loader(), missing)) {
        log::error("OpenGL functions missing: {}", missing);
        return 1;
    }

    // The scene's lighting and the texture upscaler go in before the level is uploaded.
    renderer::Renderer renderer;
    scene::LevelScene scene;

    lighting::use_scene_lighting(scene);
    scene.lighting = options.lighting;
    enhanced::install_texture_upscaler(renderer.textures());

    // The level's meshes and textures go to the GPU.
    if (!scene.upload(level, renderer.textures(), error)) {
        log::error("{}", error);
        return 1;
    }

    scene.set_medial_axis_debug(options.medial_axis);
    scene.set_environment_probe_debug(options.reflection_probes);

    // One renderer per layer, in the layers' order: keys 1 to 5 toggle them by that index.
    for (std::size_t layer = 0; layer < scene::kLayerCount; ++layer) {
        renderer.add(
            std::make_unique<scene::LayerRenderer>(scene, static_cast<scene::Layer>(layer)), error
        );
    }

    // The renderer's shaders and buffers.
    if (!renderer.init(error)) {
        log::error("{}", error);
        return 1;
    }

    // The running game's camera and mobys, from its memory.
    std::optional<host::GameState> game;

    // A memory picture replaces the export's mobys with the live ones and the camera with the game's.
    if (!options.state.empty()) {
        std::vector<std::uint8_t> ram;

        // The picture's size is checked on load (32 MB, or up to 256 MB expanded).
        if (!game::rac1::load_memory(options.state, ram, error)) {
            log::error("{}", error);
            return 1;
        }

        game = game::rac1::read_game_state(ram, game::rac1::rac1_pal_addresses(ram));
        std::vector<scene::Instance> live;
        int unknown = 0;

        // Each live moby is drawn with its class's mesh, at the matrix the game gives it.
        for (const host::LiveMoby& m : game->mobys) {
            auto cls = level.moby_classes.find(m.class_id);

            // The export has no mesh for this class; it is counted and not drawn.
            if (cls == level.moby_classes.end()) {
                ++unknown;
                continue;
            }

            scene::Instance instance;

            instance.model = cls->second.first;
            instance.matrix = m.matrix;
            live.push_back(instance);
        }

        scene.set_instances(scene::Layer::Mobys, live);
        log::info(
            "game state: camera at {:.1f} {:.1f} {:.1f}, {} live mobys ({} of classes the level "
            "does not have)",
            game->camera_position[0],
            game->camera_position[1],
            game->camera_position[2],
            game->mobys.size(),
            unknown
        );
    }

    viewer::FlyCamera camera;

    camera.frame(level.bounds_min, level.bounds_max);

    // --camera replaces the framing; yaw and pitch go from degrees to radians.
    if (options.camera_given) {
        camera.position = {options.camera[0], options.camera[1], options.camera[2]};
        camera.yaw = options.camera[3] * 3.14159265f / 180.0f;
        camera.pitch = options.camera[4] * 3.14159265f / 180.0f;
    }

    renderer::FrameBuffer frame;
    renderer::FrameInput input;

    // The edge-aware filter needs enhanced rendering; without it the filter is the normal one.
    input.texture_filter = gl::enhanced_rendering_available() ? options.texture_filter
                                                              : renderer::TextureFilter::Normal;
    input.clear_colour = {level.background[0], level.background[1], level.background[2], 1.0f};
    viewer::FlyControls controls;
    bool looking = false;
    bool running = true;
    int status = 0;
    platform::Nanoseconds last = platform::now_ns();
    const platform::Nanoseconds start = last;

    // One frame a pass; it ends on quit, on Escape, on the screenshot, or when the frame cannot
    // be made.
    for (std::uint64_t index = 0; running; ++index) {
        controls.look_x = 0.0f;
        controls.look_y = 0.0f;
        SDL_Event event;

        // The frame's events: quit, the mouse look, the speed and the keys.
        while (SDL_PollEvent(&event)) {
            // Events not listed are left alone.
            switch (event.type) {
                // The window was closed.
                case SDL_EVENT_QUIT:
                    running = false;
                    break;
                // Holding the right button looks around, with the pointer captured.
                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                case SDL_EVENT_MOUSE_BUTTON_UP:
                    // Only the right button looks.
                    if (event.button.button == SDL_BUTTON_RIGHT) {
                        looking = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                        SDL_SetWindowRelativeMouseMode(window->sdl(), looking);
                    }

                    break;
                case SDL_EVENT_MOUSE_MOTION:
                    // The mouse turns the camera only while the right button is held.
                    if (looking) {
                        controls.look_x += event.motion.xrel;
                        controls.look_y += event.motion.yrel;
                    }

                    break;
                // Each wheel step changes the speed by a quarter, never under 1 game unit a second.
                case SDL_EVENT_MOUSE_WHEEL:
                    camera.speed = std::max(1.0f, camera.speed * std::pow(1.25f, event.wheel.y));
                    break;
                // The keys of the README's controls.
                case SDL_EVENT_KEY_DOWN: {
                    const SDL_Keycode key = event.key.key;

                    // Escape quits; 1 to 5, L and F11 toggle.
                    if (key == SDLK_ESCAPE) {
                        running = false;
                    } else if (key >= SDLK_1 && key <= SDLK_5) {
                        // Sky, terrain, ties, shrubs, mobys: the first five layers.
                        auto& r = renderer.renderers()[static_cast<std::size_t>(key - SDLK_1)];

                        r->enabled = !r->enabled;
                        log::info("{}: {}", r->name(), r->enabled ? "shown" : "hidden");
                    } else if (key == SDLK_L) {
                        // The lighting on or off.
                        scene.lighting = !scene.lighting;
                    } else if (key == SDLK_F11) {
                        // Between the window and borderless over the display.
                        const bool windowed =
                            window->display_mode() == platform::DisplayMode::Windowed;
                        window->set_display_mode(
                            windowed ? platform::DisplayMode::Borderless
                                     : platform::DisplayMode::Windowed
                        );
                    }

                    break;
                }
                // Every other event.
                default:
                    break;
            }
        }

        // A screenshot flies nowhere; a window reads the movement keys held this frame.
        if (!headless) {
            const bool* keys = SDL_GetKeyboardState(nullptr);

            controls.forward = keys[SDL_SCANCODE_W];
            controls.back = keys[SDL_SCANCODE_S];
            controls.left = keys[SDL_SCANCODE_A];
            controls.right = keys[SDL_SCANCODE_D];
            controls.down = keys[SDL_SCANCODE_Q];
            controls.up = keys[SDL_SCANCODE_E];
            controls.fast = keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT];
        }

        const platform::Nanoseconds now = platform::now_ns();
        // The clock counts nanoseconds; the camera moves by seconds.
        const float seconds = static_cast<float>(now - last) / 1e9f;

        last = now;
        // A long frame (a stall, a drag of the window) moves the camera at most a tenth of a second.
        camera.update(controls, std::min(seconds, 0.1f));

        int width = 0;
        int height = 0;

        window->drawable_size(width, height);

        // A hidden or minimised window may report no size; the size asked for is used then.
        if (width <= 0 || height <= 0) {
            width = options.width;
            height = options.height;
        }

        // The frame buffer follows the window's size.
        if (frame.width() != width || frame.height() != height) {
            // The frame buffer could not be made; the program stops with status 1.
            if (!frame.create(width, height, error)) {
                log::error("{}", error);
                status = 1;
                break;
            }
        }

        input.camera.view = camera.view();
        input.camera.projection =
            camera.projection(static_cast<float>(width) / static_cast<float>(height));
        input.camera.position = camera.position;

        // With a memory picture the game's camera replaces the free one, with near and far planes
        // at 0.05 and 2000 game units.
        if (game) {
            input.camera.view = game->view();
            input.camera.projection = game->projection(
                static_cast<float>(width) / static_cast<float>(height), 0.05f, 2000.0f
            );
            input.camera.position = game->camera_position;
        }

        input.frame = index;
        scene.update_probe_regions(input.camera, seconds);
        // This hook only prepares declared probe/light selection kernels and stable uploads.
        input.prepares_world_depth = true;
        // render() calls this once the world's depth is drawn, so the probes are chosen on the
        // GPU; without GPU selection there is no hook.
        input.after_world_depth =
            scene.compute_probe_selection()
                ? std::function<void(renderer::WorldDepth)>([&](renderer::WorldDepth world_depth) {
                      scene.select_visible_probe_regions(world_depth, input.camera);
                  })
                : std::function<void(renderer::WorldDepth)>{};
        // Seconds since the viewer started, from the clock's nanoseconds.
        input.seconds = static_cast<double>(now - start) / 1e9;
        renderer.render(input, {frame.id(), width, height});
        frame.blit_to(0, width, height);
        window->swap();

        // The last frame of a screenshot is written, and the program ends.
        if (headless && index + 1 >= static_cast<std::uint64_t>(options.frames)) {
            const auto& stats = renderer.last_stats();

            // The PNG could not be written; the status says so.
            if (!scene::write_png(options.screenshot, width, height, frame.read_rgba())) {
                log::error("could not write {}", options.screenshot);
                status = 1;
            } else {
                log::info(
                    "{}: {} draw calls, {} triangles",
                    options.screenshot,
                    stats.draw_calls,
                    stats.triangles
                );
            }

            running = false;
        }
    }

    frame.release();
    scene.release();
    renderer.release();

    return status;
}

}  // namespace

// Reads the command line and runs the viewer. Exits 2 with the usage text when the line cannot be
// read, otherwise with run()'s status.
int main(int argc, char** argv) {
    Options options;

    // A command line that cannot be read prints the usage.
    if (!parse(argc, argv, options)) {
        std::fputs(kUsage, stderr);
        return 2;
    }

    return run(options);
}
