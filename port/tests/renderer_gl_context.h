// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// An OpenGL 4.1 core context for the tests that draw: a hidden window through
// SDL's offscreen driver (EGL; Mesa's llvmpipe on a machine without a GPU).
// On macOS the hidden window uses Cocoa for MoltenVK and OpenGL.
// When none can be made, a test prints why and exits with kSkip, which CTest
// reports as skipped (SKIP_RETURN_CODE in port/cmake/Window.cmake).

#pragma once

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>

#include "common/env.h"
#include "platform/window.h"
#include "renderer/gl/gl.h"

namespace openrac::test {

// The exit code CTest reads as a skipped test.
inline constexpr int kSkip = 77;

// How many times open() starts SDL's video, and the pause before the next try (times the try).
inline constexpr int kStartAttempts = 5;
inline constexpr std::chrono::milliseconds kStartPause{200};

// The SDL platform and the hidden window a drawing test draws into, closed together.
class GlContext {
public:
    // Existing fixtures compile custom GLSL; package and error-shader checks opt out explicitly.
    void require_packaged_shaders() { m_compile_missing_shaders = false; }

    // Opens the platform and a `width` by `height` window, then loads the GL functions. False with
    // `why` set when any step fails. `device_work`, if given, runs the Vulkan device setup.
    bool open(
        std::string& why,
        int width = 64,
        int height = 64,
        bool visible = false,
        decltype(platform::WindowConfig::vulkan_device_work) device_work = nullptr
    ) {
#if !defined(__APPLE__)
        // The offscreen driver unless the caller chose one.
        const auto driver = env::system_variable("SDL_VIDEO_DRIVER");

        // A visible window needs a real driver.
        if (!visible && (!driver || driver->empty())) {
            platform::Platform::use_offscreen_video();
        }
#endif
        m_sdl = std::make_unique<platform::Platform>(platform::kVideo);

        // A busy virtual screen (CI's Xvfb) can refuse a connection now and then: try again a
        // few times before the test reads it as no video.
        for (int attempt = 1; !m_sdl->ok() && attempt < kStartAttempts; ++attempt) {
            m_sdl.reset();
            std::this_thread::sleep_for(kStartPause * attempt);
            m_sdl = std::make_unique<platform::Platform>(platform::kVideo);
        }

        // Without video there is no window to open.
        if (!m_sdl->ok()) {
            why = m_sdl->error();
            return false;
        }

        platform::WindowConfig config;

        config.title = "OpenRAC test";
        config.width = width;
        config.height = height;
        config.hidden = !visible;
        config.vsync = false;
        config.resizable = false;
        config.vulkan_device_work = device_work;
        config.compile_missing_shaders = m_compile_missing_shaders;
        m_window = platform::Window::open(config, why);

        // Window::open has set `why`.
        if (!m_window) {
            return false;
        }

        std::string missing;

        // A context missing functions cannot run the drawing tests.
        if (!gl::load(platform::Window::gl_loader(), missing)) {
            why = "OpenGL functions missing: " + missing;
            return false;
        }

        std::printf(
            "OpenGL %s on %s\n", m_window->gl_version().c_str(), m_window->gl_renderer().c_str()
        );

        return true;
    }

    // Returns the window; open must have succeeded.
    platform::Window& window() { return *m_window; }

private:
    bool m_compile_missing_shaders = true;       // Whether the window compiles absent shaders.
    std::unique_ptr<platform::Platform> m_sdl;   // SDL with its video started.
    std::unique_ptr<platform::Window> m_window;  // Destroyed before m_sdl.
};

}  // namespace openrac::test
