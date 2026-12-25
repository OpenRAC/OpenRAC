// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Opens the OpenGL backend on a context and reads what the context can do (opengl.h).

#include "polaris/backends/opengl/opengl.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "common/stats.h"
#include "polaris/backends/opengl/opengl_backend.h"
#include "polaris/gpu/device.h"

namespace openrac::renderer::gpu::opengl {
namespace {

// The backend while a context is open.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): one context a run
std::unique_ptr<OpenGlBackend> g_backend;

// Returns whether `renderer`, a context's GL_RENDERER, is a processor instead of a graphics card.
bool draws_on_the_processor(std::string_view renderer) {
    constexpr std::array<std::string_view, 5> kSoftware{
        "llvmpipe", "softpipe", "SwiftShader", "GDI Generic", "Software Rasterizer"
    };

    return std::ranges::any_of(kSoftware, [&](std::string_view name) {
        return renderer.find(name) != std::string_view::npos;
    });
}

}  // namespace

bool OpenGlBackend::start(Loader load, const std::filesystem::path& programs, std::string& error) {
    const std::string missing = load_required(load, m_gl);

    // Too old, or not a context at all.
    if (!missing.empty()) {
        error = "the OpenGL driver lacks " + missing;
        return false;
    }

    m_dialect = read_dialect(load, m_gl);

    const auto text = [this](GLenum name) {
        const auto* const given = reinterpret_cast<const char*>(m_gl.GetString(name));

        return std::string(given != nullptr ? given : "");
    };
    const auto number = [this](GLenum name) {
        GLint value = 0;

        m_gl.GetIntegerv(name, &value);

        return value;
    };

    m_info.name = text(GL_RENDERER);
    m_info.driver = text(GL_VERSION);
    m_info.api = m_dialect.es ? "OpenGL ES" : "OpenGL";
    m_info.software = draws_on_the_processor(m_info.name);
    m_limits = {
        .buffer_texels = static_cast<std::size_t>(number(GL_MAX_TEXTURE_BUFFER_SIZE)),
        .texture_side = number(GL_MAX_TEXTURE_SIZE),
        .samples = std::max(number(GL_MAX_SAMPLES), 1),
        .depth_clamp = m_dialect.depth_clamp,
        .precise_depth = m_gl.ClipControl != nullptr,
    };

    // The highest number of pixels, where the context says one.
    if (m_dialect.anisotropy) {
        m_gl.GetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &m_limits.anisotropy);
    }

    // Some drivers have no format to give a program in.
    if (!programs.empty() && number(GL_NUM_PROGRAM_BINARY_FORMATS) > 0) {
        m_cache = ProgramCache(programs, m_info.name + m_info.driver);
        m_drawn_before = DrawnBefore(programs, m_info.name + m_info.driver);
    }

    // The context starts as an empty Output and an empty Input say.
    m_gl.DepthMask(GL_FALSE);
    m_gl.Viewport(0, 0, 0, 0);

    // The game's colours are the display's already.
    if (!m_dialect.es) {
        m_gl.Disable(GL_FRAMEBUFFER_SRGB);
    }

    // Rows of pixels follow each other without gaps.
    m_gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    m_gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
    m_gl.GenVertexArrays(1, &m_empty);
    m_gl.GenVertexArrays(1, &m_own);
    m_inputs[m_own] = {};
    m_gl.BindVertexArray(m_empty);

    return true;
}

void OpenGlBackend::stop() {
    m_drawn_before.save();
    stats::set_gpu_hooks({});
    m_timer.release(m_gl);
    m_gl.DeleteSamplers(static_cast<GLsizei>(m_samplers.size()), m_samplers.data());
    m_gl.DeleteVertexArrays(1, &m_empty);
    m_gl.DeleteVertexArrays(1, &m_own);
}

bool OpenGlBackend::can_time() const {
    return GpuTimer::works(m_gl);
}

bool OpenGlBackend::begin_timing(std::uint64_t serial, int section) {
    return m_timer.begin(m_gl, serial, section);
}

void OpenGlBackend::end_timing() {
    m_timer.end(m_gl);
}

void OpenGlBackend::read_times() {
    m_timer.poll(m_gl);
}

DeviceInfo OpenGlBackend::info() const {
    return m_info;
}

Limits OpenGlBackend::limits() const {
    return m_limits;
}

bool OpenGlBackend::takes(Format format) const {
    // Most whole pixels are taken everywhere.
    switch (format) {
        case Format::Rg16:
            return !m_dialect.es;
        case Format::Bc1:
        case Format::Bc2:
        case Format::Bc3:
            return m_dialect.s3tc;
        case Format::Bc6Float:
        case Format::Bc7:
            return m_dialect.bptc;
        case Format::Astc4:
            return m_dialect.astc;
        case Format::Astc8:
            return m_dialect.astc_hdr;
        default:
            return true;
    }
}

int OpenGlBackend::samples_for(int wanted) const {
    return std::clamp(wanted, 1, m_limits.samples);
}

void OpenGlBackend::finish() {
    m_gl.Finish();
}

bool open(Loader load, const std::filesystem::path& programs, std::string& error) {
    auto opened = std::make_unique<OpenGlBackend>();

    // Why is in `error`.
    if (!opened->start(load, programs, error)) {
        return false;
    }

    g_backend = std::move(opened);
    set_backend(g_backend.get());

    // Some phones cannot time.
    if (g_backend->can_time()) {
        stats::set_gpu_hooks(
            {.begin = [](std::uint64_t serial,
                         int section) { return g_backend->begin_timing(serial, section); },
             .end = [] { g_backend->end_timing(); },
             .poll = [] { g_backend->read_times(); }}
        );
    }

    return true;
}

void close() {
    // A window that drew with Vulkan opened none.
    if (g_backend != nullptr) {
        set_backend(nullptr);
        g_backend->stop();
        g_backend.reset();
    }
}

}  // namespace openrac::renderer::gpu::opengl
