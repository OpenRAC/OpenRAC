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

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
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

namespace openrac::viewer {
namespace {

// The narrowest and lowest window or screenshot --size takes, in pixels.
constexpr int kSmallestSide = 16;

// The numbers --camera takes: x, y, z, yaw and pitch.
constexpr int kCameraNumbers = 5;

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

    bool camera_given = false;          // True when --camera set `camera`.
    float camera[kCameraNumbers] = {};  // X, y, z in game units, then yaw and pitch in degrees.
    std::filesystem::path state;        // A 32 MB vanilla or up to 256 MB expanded memory picture.
};

// The free camera and what the player does with it, carried from frame to frame.
struct Flight {
    FlyCamera camera;      // The camera the frame is drawn from without a memory picture.
    FlyControls controls;  // This frame's movement keys and mouse look.
    bool looking = false;  // True while the right mouse button is held.
    bool running = true;   // False once the player quits or the screenshot is written.
};

// What run() made for the frame loop to draw with; run() owns each of them for the whole loop.
struct Session {
    const Options& options;                      // The command line.
    platform::Window& window;                    // The window the frames go to.
    renderer::Renderer& renderer;                // The layers' renderers.
    scene::LevelScene& scene;                    // The level on the GPU.
    const std::optional<host::GameState>& game;  // The memory picture's camera, when given.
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
    "live mobys\n";

// ---- The command line ----

// Reads exactly `count` comma-separated floats from `text` into `out`. False when a part is empty
// or not wholly a number, or when there are more or fewer than `count` parts.
bool parse_floats(std::string_view text, float* out, int count) {
    // Each part runs up to the next comma, or to the end for the last one.
    for (int i = 0; i < count; ++i) {
        const std::size_t comma = text.find(',');
        const std::string part(text.substr(0, comma));
        // NOLINTNEXTLINE(misc-const-correctness): strtof's end pointer is a char**.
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

// Reads the whole number at the start of `text` into `out`; text after it is ignored. False when
// `text` does not start with one, and then `out` is unchanged.
bool parse_leading_int(std::string_view text, int& out) {
    return std::from_chars(text.data(), text.data() + text.size(), out).ec == std::errc();
}

// Reads --size's `WxH` into `o`. False without the x, without a number on either side of it, or
// for a side under kSmallestSide.
bool parse_size(std::string_view value, Options& o) {
    const std::size_t x = value.find('x');

    // The form is WxH.
    if (x == std::string_view::npos) {
        return false;
    }

    return parse_leading_int(value.substr(0, x), o.width)
           && parse_leading_int(value.substr(x + 1), o.height) && o.width >= kSmallestSide
           && o.height >= kSmallestSide;
}

// Reads --texture-filter's name into `filter`. False for a name that is neither filter's.
bool parse_texture_filter(std::string_view value, renderer::TextureFilter& filter) {
    // The two filters by name.
    if (value == "normal") {
        filter = renderer::TextureFilter::Normal;
        return true;
    }

    // The other one.
    if (value == "edge-aware") {
        filter = renderer::TextureFilter::EdgeAware;
        return true;
    }

    return false;
}

// Says whether `arg` is an option that takes the next argument as its value.
bool takes_value(std::string_view arg) {
    return arg == "--screenshot" || arg == "--frames" || arg == "--size"
           || arg == "--texture-filter" || arg == "--camera" || arg == "--state";
}

// Reads `value` for the option `arg`, one takes_value() names, into `o`. False when the value
// cannot be read.
bool parse_value(std::string_view arg, std::string_view value, Options& o) {
    // One branch per option with a value; the order is the usage text's.
    if (arg == "--screenshot") {
        o.screenshot = std::string(value);
    } else if (arg == "--frames") {
        // At least one frame is drawn; text after the number is ignored.
        return parse_leading_int(value, o.frames) && o.frames >= 1;
    } else if (arg == "--size") {
        return parse_size(value, o);
    } else if (arg == "--texture-filter") {
        return parse_texture_filter(value, o.texture_filter);
    } else if (arg == "--camera") {
        o.camera_given = parse_floats(value, o.camera, kCameraNumbers);
        return o.camera_given;
    } else if (arg == "--state") {
        o.state = std::filesystem::path(value);
    }

    return true;
}

// Sets the switch `arg` names in `o`. False when `arg` names no switch.
bool parse_switch(std::string_view arg, Options& o) {
    // One branch per switch; the order is the usage text's.
    if (arg == "--fullscreen" || arg == "--borderless") {
        // Both ask for the same borderless window over the whole display.
        o.mode = platform::DisplayMode::Borderless;
    } else if (arg == "--no-vsync") {
        o.vsync = false;
    } else if (arg == "--no-lighting") {
        o.lighting = false;
    } else if (arg == "--medial-axis") {
        o.medial_axis = true;
    } else if (arg == "--reflection-probes") {
        o.reflection_probes = true;
    } else {
        return false;
    }

    return true;
}

// Reads the command line into `o`. False when an option or its value is not understood, or when no
// level directory is given; an option with no value after it reads as an empty value.
bool parse(int argc, char** argv, Options& o) {
    // Each option is read in turn; an option with a value takes the next argument too.
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];

        // An option with a value, a switch, the level directory, or none of them.
        if (takes_value(arg)) {
            const std::string_view value =
                i + 1 < argc ? std::string_view(argv[++i]) : std::string_view();

            // The value cannot be read.
            if (!parse_value(arg, value, o)) {
                return false;
            }
        } else if (parse_switch(arg, o)) {
            continue;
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

// ---- Setting up ----

// Logs what each layer of `level` places, and the level's totals.
void log_level(const scene::LevelData& level) {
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
}

// Returns the window `options` asks for, titled with `level`'s number. A screenshot's window stays
// hidden, windowed and without vsync, so the frames do not wait.
platform::WindowConfig window_config(const Options& options, const scene::LevelData& level) {
    const bool headless = !options.screenshot.empty();
    platform::WindowConfig config;

    config.title = std::format("OpenRAC level viewer: level {}", level.level);
    config.width = options.width;
    config.height = options.height;
    config.mode = headless ? platform::DisplayMode::Windowed : options.mode;
    config.vsync = options.vsync && !headless;
    config.hidden = headless;

    return config;
}

// Puts `level` on the GPU in `scene`, with one renderer per layer in `renderer`, and starts the
// renderer. False when the upload or the renderer's start fails; `error` says why.
bool prepare_scene(
    const Options& options,
    const scene::LevelData& level,
    renderer::Renderer& renderer,
    scene::LevelScene& scene,
    std::string& error
) {
    // The scene's lighting and the texture upscaler go in before the level is uploaded.
    lighting::use_scene_lighting(scene);
    scene.lighting = options.lighting;
    enhanced::install_texture_upscaler(renderer.textures());

    // The level's meshes and textures go to the GPU.
    if (!scene.upload(level, renderer.textures(), error)) {
        return false;
    }

    scene.set_medial_axis_debug(options.medial_axis);
    scene.set_environment_probe_debug(options.reflection_probes);

    // One renderer per layer, in the layers' order: keys 1 to 5 toggle them by that index.
    for (std::size_t layer = 0; layer < scene::kLayerCount; ++layer) {
        renderer.add(
            std::make_unique<scene::LayerRenderer>(scene, static_cast<scene::Layer>(layer)), error
        );
    }

    return renderer.init(error);
}

// Reads the memory picture `path` into `game` and draws its live mobys in `scene` in place of the
// export's. False when the picture cannot be read; `error` says why.
bool load_game_state(
    const std::filesystem::path& path,
    const scene::LevelData& level,
    scene::LevelScene& scene,
    std::optional<host::GameState>& game,
    std::string& error
) {
    std::vector<std::uint8_t> ram;

    // The picture's size is checked on load (32 MB, or up to 256 MB expanded).
    if (!game::rac1::load_memory(path, ram, error)) {
        return false;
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

    return true;
}

// Returns the free camera framing `level`, or where --camera put it.
FlyCamera start_camera(const Options& options, const scene::LevelData& level) {
    FlyCamera camera;

    camera.frame(level.bounds_min, level.bounds_max);

    // --camera replaces the framing; yaw and pitch go from degrees to radians.
    if (options.camera_given) {
        camera.position = {options.camera[0], options.camera[1], options.camera[2]};
        camera.yaw = options.camera[3] * 3.14159265f / 180.0f;
        camera.pitch = options.camera[4] * 3.14159265f / 180.0f;
    }

    return camera;
}

// ---- The frame loop ----

// Acts on a key the player pressed: Escape quits; 1 to 5, L and F11 toggle.
void press_key(SDL_Keycode key, Session& session, Flight& flight) {
    // The keys of the README's controls; any other key does nothing.
    if (key == SDLK_ESCAPE) {
        flight.running = false;
    } else if (key >= SDLK_1 && key <= SDLK_5) {
        // Sky, terrain, ties, shrubs, mobys: the first five layers.
        auto& r = session.renderer.renderers()[static_cast<std::size_t>(key - SDLK_1)];

        r->enabled = !r->enabled;
        log::info("{}: {}", r->name(), r->enabled ? "shown" : "hidden");
    } else if (key == SDLK_L) {
        // The lighting on or off.
        session.scene.lighting = !session.scene.lighting;
    } else if (key == SDLK_F11) {
        // Between the window and borderless over the display.
        const bool windowed = session.window.display_mode() == platform::DisplayMode::Windowed;

        session.window.set_display_mode(
            windowed ? platform::DisplayMode::Borderless : platform::DisplayMode::Windowed
        );
    }
}

// Acts on one of the frame's events: quit, the mouse look, the speed and the keys.
void handle_event(const SDL_Event& event, Session& session, Flight& flight) {
    // Events not listed are left alone.
    switch (event.type) {
        // The window was closed.
        case SDL_EVENT_QUIT:
            flight.running = false;
            break;
        // Holding the right button looks around, with the pointer captured.
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            // Only the right button looks.
            if (event.button.button == SDL_BUTTON_RIGHT) {
                flight.looking = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                SDL_SetWindowRelativeMouseMode(session.window.sdl(), flight.looking);
            }

            break;
        case SDL_EVENT_MOUSE_MOTION:
            // The mouse turns the camera only while the right button is held.
            if (flight.looking) {
                flight.controls.look_x += event.motion.xrel;
                flight.controls.look_y += event.motion.yrel;
            }

            break;
        // Each wheel step changes the speed by a quarter, never under 1 game unit a second.
        case SDL_EVENT_MOUSE_WHEEL:
            flight.camera.speed =
                std::max(1.0f, flight.camera.speed * std::pow(1.25f, event.wheel.y));
            break;
        // The keys of the README's controls.
        case SDL_EVENT_KEY_DOWN:
            press_key(event.key.key, session, flight);
            break;
        // Every other event.
        default:
            break;
    }
}

// Reads the movement keys held now into `controls`.
void read_movement_keys(FlyControls& controls) {
    const bool* keys = SDL_GetKeyboardState(nullptr);

    controls.forward = keys[SDL_SCANCODE_W];
    controls.back = keys[SDL_SCANCODE_S];
    controls.left = keys[SDL_SCANCODE_A];
    controls.right = keys[SDL_SCANCODE_D];
    controls.down = keys[SDL_SCANCODE_Q];
    controls.up = keys[SDL_SCANCODE_E];
    controls.fast = keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT];
}

// Sets the frame's camera in `input` from the free camera, or from the memory picture's when there
// is one, for a frame of `width` by `height` pixels.
void set_frame_camera(
    renderer::FrameInput& input,
    const FlyCamera& camera,
    const std::optional<host::GameState>& game,
    int width,
    int height
) {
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
}

// Writes `frame`, `width` by `height` pixels, as the screenshot and logs the frame's counts.
// Returns the exit status: 1 when the PNG cannot be written.
int write_screenshot(
    const Session& session, const renderer::FrameBuffer& frame, int width, int height
) {
    const auto& stats = session.renderer.last_stats();

    // The PNG could not be written; the status says so.
    if (!scene::write_png(session.options.screenshot, width, height, frame.read_rgba())) {
        log::error("could not write {}", session.options.screenshot);
        return 1;
    }

    log::info(
        "{}: {} draw calls, {} triangles",
        session.options.screenshot,
        stats.draw_calls,
        stats.triangles
    );

    return 0;
}

// Draws the frame `input` describes into `frame`, `width` by `height` pixels, and shows it.
void render_frame(
    Session& session,
    renderer::FrameInput& input,
    const renderer::FrameBuffer& frame,
    int width,
    int height
) {
    // This hook only prepares declared probe/light selection kernels and stable uploads.
    input.prepares_world_depth = true;
    // render() calls this once the world's depth is drawn, so the probes are chosen on the GPU;
    // without GPU selection there is no hook.
    input.after_world_depth =
        session.scene.compute_probe_selection()
            ? std::function<void(renderer::WorldDepth)>([&scene = session.scene,
                                                         &input](renderer::WorldDepth world_depth) {
                  scene.select_visible_probe_regions(world_depth, input.camera);
              })
            : std::function<void(renderer::WorldDepth)>{};
    session.renderer.render(input, {frame.id(), width, height});
    frame.blit_to(0, width, height);
    session.window.swap();
}

// Takes the frame's events and, for a window, the movement keys held now.
void take_input(Session& session, Flight& flight, bool headless) {
    flight.controls.look_x = 0.0f;
    flight.controls.look_y = 0.0f;
    SDL_Event event;

    // The frame's events: quit, the mouse look, the speed and the keys.
    while (SDL_PollEvent(&event)) {
        handle_event(event, session, flight);
    }

    // A screenshot flies nowhere; a window reads the movement keys held this frame.
    if (!headless) {
        read_movement_keys(flight.controls);
    }
}

// Returns the frame's width and height in pixels: the window's drawable size, or the size asked for
// when the window reports none.
std::pair<int, int> frame_size(const Session& session) {
    int width = 0;
    int height = 0;

    session.window.drawable_size(width, height);

    // A hidden or minimised window may report no size; the size asked for is used then.
    if (width <= 0 || height <= 0) {
        width = session.options.width;
        height = session.options.height;
    }

    return {width, height};
}

// Draws frames until the player quits or, with --screenshot, until the last frame is written.
// Returns the exit status: 1 when the frame buffer or the screenshot cannot be made.
int draw_frames(Session& session, const scene::LevelData& level, Flight& flight) {
    const Options& options = session.options;
    const bool headless = !options.screenshot.empty();
    renderer::FrameBuffer frame;
    renderer::FrameInput input;

    // The edge-aware filter needs enhanced rendering; without it the filter is the normal one.
    input.texture_filter = gl::enhanced_rendering_available() ? options.texture_filter
                                                              : renderer::TextureFilter::Normal;
    input.clear_colour = {level.background[0], level.background[1], level.background[2], 1.0f};
    int status = 0;
    platform::Nanoseconds last = platform::now_ns();
    const platform::Nanoseconds start = last;

    // One frame a pass; it ends on quit, on Escape, on the screenshot, or when the frame cannot
    // be made.
    for (std::uint64_t index = 0; flight.running; ++index) {
        take_input(session, flight, headless);
        const platform::Nanoseconds now = platform::now_ns();
        // The clock counts nanoseconds; the camera moves by seconds.
        const float seconds = static_cast<float>(now - last) / 1e9f;

        last = now;
        // A long frame (a stall, a drag of the window) moves the camera at most a tenth of a second.
        flight.camera.update(flight.controls, std::min(seconds, 0.1f));

        const auto [width, height] = frame_size(session);
        std::string error;

        // The frame buffer follows the window's size; when it cannot be made the program stops.
        if ((frame.width() != width || frame.height() != height)
            && !frame.create(width, height, error)) {
            log::error("{}", error);
            status = 1;
            break;
        }

        set_frame_camera(input, flight.camera, session.game, width, height);
        input.frame = index;
        // Seconds since the viewer started, from the clock's nanoseconds.
        input.seconds = static_cast<double>(now - start) / 1e9;
        session.scene.update_probe_regions(input.camera, seconds);
        render_frame(session, input, frame, width, height);

        // The last frame of a screenshot is written, and the program ends.
        if (headless && index + 1 >= static_cast<std::uint64_t>(options.frames)) {
            status = write_screenshot(session, frame, width, height);
            flight.running = false;
        }
    }

    frame.release();

    return status;
}

// Opens the window on `level` and draws it until the player quits or, with --screenshot, until the
// last frame is written. Returns the exit status, as run() does.
int show(const Options& options, const scene::LevelData& level) {
    std::string error;
    const platform::Platform sdl(platform::kVideo);

    // SDL's video could not start.
    if (!sdl.ok()) {
        log::error("{}", sdl.error());
        return 1;
    }

    auto window = platform::Window::open(window_config(options, level), error);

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

    renderer::Renderer renderer;
    scene::LevelScene scene;

    // The upload or the renderer's start failed.
    if (!prepare_scene(options, level, renderer, scene, error)) {
        log::error("{}", error);
        return 1;
    }

    // The running game's camera and mobys, from its memory.
    std::optional<host::GameState> game;

    // A memory picture replaces the export's mobys with the live ones and the camera with the game's.
    if (!options.state.empty() && !load_game_state(options.state, level, scene, game, error)) {
        log::error("{}", error);
        return 1;
    }

    Session session{options, *window, renderer, scene, game};
    Flight flight;

    flight.camera = start_camera(options, level);
    const int status = draw_frames(session, level, flight);

    scene.release();
    renderer.release();

    return status;
}

// Loads the level, opens the window and draws until the player quits or, with --screenshot, until
// the last frame is written. Returns the exit status: 0, or 1 when something cannot be loaded,
// opened or written (the log says what).
int run(const Options& options) {
    // A screenshot needs no screen: with no display, SDL draws offscreen.
    if (!options.screenshot.empty() && !platform::Platform::display_available()) {
        platform::Platform::use_offscreen_video();
    }

    scene::LevelData level;
    std::string error;

    // The level comes first: without it there is nothing to open a window for.
    if (!scene::load_level(options.level, level, error)) {
        log::error("{}", error);
        return 1;
    }

    log_level(level);

    return show(options, level);
}

}  // namespace
}  // namespace openrac::viewer

// Reads the command line and runs the viewer. Exits 2 with the usage text when the line cannot be
// read, otherwise with run()'s status.
int main(int argc, char** argv) {
    openrac::viewer::Options options;

    // A command line that cannot be read prints the usage.
    if (!openrac::viewer::parse(argc, argv, options)) {
        std::fputs(openrac::viewer::kUsage, stderr);
        return 2;
    }

    return openrac::viewer::run(options);
}
