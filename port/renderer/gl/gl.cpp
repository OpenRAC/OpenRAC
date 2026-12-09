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
// NOLINTBEGIN(readability-identifier-naming,cppcoreguidelines-avoid-non-const-global-variables): the GL function table under GL's own names, filled by load() from the context's loader
#define OPENRAC_GL_DEFINE(ret, name, params) PFN_##name name = nullptr;
OPENRAC_GL_FUNCTIONS(OPENRAC_GL_DEFINE)
OPENRAC_GL_DESKTOP_FUNCTIONS(OPENRAC_GL_DEFINE)
OPENRAC_GL_ES_OPTIONAL_FUNCTIONS(OPENRAC_GL_DEFINE)
OPENRAC_GL_COMPUTE_FUNCTIONS(OPENRAC_GL_DEFINE)
OPENRAC_GL_PROGRAM_BINARY_FUNCTIONS(OPENRAC_GL_DEFINE)
#undef OPENRAC_GL_DEFINE
PFN_glClipControl glClipControl = nullptr;

// NOLINTEND(readability-identifier-naming,cppcoreguidelines-avoid-non-const-global-variables)

namespace {

// KHR_parallel_shader_compile's glMaxShaderCompilerThreadsKHR (ARB's has the same shape).
// NOLINTNEXTLINE(readability-identifier-naming): GL's PFN_ name for the function's type
using PFN_glMaxShaderCompilerThreads = void(OPENRAC_GLAPI*)(GLuint count);

// OpenGL ES's forms of the desktop functions it lacks (OPENRAC_GL_DESKTOP_FUNCTIONS).
// NOLINTNEXTLINE(readability-identifier-naming): GL's PFN_ name for the function's type
using PFN_glClearDepthf = void(OPENRAC_GLAPI*)(GLfloat depth);

// What load() found about the current context. Written by load(), read after it on the render
// thread.
struct State {
    bool loaded = false;                            // True when every required function loaded.
    Api api = Api::Desktop;                         // The context's API, read from GL_VERSION.
    bool vulkan = false;                            // True on the Vulkan backend's GL surface.
    bool parallel_compile = false;                  // True when the driver compiles on its threads.
    std::set<std::string, std::less<>> extensions;  // The extensions the context lists.
    PFN_glClearDepthf clear_depthf = nullptr;       // ES's glClearDepthf.
    PFN_glPolygonMode polygon_mode_extension = nullptr;  // NV_ or ANGLE_polygon_mode, if any.
    // -1 until asked: then the environment's answer, unless set_enhanced_rendering came first.
    int enhanced = -1;
};

// Returns the loader's state.
State& state() {
    static State s;

    return s;
}

// Stands in for glClearDepth on ES: forwards to glClearDepthf.
void OPENRAC_GLAPI es_clear_depth(GLdouble depth) {
    state().clear_depthf(static_cast<GLfloat>(depth));
}

// Stands in for glPolygonMode on ES: forwards to the extension's form, if the driver has one.
void OPENRAC_GLAPI es_polygon_mode(GLenum face, GLenum mode) {
    // Without the extension, every polygon stays filled.
    if (state().polygon_mode_extension != nullptr) {
        state().polygon_mode_extension(face, mode);
    }
}

// Whether a desktop GL_VERSION ("4.6.0 NVIDIA ...") is at least major.minor.
bool desktop_version_at_least(const GLubyte* version, int major, int minor) {
    int got_major = 0;
    int got_minor = 0;

    // A version string that does not start with two numbers counts as too old.
    if (version == nullptr
        || std::sscanf(reinterpret_cast<const char*>(version), "%d.%d", &got_major, &got_minor)
               != 2) {
        return false;
    }

    return got_major > major || (got_major == major && got_minor >= minor);
}

// Maximum number of texture units tracked by the OpenGL state cache (documented: OpenGL 4.1).
constexpr std::size_t kMaxCachedTextureUnits = 32;

// Unwrapped OpenGL driver entry points populated when the state cache is installed.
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
};

// CPU-side copy of active OpenGL state and bindings used to skip redundant driver calls.
// Only the render thread accesses this structure.
struct StateCache {
    // Active object bindings and texture unit attachments; empty when unknown or invalidated.
    std::optional<GLuint> program;
    std::optional<GLuint> vao;
    std::optional<GLuint> active_unit;
    std::array<std::optional<GLuint>, kMaxCachedTextureUnits> tex_2d{};
    std::array<std::optional<GLuint>, kMaxCachedTextureUnits> sampler{};

    // Active boolean capability flags; empty when unknown or invalidated.
    std::optional<bool> blend;
    std::optional<bool> depth_test;
    std::optional<bool> cull_face;
    std::optional<bool> scissor_test;
    std::optional<bool> stencil_test;

    // Active blend, mask, depth, face-culling, scissor, and viewport parameters.
    std::optional<std::array<GLenum, 4>> blend_func;
    std::optional<GLenum> blend_eq;
    std::optional<std::array<GLboolean, 4>> color_mask;
    std::optional<GLboolean> depth_mask;
    std::optional<GLenum> depth_func;
    std::optional<GLenum> cull_mode;
    std::optional<GLenum> front_face;
    std::optional<std::array<GLint, 4>> scissor;
    std::optional<std::array<GLint, 4>> viewport;

    // Clears all tracked state so subsequent calls forward directly to the driver.
    void reset() { *this = StateCache{}; }
};

// Unwrapped driver entry points saved during load(); accessed only on the render thread.
RawGl g_raw;

// Active OpenGL state shadow for native GL and ES contexts; accessed only on the render thread.
StateCache g_cache;

// Returns true when the gl-state-skip registry optimisation is active.
bool skip_enabled() {
    return renderer::render_opt::enabled(renderer::render_opt::Opt::GlStateSkip);
}

// Updates `slot` with `value` when skipping is enabled; returns true if the value already matched.
template <typename T>
bool same_or_set(std::optional<T>& slot, const T& value) {
    // Clear the slot when disabled so re-enabling cannot match stale state.
    if (!skip_enabled()) {
        slot.reset();
        return false;
    }

    // Skip the driver call when the requested value matches the active state.
    if (slot == value) {
        return true;
    }

    slot = value;

    return false;
}

// Returns the tracked state slot for `cap`, or null when `cap` is not shadowed.
std::optional<bool>* cap_slot(GLenum cap) {
    // Map shadowed capability enums to their state cache slots.
    switch (cap) {
        case GL_BLEND:
            return &g_cache.blend;
        case GL_DEPTH_TEST:
            return &g_cache.depth_test;
        case GL_CULL_FACE:
            return &g_cache.cull_face;
        case GL_SCISSOR_TEST:
            return &g_cache.scissor_test;
        case GL_STENCIL_TEST:
            return &g_cache.stencil_test;
        default:
            // Unshadowed capabilities always forward directly to the driver.
            return nullptr;
    }
}

// Binds `program` only when it differs from the currently active program.
void OPENRAC_GLAPI cached_glUseProgram(GLuint program) {
    // Avoid redundant program switches on consecutive draws.
    if (same_or_set(g_cache.program, program)) {
        return;
    }

    g_raw.glUseProgram(program);
}

// Links `program` and invalidates the cached program if `program` is currently bound.
void OPENRAC_GLAPI cached_glLinkProgram(GLuint program) {
    // Re-linking requires a fresh glUseProgram call to activate the new executable.
    if (g_cache.program == program) {
        g_cache.program.reset();
    }

    g_raw.glLinkProgram(program);
}

// Loads a binary into `program` and invalidates the cached program if it is currently bound.
void OPENRAC_GLAPI
cached_glProgramBinary(GLuint program, GLenum format, const void* binary, GLsizei length) {
    // Replacing the executable requires a fresh glUseProgram call before drawing.
    if (g_cache.program == program) {
        g_cache.program.reset();
    }

    g_raw.glProgramBinary(program, format, binary, length);
}

// Deletes `program` and clears its cached binding so recycled names cannot collide.
void OPENRAC_GLAPI cached_glDeleteProgram(GLuint program) {
    // Drop the cached id before the driver can reuse the handle.
    if (g_cache.program == program) {
        g_cache.program.reset();
    }

    g_raw.glDeleteProgram(program);
}

// Binds `array` only when it differs from the currently active vertex array.
void OPENRAC_GLAPI cached_glBindVertexArray(GLuint array) {
    // Avoid redundant VAO binds between draws sharing the same vertex layout.
    if (same_or_set(g_cache.vao, array)) {
        return;
    }

    g_raw.glBindVertexArray(array);
}

// Deletes `n` vertex arrays in `arrays` and clears matching cached bindings.
void OPENRAC_GLAPI cached_glDeleteVertexArrays(GLsizei n, const GLuint* arrays) {
    // Clear the cached VAO if any deleted handle matches it.
    if (arrays != nullptr) {
        // Inspect each deleted handle against the active VAO slot.
        for (GLsizei index = 0; index < n; ++index) {
            // Reset the slot when its handle is deleted.
            if (g_cache.vao == arrays[index]) {
                g_cache.vao.reset();
            }
        }
    }

    g_raw.glDeleteVertexArrays(n, arrays);
}

// Selects active texture unit `texture` only when it differs from the current unit.
void OPENRAC_GLAPI cached_glActiveTexture(GLenum texture) {
    const GLuint unit = texture >= GL_TEXTURE0 ? (texture - GL_TEXTURE0) : kMaxCachedTextureUnits;

    // Track units within the fixed cache array and bypass out-of-range enums.
    if (unit < kMaxCachedTextureUnits) {
        // Skip switching when the requested texture unit is already active.
        if (same_or_set(g_cache.active_unit, unit)) {
            return;
        }
    } else {
        g_cache.active_unit.reset();
    }

    g_raw.glActiveTexture(texture);
}

// Binds `texture` to `target` on the active unit, skipping duplicate 2D texture binds.
void OPENRAC_GLAPI cached_glBindTexture(GLenum target, GLuint texture) {
    // Deduplicate 2D texture binds when the active texture unit is known.
    if (target == GL_TEXTURE_2D && g_cache.active_unit.has_value()) {
        const GLuint unit = *g_cache.active_unit;

        // Skip binding when the same 2D texture is already attached to this unit.
        if (unit < kMaxCachedTextureUnits && same_or_set(g_cache.tex_2d[unit], texture)) {
            return;
        }
    }

    g_raw.glBindTexture(target, texture);
}

// Deletes `n` textures in `textures` and clears any matching cached unit bindings.
void OPENRAC_GLAPI cached_glDeleteTextures(GLsizei n, const GLuint* textures) {
    // Evict deleted texture handles from every cached texture unit slot.
    if (textures != nullptr) {
        // Check each deleted texture id across all tracked units.
        for (GLsizei index = 0; index < n; ++index) {
            // Ignore zero handles, which OpenGL silently ignores on delete.
            if (textures[index] == 0) {
                continue;
            }

            // Clear any unit slot holding the deleted texture handle.
            for (auto& slot : g_cache.tex_2d) {
                // Reset matching unit slots so recycled texture names cannot collide.
                if (slot == textures[index]) {
                    slot.reset();
                }
            }
        }
    }

    g_raw.glDeleteTextures(n, textures);
}

// Binds `sampler` to `unit` only when it differs from the unit's current sampler.
void OPENRAC_GLAPI cached_glBindSampler(GLuint unit, GLuint sampler) {
    // Skip redundant sampler binds on tracked texture units.
    if (unit < kMaxCachedTextureUnits && same_or_set(g_cache.sampler[unit], sampler)) {
        return;
    }

    g_raw.glBindSampler(unit, sampler);
}

// Deletes `n` samplers in `samplers` and clears any matching cached unit bindings.
void OPENRAC_GLAPI cached_glDeleteSamplers(GLsizei n, const GLuint* samplers) {
    // Evict deleted sampler handles from every cached sampler unit slot.
    if (samplers != nullptr) {
        // Check each deleted sampler id across all tracked units.
        for (GLsizei index = 0; index < n; ++index) {
            // Ignore zero handles, which OpenGL silently ignores on delete.
            if (samplers[index] == 0) {
                continue;
            }

            // Clear any unit slot holding the deleted sampler handle.
            for (auto& slot : g_cache.sampler) {
                // Reset matching unit slots so recycled sampler names cannot collide.
                if (slot == samplers[index]) {
                    slot.reset();
                }
            }
        }
    }

    g_raw.glDeleteSamplers(n, samplers);
}

// Enables capability `cap`, skipping the driver call when already enabled.
void OPENRAC_GLAPI cached_glEnable(GLenum cap) {
    // Check shadowed boolean capabilities before forwarding to the driver.
    if (auto* slot = cap_slot(cap)) {
        // Skip enabling when the capability is already active.
        if (same_or_set(*slot, true)) {
            return;
        }
    }

    g_raw.glEnable(cap);
}

// Disables capability `cap`, skipping the driver call when already disabled.
void OPENRAC_GLAPI cached_glDisable(GLenum cap) {
    // Check shadowed boolean capabilities before forwarding to the driver.
    if (auto* slot = cap_slot(cap)) {
        // Skip disabling when the capability is already inactive.
        if (same_or_set(*slot, false)) {
            return;
        }
    }

    g_raw.glDisable(cap);
}

// Sets separate RGB and alpha blend factors only when they differ from current state.
void OPENRAC_GLAPI
cached_glBlendFuncSeparate(GLenum src_rgb, GLenum dst_rgb, GLenum src_a, GLenum dst_a) {
    const std::array<GLenum, 4> next{src_rgb, dst_rgb, src_a, dst_a};

    // Skip redundant blend factor updates.
    if (same_or_set(g_cache.blend_func, next)) {
        return;
    }

    g_raw.glBlendFuncSeparate(src_rgb, dst_rgb, src_a, dst_a);
}

// Sets blend equation `mode` only when it differs from the current equation.
void OPENRAC_GLAPI cached_glBlendEquation(GLenum mode) {
    // Skip redundant blend equation updates.
    if (same_or_set(g_cache.blend_eq, mode)) {
        return;
    }

    g_raw.glBlendEquation(mode);
}

// Sets the framebuffer colour write mask only when any channel changes.
void OPENRAC_GLAPI cached_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    const std::array<GLboolean, 4> next{
        static_cast<GLboolean>(r != 0),
        static_cast<GLboolean>(g != 0),
        static_cast<GLboolean>(b != 0),
        static_cast<GLboolean>(a != 0)
    };

    // Skip redundant colour mask updates.
    if (same_or_set(g_cache.color_mask, next)) {
        return;
    }

    g_raw.glColorMask(r, g, b, a);
}

// Enables or disables depth buffer writing only when `flag` changes.
void OPENRAC_GLAPI cached_glDepthMask(GLboolean flag) {
    const auto normalized = static_cast<GLboolean>(flag != 0);

    // Skip redundant depth write mask updates.
    if (same_or_set(g_cache.depth_mask, normalized)) {
        return;
    }

    g_raw.glDepthMask(flag);
}

// Sets depth comparison function `func` only when it differs from current state.
void OPENRAC_GLAPI cached_glDepthFunc(GLenum func) {
    // Skip redundant depth function updates.
    if (same_or_set(g_cache.depth_func, func)) {
        return;
    }

    g_raw.glDepthFunc(func);
}

// Sets face culling mode `mode` only when it differs from current state.
void OPENRAC_GLAPI cached_glCullFace(GLenum mode) {
    // Skip redundant cull face mode updates.
    if (same_or_set(g_cache.cull_mode, mode)) {
        return;
    }

    g_raw.glCullFace(mode);
}

// Sets front-face winding order `mode` only when it differs from current state.
void OPENRAC_GLAPI cached_glFrontFace(GLenum mode) {
    // Skip redundant front-face winding updates.
    if (same_or_set(g_cache.front_face, mode)) {
        return;
    }

    g_raw.glFrontFace(mode);
}

// Sets the scissor box rectangle only when its position or size changes.
void OPENRAC_GLAPI cached_glScissor(GLint x, GLint y, GLsizei width, GLsizei height) {
    const std::array<GLint, 4> next{x, y, width, height};

    // Skip redundant scissor rectangle updates.
    if (same_or_set(g_cache.scissor, next)) {
        return;
    }

    g_raw.glScissor(x, y, width, height);
}

// Sets the viewport rectangle only when its position or size changes.
void OPENRAC_GLAPI cached_glViewport(GLint x, GLint y, GLsizei width, GLsizei height) {
    const std::array<GLint, 4> next{x, y, width, height};

    // Skip redundant viewport rectangle updates.
    if (same_or_set(g_cache.viewport, next)) {
        return;
    }

    g_raw.glViewport(x, y, width, height);
}

// Replaces one loaded GL entry point in `target` with `wrapper` while saving it in `saved`.
template <typename Fn>
void wrap_entry(Fn& target, Fn& saved, Fn wrapper) {
    saved = target;
    target = wrapper;
}

// Wraps loaded OpenGL state and binding entry points with the CPU state cache.
void install_state_cache() {
    g_cache.reset();
    wrap_entry(glUseProgram, g_raw.glUseProgram, cached_glUseProgram);
    wrap_entry(glLinkProgram, g_raw.glLinkProgram, cached_glLinkProgram);
    wrap_entry(glDeleteProgram, g_raw.glDeleteProgram, cached_glDeleteProgram);
    wrap_entry(glBindVertexArray, g_raw.glBindVertexArray, cached_glBindVertexArray);
    wrap_entry(glDeleteVertexArrays, g_raw.glDeleteVertexArrays, cached_glDeleteVertexArrays);
    wrap_entry(glActiveTexture, g_raw.glActiveTexture, cached_glActiveTexture);
    wrap_entry(glBindTexture, g_raw.glBindTexture, cached_glBindTexture);
    wrap_entry(glDeleteTextures, g_raw.glDeleteTextures, cached_glDeleteTextures);
    wrap_entry(glBindSampler, g_raw.glBindSampler, cached_glBindSampler);
    wrap_entry(glDeleteSamplers, g_raw.glDeleteSamplers, cached_glDeleteSamplers);
    wrap_entry(glEnable, g_raw.glEnable, cached_glEnable);
    wrap_entry(glDisable, g_raw.glDisable, cached_glDisable);
    wrap_entry(glBlendFuncSeparate, g_raw.glBlendFuncSeparate, cached_glBlendFuncSeparate);
    wrap_entry(glBlendEquation, g_raw.glBlendEquation, cached_glBlendEquation);
    wrap_entry(glColorMask, g_raw.glColorMask, cached_glColorMask);
    wrap_entry(glDepthMask, g_raw.glDepthMask, cached_glDepthMask);
    wrap_entry(glDepthFunc, g_raw.glDepthFunc, cached_glDepthFunc);
    wrap_entry(glCullFace, g_raw.glCullFace, cached_glCullFace);
    wrap_entry(glFrontFace, g_raw.glFrontFace, cached_glFrontFace);
    wrap_entry(glScissor, g_raw.glScissor, cached_glScissor);
    wrap_entry(glViewport, g_raw.glViewport, cached_glViewport);

    // Program binary entry points are optional and absent on contexts without the extension.
    if (glProgramBinary != nullptr) {
        wrap_entry(glProgramBinary, g_raw.glProgramBinary, cached_glProgramBinary);
    }
}

// Adds `name` to the space-separated list of what is missing.
void note_missing(std::string& missing, const char* name) {
    // The first name has no space before it.
    if (!missing.empty()) {
        missing += ' ';
    }

    missing += name;
}

}  // namespace

// NOLINTBEGIN(bugprone-macro-parentheses): `name` is pasted into a type name and an identifier, which parentheses would break
// Loads the required functions and the optional compute ones; lists the missing required ones.
void load_required(GetProcAddress get, std::string& missing) {
    // A function pointer of type void (*)() converts to any other function
    // pointer type and back; that is what every GL loader relies on.
#define OPENRAC_GL_LOAD(ret, name, params)                                                         \
    name = reinterpret_cast<PFN_##name>(get(#name));                                               \
    if (name == nullptr) {                                                                         \
        note_missing(missing, #name);                                                              \
    }
    OPENRAC_GL_FUNCTIONS(OPENRAC_GL_LOAD)
#undef OPENRAC_GL_LOAD
#define OPENRAC_COMPUTE_LOAD(ret, name, params) name = reinterpret_cast<PFN_##name>(get(#name));
    OPENRAC_GL_COMPUTE_FUNCTIONS(OPENRAC_COMPUTE_LOAD)
#undef OPENRAC_COMPUTE_LOAD
}

// Loads the desktop functions; lists the missing ones.
void load_desktop(GetProcAddress get, std::string& missing) {
    // As load_required's.
#define OPENRAC_GL_LOAD(ret, name, params)                                                         \
    name = reinterpret_cast<PFN_##name>(get(#name));                                               \
    if (name == nullptr) {                                                                         \
        note_missing(missing, #name);                                                              \
    }
    OPENRAC_GL_DESKTOP_FUNCTIONS(OPENRAC_GL_LOAD)
#undef OPENRAC_GL_LOAD
}

// Loads ES's optional functions and the program binary ones, as far as the context has them.
void load_optional(GetProcAddress get) {
    const State& s = state();

    // ES's optional functions, and those the Vulkan backend carries out (glInvalidateFramebuffer):
    // a desktop context's loader may hand out a pointer for one it does not have.
#define OPENRAC_GL_LOAD_OPTIONAL(ret, name, params)                                                \
    name = s.api == Api::ES || s.vulkan ? reinterpret_cast<PFN_##name>(get(#name)) : nullptr;
    OPENRAC_GL_ES_OPTIONAL_FUNCTIONS(OPENRAC_GL_LOAD_OPTIONAL)
#undef OPENRAC_GL_LOAD_OPTIONAL
    // Program binaries: OpenGL and OpenGL ES; the Vulkan backend has caches of its own.
#define OPENRAC_GL_LOAD_BINARY(ret, name, params)                                                  \
    name = s.vulkan ? nullptr : reinterpret_cast<PFN_##name>(get(#name));
    OPENRAC_GL_PROGRAM_BINARY_FUNCTIONS(OPENRAC_GL_LOAD_BINARY)
#undef OPENRAC_GL_LOAD_BINARY
}

// NOLINTEND(bugprone-macro-parentheses)

// Reads which API and backend the context is from its GL_VERSION.
void read_version(const GLubyte* version) {
    State& s = state();

    s.vulkan =
        version != nullptr
        && std::strstr(reinterpret_cast<const char*>(version), "OpenRAC on Vulkan") != nullptr;
    s.api = Api::Desktop;

    // "OpenGL ES 3.2 ..." on an ES context, by the specification's own wording of GL_VERSION.
    if (version != nullptr
        && std::strncmp(reinterpret_cast<const char*>(version), "OpenGL ES", 9) == 0) {
        s.api = Api::ES;
    }
}

// Reads the extensions the context lists into the state.
void read_extensions() {
    State& s = state();

    s.extensions.clear();

    // The extension list comes from glGetStringi, which a failed load leaves empty.
    if (glGetStringi != nullptr && glGetIntegerv != nullptr) {
        GLint count = 0;

        glGetIntegerv(GL_NUM_EXTENSIONS, &count);

        // Read each extension's name into the set.
        for (GLint i = 0; i < count; ++i) {
            // Keep each name the driver hands back.
            if (const GLubyte* name = glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i))) {
                s.extensions.emplace(reinterpret_cast<const char*>(name));
            }
        }
    }
}

// OPENRAC_GL_HIDE_EXTENSIONS=GL_A,GL_B: the renderer acts as if the driver lacked them, to try its
// fallbacks on a driver that has them (a phone's driver that lacks one, on a desktop). Returns
// whether GL_ARB_clip_control was named.
bool hide_extensions() {
    State& s = state();
    bool clip_control_hidden = false;
    const std::optional<std::string_view> hide = env::value(env::Var::GlHideExtensions);

    // Without the variable, every extension the driver lists stays.
    if (!hide) {
        return false;
    }

    std::string_view list = *hide;

    // Take one name per comma and drop it from the set.
    while (!list.empty()) {
        const std::size_t comma = list.find(',');
        const std::string_view name = list.substr(0, comma);

        // A name the driver does not list has nothing to hide.
        if (const auto found = s.extensions.find(name); found != s.extensions.end()) {
            s.extensions.erase(found);
        }

        clip_control_hidden = clip_control_hidden || name == "GL_ARB_clip_control";
        list = comma == std::string_view::npos ? std::string_view() : list.substr(comma + 1);
    }

    return clip_control_hidden;
}

// The driver may compile on as many threads as it likes: Shader::build hands over both stages
// before it asks how either went.
void enable_parallel_compile(GetProcAddress get) {
    State& s = state();

    s.parallel_compile = false;

    // Parallel compile is a GL extension; the Vulkan backend does not offer it.
    if (s.vulkan) {
        return;
    }

    PFN_glMaxShaderCompilerThreads threads = nullptr;

    // KHR_ and ARB_ name the same call differently; take the first the context lists.
    if (has_extension("GL_KHR_parallel_shader_compile")) {
        threads =
            reinterpret_cast<PFN_glMaxShaderCompilerThreads>(get("glMaxShaderCompilerThreadsKHR"));
    } else if (has_extension("GL_ARB_parallel_shader_compile")) {
        threads =
            reinterpret_cast<PFN_glMaxShaderCompilerThreads>(get("glMaxShaderCompilerThreadsARB"));
    }

    // 0xFFFFFFFF lets the driver pick the count (documented: KHR_parallel_shader_compile).
    if (threads != nullptr) {
        threads(0xFFFFFFFFu);
        s.parallel_compile = true;
    }
}

// ES's stand-ins for the desktop functions it lacks, built on what ES has; lists glClearDepthf
// when it is missing.
void load_es_stand_ins(GetProcAddress get, std::string& missing) {
    State& s = state();

    s.clear_depthf = reinterpret_cast<PFN_glClearDepthf>(get("glClearDepthf"));

    // glClearDepthf is required on ES, so its absence fails the load.
    if (s.clear_depthf == nullptr) {
        note_missing(missing, "glClearDepthf");
    }

    glClearDepth = es_clear_depth;
    s.polygon_mode_extension = nullptr;

    // Line mode on ES comes from NV_ or ANGLE_polygon_mode, whichever the context lists.
    if (has_extension("GL_NV_polygon_mode")) {
        s.polygon_mode_extension = reinterpret_cast<PFN_glPolygonMode>(get("glPolygonModeNV"));
    } else if (has_extension("GL_ANGLE_polygon_mode")) {
        s.polygon_mode_extension = reinterpret_cast<PFN_glPolygonMode>(get("glPolygonModeANGLE"));
    }

    glPolygonMode = es_polygon_mode;
}

// Native GL and ES contexts supported here have float depth-stencil. The Vulkan loader exposes
// glClipControl only if its device supports float depth-stencil too.
void load_clip_control(GetProcAddress get, const GLubyte* version, bool desktop_hidden) {
    const State& s = state();

    const bool desktop_clip_control =
        s.api == Api::Desktop && !desktop_hidden
        && (desktop_version_at_least(version, 4, 5) || has_extension("GL_ARB_clip_control"));

    glClipControl = nullptr;

    // Clip control is core on Vulkan and on desktop 4.5 or ARB_clip_control; ES needs the EXT form.
    if (s.vulkan || desktop_clip_control) {
        glClipControl = reinterpret_cast<PFN_glClipControl>(get("glClipControl"));
    } else if (s.api == Api::ES && has_extension("GL_EXT_clip_control")) {
        glClipControl = reinterpret_cast<PFN_glClipControl>(get("glClipControlEXT"));
    }
}

}  // namespace

bool load(GetProcAddress get, std::string& missing) {
    missing.clear();
    load_required(get, missing);

    const GLubyte* version = glGetString != nullptr ? glGetString(GL_VERSION) : nullptr;

    read_version(version);
    read_extensions();

    const bool desktop_clip_control_hidden = hide_extensions();

    load_optional(get);
    enable_parallel_compile(get);

    // A loader may hand out these pointers without the extension; only the listed one is used.
    if (!has_extension("GL_EXT_multisampled_render_to_texture")) {
        glFramebufferTexture2DMultisampleEXT = nullptr;
        glRenderbufferStorageMultisampleEXT = nullptr;
    }

    // Desktop GL has the desktop functions; ES gets stand-ins built on what ES has.
    if (state().api == Api::Desktop) {
        load_desktop(get, missing);
    } else {
        load_es_stand_ins(get, missing);
    }

    load_clip_control(get, version, desktop_clip_control_hidden);
    // A new context: the programs kept in memory may be another driver's.
    renderer::program_cache::reset();
    renderer::program_cache::variant_context().reset();
    state().loaded = missing.empty();

    // Install the state cache on native OpenGL and ES contexts; Vulkan tracks its own state.
    if (state().loaded && !is_vulkan()) {
        install_state_cache();
    } else {
        g_cache.reset();
    }

    return state().loaded;
}

// Clears all cached OpenGL state and bindings so subsequent calls forward to the driver.
void invalidate_state_cache() {
    g_cache.reset();
}

bool loaded() {
    return state().loaded;
}

Api api() {
    return state().api;
}

bool is_vulkan() {
    return state().vulkan;
}

bool parallel_shader_compile() {
    return state().parallel_compile;
}

namespace {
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
    State& s = state();

    // The first call reads the environment unless set_enhanced_rendering already chose.
    if (s.enhanced < 0) {
        s.enhanced = enhanced_from_environment() ? 1 : 0;
    }

    return s.enhanced == 1;
}

void set_enhanced_rendering(bool on) {
    state().enhanced = on ? 1 : 0;
}

bool has_extension(const char* name) {
    return state().extensions.contains(std::string_view(name));
}

}  // namespace openrac::gl
