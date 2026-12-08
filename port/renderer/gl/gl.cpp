// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The GL loader (gl.h): every function pointer, filled by load() from the context's loader. On
// OpenGL ES the desktop functions it lacks get stand-ins (glClearDepth forwards to glClearDepthf,
// glPolygonMode to the extension's form when the driver has one). Also the enhanced rendering
// switch, from the setting or else OPENRAC_ENHANCED or OPENRAC_PROBE_GI.

#include "renderer/gl/gl.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <optional>
#include <set>
#include <string_view>

#include "common/env.h"
#include "renderer/gl/program_cache.h"
#include "renderer/gl/shader_variants.h"
#include "renderer/settings/render_opt.h"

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

constexpr std::size_t kMaxTexUnits = 32;

struct RawGl {
    PFN_glUseProgram glUseProgram = nullptr;
    PFN_glLinkProgram glLinkProgram = nullptr;
    PFN_glProgramBinary glProgramBinary = nullptr;
    PFN_glDeleteProgram glDeleteProgram = nullptr;
    PFN_glBindVertexArray glBindVertexArray = nullptr;
    PFN_glDeleteVertexArrays glDeleteVertexArrays = nullptr;
    PFN_glActiveTexture glActiveTexture = nullptr;
    PFN_glBindTexture glBindTexture = nullptr;
    PFN_glDeleteTextures glDeleteTextures = nullptr;
    PFN_glBindSampler glBindSampler = nullptr;
    PFN_glDeleteSamplers glDeleteSamplers = nullptr;
    PFN_glEnable glEnable = nullptr;
    PFN_glDisable glDisable = nullptr;
    PFN_glBlendFuncSeparate glBlendFuncSeparate = nullptr;
    PFN_glBlendEquation glBlendEquation = nullptr;
    PFN_glColorMask glColorMask = nullptr;
    PFN_glDepthMask glDepthMask = nullptr;
    PFN_glDepthFunc glDepthFunc = nullptr;
    PFN_glCullFace glCullFace = nullptr;
    PFN_glFrontFace glFrontFace = nullptr;
    PFN_glScissor glScissor = nullptr;
    PFN_glViewport glViewport = nullptr;
} g_raw;

struct StateCache {
    std::optional<GLuint> program, vao, active_unit;
    std::array<std::optional<GLuint>, kMaxTexUnits> tex_2d{}, sampler{};
    std::optional<bool> blend, depth_test, cull_face, scissor_test, stencil_test;
    std::optional<std::array<GLenum, 4>> blend_func;
    std::optional<GLenum> blend_eq, depth_func, cull_mode, front_face;
    std::optional<std::array<GLboolean, 4>> color_mask;
    std::optional<GLboolean> depth_mask;
    std::optional<std::array<GLint, 4>> scissor, viewport;
    void reset() { *this = StateCache{}; }
} g_cache;

bool skip_on() {
    return renderer::render_opt::enabled(renderer::render_opt::Opt::GlStateSkip);
}

template <typename T>
bool same_or_set(std::optional<T>& slot, const T& val) {
    if (!skip_on()) {
        slot.reset();
        return false;
    }
    if (slot == val) return true;
    slot = val;
    return false;
}

std::optional<bool>* cap_slot(GLenum cap) {
    switch (cap) {
        case GL_BLEND: return &g_cache.blend;
        case GL_DEPTH_TEST: return &g_cache.depth_test;
        case GL_CULL_FACE: return &g_cache.cull_face;
        case GL_SCISSOR_TEST: return &g_cache.scissor_test;
        case GL_STENCIL_TEST: return &g_cache.stencil_test;
        default: return nullptr;
    }
}

void OPENRAC_GLAPI cached_glUseProgram(GLuint p) { if (!same_or_set(g_cache.program, p)) g_raw.glUseProgram(p); }
void OPENRAC_GLAPI cached_glLinkProgram(GLuint p) {
    if (g_cache.program == p) g_cache.program.reset();
    g_raw.glLinkProgram(p);
}
void OPENRAC_GLAPI cached_glProgramBinary(GLuint p, GLenum fmt, const void* bin, GLsizei len) {
    if (g_cache.program == p) g_cache.program.reset();
    g_raw.glProgramBinary(p, fmt, bin, len);
}
void OPENRAC_GLAPI cached_glDeleteProgram(GLuint p) { if (g_cache.program == p) g_cache.program.reset(); g_raw.glDeleteProgram(p); }
void OPENRAC_GLAPI cached_glBindVertexArray(GLuint a) { if (!same_or_set(g_cache.vao, a)) g_raw.glBindVertexArray(a); }
void OPENRAC_GLAPI cached_glDeleteVertexArrays(GLsizei n, const GLuint* a) {
    for (GLsizei i = 0; a && i < n; ++i) if (g_cache.vao == a[i]) g_cache.vao.reset();
    g_raw.glDeleteVertexArrays(n, a);
}
void OPENRAC_GLAPI cached_glActiveTexture(GLenum t) {
    const GLuint u = t >= GL_TEXTURE0 ? t - GL_TEXTURE0 : kMaxTexUnits;
    if (u < kMaxTexUnits) { if (same_or_set(g_cache.active_unit, u)) return; } else g_cache.active_unit.reset();
    g_raw.glActiveTexture(t);
}
void OPENRAC_GLAPI cached_glBindTexture(GLenum target, GLuint t) {
    if (target == GL_TEXTURE_2D && g_cache.active_unit.has_value()) {
        const GLuint u = *g_cache.active_unit;
        if (u < kMaxTexUnits && same_or_set(g_cache.tex_2d[u], t)) return;
    }
    g_raw.glBindTexture(target, t);
}
void OPENRAC_GLAPI cached_glDeleteTextures(GLsizei n, const GLuint* t) {
    for (GLsizei i = 0; t && i < n; ++i) if (t[i]) for (auto& s : g_cache.tex_2d) if (s == t[i]) s.reset();
    g_raw.glDeleteTextures(n, t);
}
void OPENRAC_GLAPI cached_glBindSampler(GLuint u, GLuint s) {
    if (u < kMaxTexUnits && same_or_set(g_cache.sampler[u], s)) return;
    g_raw.glBindSampler(u, s);
}
void OPENRAC_GLAPI cached_glDeleteSamplers(GLsizei n, const GLuint* s) {
    for (GLsizei i = 0; s && i < n; ++i) if (s[i]) for (auto& slot : g_cache.sampler) if (slot == s[i]) slot.reset();
    g_raw.glDeleteSamplers(n, s);
}
void OPENRAC_GLAPI cached_glEnable(GLenum c) { if (auto* s = cap_slot(c); s && same_or_set(*s, true)) return; g_raw.glEnable(c); }
void OPENRAC_GLAPI cached_glDisable(GLenum c) { if (auto* s = cap_slot(c); s && same_or_set(*s, false)) return; g_raw.glDisable(c); }
void OPENRAC_GLAPI cached_glBlendFuncSeparate(GLenum a, GLenum b, GLenum c, GLenum d) {
    if (!same_or_set(g_cache.blend_func, {a, b, c, d})) g_raw.glBlendFuncSeparate(a, b, c, d);
}
void OPENRAC_GLAPI cached_glBlendEquation(GLenum m) { if (!same_or_set(g_cache.blend_eq, m)) g_raw.glBlendEquation(m); }
void OPENRAC_GLAPI cached_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    if (!same_or_set(g_cache.color_mask, {GLboolean(r != 0), GLboolean(g != 0), GLboolean(b != 0), GLboolean(a != 0)}))
        g_raw.glColorMask(r, g, b, a);
}
void OPENRAC_GLAPI cached_glDepthMask(GLboolean f) { if (!same_or_set(g_cache.depth_mask, GLboolean(f != 0))) g_raw.glDepthMask(f); }
void OPENRAC_GLAPI cached_glDepthFunc(GLenum f) { if (!same_or_set(g_cache.depth_func, f)) g_raw.glDepthFunc(f); }
void OPENRAC_GLAPI cached_glCullFace(GLenum m) { if (!same_or_set(g_cache.cull_mode, m)) g_raw.glCullFace(m); }
void OPENRAC_GLAPI cached_glFrontFace(GLenum m) { if (!same_or_set(g_cache.front_face, m)) g_raw.glFrontFace(m); }
void OPENRAC_GLAPI cached_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    if (!same_or_set(g_cache.scissor, {x, y, w, h})) g_raw.glScissor(x, y, w, h);
}
void OPENRAC_GLAPI cached_glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    if (!same_or_set(g_cache.viewport, {x, y, w, h})) g_raw.glViewport(x, y, w, h);
}

void install_state_cache() {
    g_cache.reset();
#define WRAP(fn) g_raw.fn = fn; fn = cached_##fn;
    WRAP(glUseProgram) WRAP(glLinkProgram) WRAP(glDeleteProgram) WRAP(glBindVertexArray)
    WRAP(glDeleteVertexArrays) WRAP(glActiveTexture) WRAP(glBindTexture) WRAP(glDeleteTextures)
    WRAP(glBindSampler) WRAP(glDeleteSamplers) WRAP(glEnable) WRAP(glDisable)
    WRAP(glBlendFuncSeparate) WRAP(glBlendEquation) WRAP(glColorMask) WRAP(glDepthMask)
    WRAP(glDepthFunc) WRAP(glCullFace) WRAP(glFrontFace) WRAP(glScissor) WRAP(glViewport)
#undef WRAP
    if (glProgramBinary != nullptr) {
        g_raw.glProgramBinary = glProgramBinary;
        glProgramBinary = cached_glProgramBinary;
    }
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

    g_loaded = missing.empty();
    if (g_loaded && !g_vulkan) {
        install_state_cache();
    } else {
        g_cache.reset();
    }

    return g_loaded;
}

void invalidate_state_cache() {
    g_cache.reset();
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
