// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The GL loader (gl.h): every function pointer, filled by load() from the context's loader. On
// OpenGL ES the desktop functions it lacks get stand-ins (glClearDepth forwards to glClearDepthf,
// glPolygonMode to the extension's form when the driver has one). Also the enhanced rendering
// switch, from the setting or else OPENRAC_ENHANCED or OPENRAC_PROBE_GI.

#include "renderer/gl/gl.h"

#include <cstdio>
#include <cstring>
#include <optional>
#include <set>
#include <string_view>

#include "common/env.h"
#include "renderer/gl/program_cache.h"
#include "renderer/gl/shader_variants.h"

namespace openrac::gl {

// Defines each function pointer declared in gl.h, empty until load() fills it.
#define OPENRAC_GL_DEFINE(ret, name, params) PFN_##name name = nullptr;
OPENRAC_GL_FUNCTIONS(OPENRAC_GL_DEFINE)
OPENRAC_GL_DESKTOP_FUNCTIONS(OPENRAC_GL_DEFINE)
OPENRAC_GL_ES_OPTIONAL_FUNCTIONS(OPENRAC_GL_DEFINE)
OPENRAC_GL_COMPUTE_FUNCTIONS(OPENRAC_GL_DEFINE)
OPENRAC_GL_PROGRAM_BINARY_FUNCTIONS(OPENRAC_GL_DEFINE)
#undef OPENRAC_GL_DEFINE
PFN_glClipControl glClipControl = nullptr;

namespace {

// What load() found about the current context. Written by load(), read after it on the render
// thread.
bool g_loaded = false;                            // True when every required function loaded.
Api g_api = Api::Desktop;                         // The context's API, read from GL_VERSION.
bool g_vulkan = false;                            // True on the Vulkan backend's GL surface.
bool g_parallel_compile = false;                  // True when the driver compiles on its threads.
std::set<std::string, std::less<>> g_extensions;  // The extensions the context lists.

// KHR_parallel_shader_compile's glMaxShaderCompilerThreadsKHR (ARB's has the same shape).
using PFN_glMaxShaderCompilerThreads = void(OPENRAC_GLAPI*)(GLuint count);

// OpenGL ES's forms of the desktop functions it lacks (OPENRAC_GL_DESKTOP_FUNCTIONS).
using PFN_glClearDepthf = void(OPENRAC_GLAPI*)(GLfloat depth);
PFN_glClearDepthf g_clear_depthf = nullptr;            // ES's glClearDepthf.
PFN_glPolygonMode g_polygon_mode_extension = nullptr;  // NV_ or ANGLE_polygon_mode, if any.

// Stands in for glClearDepth on ES: forwards to glClearDepthf.
void OPENRAC_GLAPI es_clear_depth(GLdouble depth) {
    g_clear_depthf(static_cast<GLfloat>(depth));
}

// Stands in for glPolygonMode on ES: forwards to the extension's form, if the driver has one.
void OPENRAC_GLAPI es_polygon_mode(GLenum face, GLenum mode) {
    // Without the extension, every polygon stays filled.
    if (g_polygon_mode_extension != nullptr) {
        g_polygon_mode_extension(face, mode);
    }
}

// Whether a desktop GL_VERSION ("4.6.0 NVIDIA ...") is at least major.minor.
bool desktop_version_at_least(const GLubyte* version, int major, int minor) {
    int got_major = 0, got_minor = 0;

    // A version string that does not start with two numbers counts as too old.
    if (version == nullptr
        || std::sscanf(reinterpret_cast<const char*>(version), "%d.%d", &got_major, &got_minor)
               != 2) {
        return false;
    }

    return got_major > major || (got_major == major && got_minor >= minor);
}

}  // namespace

bool load(GetProcAddress get, std::string& missing) {
    missing.clear();
    // A function pointer of type void (*)() converts to any other function
    // pointer type and back; that is what every GL loader relies on.
#define OPENRAC_GL_LOAD(ret, name, params)                                                         \
    name = reinterpret_cast<PFN_##name>(get(#name));                                               \
    if (name == nullptr) {                                                                         \
        missing += missing.empty() ? #name : " " #name;                                            \
    }
    OPENRAC_GL_FUNCTIONS(OPENRAC_GL_LOAD)
#define OPENRAC_COMPUTE_LOAD(ret, name, params) name = reinterpret_cast<PFN_##name>(get(#name));
    OPENRAC_GL_COMPUTE_FUNCTIONS(OPENRAC_COMPUTE_LOAD)
#undef OPENRAC_COMPUTE_LOAD

    // "OpenGL ES 3.2 ..." on an ES context, by the specification's own wording of GL_VERSION.
    const GLubyte* version = glGetString != nullptr ? glGetString(GL_VERSION) : nullptr;

    g_vulkan =
        version != nullptr
        && std::strstr(reinterpret_cast<const char*>(version), "OpenRAC on Vulkan") != nullptr;
    g_api = version != nullptr
                    && std::strncmp(reinterpret_cast<const char*>(version), "OpenGL ES", 9) == 0
                ? Api::ES
                : Api::Desktop;
    g_extensions.clear();

    // The extension list comes from glGetStringi, which a failed load leaves empty.
    if (glGetStringi != nullptr && glGetIntegerv != nullptr) {
        GLint count = 0;

        glGetIntegerv(GL_NUM_EXTENSIONS, &count);

        // Read each extension's name into the set.
        for (GLint i = 0; i < count; ++i) {
            // Keep each name the driver hands back.
            if (const GLubyte* name = glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i))) {
                g_extensions.emplace(reinterpret_cast<const char*>(name));
            }
        }
    }

    // OPENRAC_GL_HIDE_EXTENSIONS=GL_A,GL_B: the renderer acts as if the driver lacked them, to try
    // its fallbacks on a driver that has them (a phone's driver that lacks one, on a desktop).
    bool desktop_clip_control_hidden = false;

    // Without the variable, every extension the driver lists stays.
    if (const std::optional<std::string_view> hide = env::value(env::Var::GlHideExtensions)) {
        std::string_view list = *hide;

        // Take one name per comma and drop it from the set.
        while (!list.empty()) {
            const std::size_t comma = list.find(',');
            const std::string_view name = list.substr(0, comma);

            // A name the driver does not list has nothing to hide.
            if (const auto found = g_extensions.find(name); found != g_extensions.end()) {
                g_extensions.erase(found);
            }

            desktop_clip_control_hidden =
                desktop_clip_control_hidden || name == "GL_ARB_clip_control";
            list = comma == std::string_view::npos ? std::string_view() : list.substr(comma + 1);
        }
    }

    // ES's optional functions, and those the Vulkan backend carries out (glInvalidateFramebuffer):
    // a desktop context's loader may hand out a pointer for one it does not have.
#define OPENRAC_GL_LOAD_OPTIONAL(ret, name, params)                                                \
    name = g_api == Api::ES || g_vulkan ? reinterpret_cast<PFN_##name>(get(#name)) : nullptr;
    OPENRAC_GL_ES_OPTIONAL_FUNCTIONS(OPENRAC_GL_LOAD_OPTIONAL)
#undef OPENRAC_GL_LOAD_OPTIONAL
    // Program binaries: OpenGL and OpenGL ES; the Vulkan backend has caches of its own.
#define OPENRAC_GL_LOAD_BINARY(ret, name, params)                                                  \
    name = g_vulkan ? nullptr : reinterpret_cast<PFN_##name>(get(#name));
    OPENRAC_GL_PROGRAM_BINARY_FUNCTIONS(OPENRAC_GL_LOAD_BINARY)
#undef OPENRAC_GL_LOAD_BINARY
    // The driver may compile on as many threads as it likes: Shader::build hands over both stages
    // before it asks how either went.
    g_parallel_compile = false;

    // Parallel compile is a GL extension; the Vulkan backend does not offer it.
    if (!g_vulkan) {
        PFN_glMaxShaderCompilerThreads threads = nullptr;

        // KHR_ and ARB_ name the same call differently; take the first the context lists.
        if (has_extension("GL_KHR_parallel_shader_compile")) {
            threads = reinterpret_cast<PFN_glMaxShaderCompilerThreads>(
                get("glMaxShaderCompilerThreadsKHR")
            );
        } else if (has_extension("GL_ARB_parallel_shader_compile")) {
            threads = reinterpret_cast<PFN_glMaxShaderCompilerThreads>(
                get("glMaxShaderCompilerThreadsARB")
            );
        }

        // 0xFFFFFFFF lets the driver pick the count (documented: KHR_parallel_shader_compile).
        if (threads != nullptr) {
            threads(0xFFFFFFFFu);
            g_parallel_compile = true;
        }
    }

    // A loader may hand out these pointers without the extension; only the listed one is used.
    if (!has_extension("GL_EXT_multisampled_render_to_texture")) {
        glFramebufferTexture2DMultisampleEXT = nullptr;
        glRenderbufferStorageMultisampleEXT = nullptr;
    }

    // Desktop GL has the desktop functions; ES gets stand-ins built on what ES has.
    if (g_api == Api::Desktop) {
        OPENRAC_GL_DESKTOP_FUNCTIONS(OPENRAC_GL_LOAD)
    } else {
        g_clear_depthf = reinterpret_cast<PFN_glClearDepthf>(get("glClearDepthf"));

        // glClearDepthf is required on ES, so its absence fails the load.
        if (g_clear_depthf == nullptr) {
            missing += missing.empty() ? "glClearDepthf" : " glClearDepthf";
        }

        glClearDepth = es_clear_depth;
        g_polygon_mode_extension = nullptr;

        // Line mode on ES comes from NV_ or ANGLE_polygon_mode, whichever the context lists.
        if (has_extension("GL_NV_polygon_mode")) {
            g_polygon_mode_extension = reinterpret_cast<PFN_glPolygonMode>(get("glPolygonModeNV"));
        } else if (has_extension("GL_ANGLE_polygon_mode")) {
            g_polygon_mode_extension =
                reinterpret_cast<PFN_glPolygonMode>(get("glPolygonModeANGLE"));
        }

        glPolygonMode = es_polygon_mode;
    }
#undef OPENRAC_GL_LOAD
    // Native GL and ES contexts supported here have float depth-stencil. The Vulkan loader
    // exposes glClipControl only if its device supports float depth-stencil too.
    const bool desktop_clip_control =
        g_api == Api::Desktop && !desktop_clip_control_hidden
        && (desktop_version_at_least(version, 4, 5) || has_extension("GL_ARB_clip_control"));
    glClipControl = nullptr;

    // Clip control is core on Vulkan and on desktop 4.5 or ARB_clip_control; ES needs the EXT form.
    if (g_vulkan || desktop_clip_control) {
        glClipControl = reinterpret_cast<PFN_glClipControl>(get("glClipControl"));
    } else if (g_api == Api::ES && has_extension("GL_EXT_clip_control")) {
        glClipControl = reinterpret_cast<PFN_glClipControl>(get("glClipControlEXT"));
    }

    // A new context: the programs kept in memory may be another driver's.
    renderer::program_cache::reset();
    renderer::program_cache::variant_context().reset();
    g_loaded = missing.empty();

    return g_loaded;
}

bool loaded() {
    return g_loaded;
}

Api api() {
    return g_api;
}

bool is_vulkan() {
    return g_vulkan;
}

bool parallel_shader_compile() {
    return g_parallel_compile;
}

namespace {
// -1 until asked: then the environment's answer, unless set_enhanced_rendering came first.
int g_enhanced = -1;

// Returns the choice OPENRAC_ENHANCED or OPENRAC_PROBE_GI make when the setting has not.
bool enhanced_from_environment() {
    // OPENRAC_ENHANCED decides when it has a value; without one, a probe bake to light with does.
    if (!env::value(env::Var::Enhanced).value_or("").empty()) {
        return env::flag(env::Var::Enhanced);
    }

    const std::string_view probes = env::value(env::Var::ProbeGi).value_or("");

    return !probes.empty() && probes != "0";
}
}  // namespace

bool enhanced_rendering_enabled() {
    // The first call reads the environment unless set_enhanced_rendering already chose.
    if (g_enhanced < 0) {
        g_enhanced = enhanced_from_environment() ? 1 : 0;
    }

    return g_enhanced == 1;
}

void set_enhanced_rendering(bool on) {
    g_enhanced = on ? 1 : 0;
}

bool has_extension(const char* name) {
    return g_extensions.contains(std::string_view(name));
}

}  // namespace openrac::gl
