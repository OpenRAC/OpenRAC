// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Makes the window's OpenGL context with SDL (opengl_context.h).

#include "platform/opengl_context.h"

#include <format>
#include <memory>
#include <string>

#include <SDL3/SDL.h>

#include "common/cache_folder.h"
#include "common/env.h"
#include "platform/window.h"
#if !defined(__APPLE__)
#include "polaris/backends/opengl/opengl.h"
#endif

namespace openrac::platform {
#if defined(__APPLE__)

std::unique_ptr<OpenGlContext> OpenGlContext::open(const WindowConfig&, std::string& error) {
    error = "OpenRAC has no OpenGL on this system";

    return nullptr;
}

OpenGlContext::~OpenGlContext() = default;

int OpenGlContext::set_swap_interval(int interval) {
    return interval;
}

void OpenGlContext::swap() {}

#else

namespace opengl = renderer::gpu::opengl;

namespace {

// Returns whether the context is OpenGL ES: always on Android, elsewhere only for a test.
bool wants_es() {
#if defined(__ANDROID__)
    return true;
#else
    return env::value(env::Var::GlApi) == "es";
#endif
}

// Sets what SDL asks the system for. It must be set before the window is made.
void set_attributes(bool accelerated) {
    const bool es = wants_es();

    SDL_GL_ResetAttributes();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, es ? 3 : 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, es ? 2 : 1);
    SDL_GL_SetAttribute(
        SDL_GL_CONTEXT_PROFILE_MASK, es ? SDL_GL_CONTEXT_PROFILE_ES : SDL_GL_CONTEXT_PROFILE_CORE
    );
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    // The game's colours are the display's already.
    SDL_GL_SetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, 0);

    // The system then gives no context that the processor draws.
    if (accelerated) {
        SDL_GL_SetAttribute(SDL_GL_ACCELERATED_VISUAL, 1);
    }
}

// Returns the flags of the window that `config` asks for.
SDL_WindowFlags flags_of(const WindowConfig& config) {
    SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY;

    // The player may size it.
    if (config.resizable) {
        flags |= SDL_WINDOW_RESIZABLE;
    }

    // Checks never show it.
    if (config.hidden) {
        flags |= SDL_WINDOW_HIDDEN;
    }
#if defined(__ANDROID__)
    // SDL hides the system's bars only then.
    flags |= SDL_WINDOW_FULLSCREEN;
#endif

    return flags;
}

}  // namespace

std::unique_ptr<OpenGlContext> OpenGlContext::open(const WindowConfig& config, std::string& error) {
    std::unique_ptr<OpenGlContext> made = std::make_unique<OpenGlContext>(Key{});

    // A graphics card first. Some systems cannot promise one and give it without being asked.
    for (const bool accelerated : {true, false}) {
        set_attributes(accelerated);

        // The first try leaves its window when only the context failed.
        if (made->m_window != nullptr) {
            SDL_DestroyWindow(made->m_window);
        }

        made->m_window =
            SDL_CreateWindow(config.title.c_str(), config.width, config.height, flags_of(config));
        made->m_context =
            made->m_window != nullptr ? SDL_GL_CreateContext(made->m_window) : nullptr;

        // This one will do.
        if (made->m_context != nullptr) {
            break;
        }
    }

    // The system has no OpenGL, or an older one.
    if (made->m_context == nullptr) {
        error = std::format("no OpenGL {}: {}", wants_es() ? "ES 3.2" : "4.1", SDL_GetError());
        return nullptr;
    }

    // Why is in `error`.
    if (!opengl::open(SDL_GL_GetProcAddress, cache_folder() / "gl_programs", error)) {
        return nullptr;
    }

    return made;
}

OpenGlContext::~OpenGlContext() {
    // One that failed to open may have neither.
    if (m_context != nullptr) {
        opengl::close();
        SDL_GL_DestroyContext(m_context);
    }

    // The window goes last.
    if (m_window != nullptr) {
        SDL_DestroyWindow(m_window);
    }
}

int OpenGlContext::set_swap_interval(int interval) {
    // Many drivers have no -1.
    if (!SDL_GL_SetSwapInterval(interval) && interval < 0) {
        SDL_GL_SetSwapInterval(1);
    }

    int taken = 0;

    // A driver that does not say waits, as most do.
    return SDL_GL_GetSwapInterval(&taken) ? taken : 1;
}

void OpenGlContext::swap() {
    SDL_GL_SwapWindow(m_window);
}

#endif

}  // namespace openrac::platform
