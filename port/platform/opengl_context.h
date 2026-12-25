// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The window's OpenGL context, for devices without Vulkan 1.1: OpenGL ES 3.2 on Android, OpenGL 4.1
// core on Windows and Linux. polaris/backends/opengl draws with it. Apple's systems have none: Vulkan runs
// on Metal there.

#pragma once

#include <memory>
#include <string>

struct SDL_GLContextState;
struct SDL_Window;

namespace openrac::platform {

struct WindowConfig;

// A window with a context that polaris/gpu draws with. The thread that opened it uses it.
class OpenGlContext {
    // Only open() can make one, so only a context that opened exists.
    struct Key {
        explicit Key() = default;
    };

public:
    explicit OpenGlContext(Key /*key*/) {}

    // Opens the window and its context as `config` asks. Null, with `error` set, when the system
    // has none that will do.
    static std::unique_ptr<OpenGlContext> open(const WindowConfig& config, std::string& error);

    // Ends the context and closes the window.
    ~OpenGlContext();
    OpenGlContext(const OpenGlContext&) = delete;
    OpenGlContext& operator=(const OpenGlContext&) = delete;
    OpenGlContext(OpenGlContext&&) = delete;
    OpenGlContext& operator=(OpenGlContext&&) = delete;

    // The window. It lives as long as the context.
    [[nodiscard]] SDL_Window* window() const { return m_window; }

    // Sets whether a frame waits for the display: 1 yes, 0 no, -1 only when it is not late.
    // Returns what the driver took.
    int set_swap_interval(int interval);

    // Shows what was drawn into the window.
    void swap();

private:
    SDL_Window* m_window = nullptr;
    SDL_GLContextState* m_context = nullptr;
};

}  // namespace openrac::platform
