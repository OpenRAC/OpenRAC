// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The GL statistics' code (gl_stats.h): the counting functions put in front of gl.h's, the lists of
// textures and programs, and the GPU timer queries, whose functions (beyond gl.h's list) this file
// loads itself. Only the render thread touches its state.

#include "renderer/gl/gl_stats.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <unordered_map>

#include "common/log.h"
#include "common/stats.h"
#include "renderer/gl/shader_variants.h"

namespace openrac::renderer::gl_stats {

using namespace openrac::gl;

namespace {

// ---- OpenGL beyond gl.h's list: timer queries, and what reloading a program reads and sets ----

// The GL constants this file needs beyond gl.h's, with the registry's values (documented).
constexpr GLenum GL_TIME_ELAPSED = 0x88BF;
constexpr GLenum GL_QUERY_RESULT = 0x8866;
constexpr GLenum GL_QUERY_RESULT_AVAILABLE = 0x8867;
constexpr GLenum GL_ACTIVE_UNIFORMS = 0x8B86;
constexpr GLenum GL_FLOAT_VEC2 = 0x8B50;
constexpr GLenum GL_FLOAT_VEC3 = 0x8B51;
constexpr GLenum GL_FLOAT_VEC4 = 0x8B52;
constexpr GLenum GL_INT_VEC2 = 0x8B53;
constexpr GLenum GL_INT_VEC3 = 0x8B54;
constexpr GLenum GL_INT_VEC4 = 0x8B55;
constexpr GLenum GL_FLOAT_MAT3 = 0x8B5B;
constexpr GLenum GL_FLOAT_MAT4 = 0x8B5C;
// GL's 64-bit unsigned type, for query results.
using GLuint64 = std::uint64_t;

// The extra GL functions this file loads: return type, name, parameters.
// clang-format off
#define OPENRAC_GL_STATS_FUNCTIONS(X)                                                              \
    X(void, glGenQueries, (GLsizei n, GLuint *ids))                                                \
    X(void, glDeleteQueries, (GLsizei n, const GLuint *ids))                                       \
    X(void, glBeginQuery, (GLenum target, GLuint id))                                              \
    X(void, glEndQuery, (GLenum target))                                                           \
    X(void, glGetQueryObjectuiv, (GLuint id, GLenum pname, GLuint *params))                        \
    X(void, glGetQueryObjectui64v, (GLuint id, GLenum pname, GLuint64 *params))                    \
    X(void, glGetActiveUniform, (GLuint program, GLuint index, GLsizei size, GLsizei *length,      \
                                 GLint *count, GLenum *type, GLchar *name))                        \
    X(void, glGetUniformfv, (GLuint program, GLint location, GLfloat *params))                     \
    X(void, glGetUniformiv, (GLuint program, GLint location, GLint *params))                       \
    X(void, glGetAttachedShaders, (GLuint program, GLsizei max, GLsizei *count, GLuint *shaders))  \
    X(void, glDetachShader, (GLuint program, GLuint shader))                                       \
    X(void, glUniform1fv, (GLint location, GLsizei count, const GLfloat *value))                   \
    X(void, glUniform2fv, (GLint location, GLsizei count, const GLfloat *value))                   \
    X(void, glUniform3fv, (GLint location, GLsizei count, const GLfloat *value))                   \
    X(void, glUniform1iv, (GLint location, GLsizei count, const GLint *value))                     \
    X(void, glUniform2iv, (GLint location, GLsizei count, const GLint *value))                     \
    X(void, glUniform3iv, (GLint location, GLsizei count, const GLint *value))                     \
    X(void, glUniform4iv, (GLint location, GLsizei count, const GLint *value))                     \
    X(void, glUniformMatrix3fv, (GLint location, GLsizei count, GLboolean transpose,               \
                                 const GLfloat *value))
// clang-format on

// Declares and defines each extra function's pointer, empty until install() loads it.
// NOLINTBEGIN(readability-identifier-naming,cppcoreguidelines-avoid-non-const-global-variables,bugprone-macro-parentheses): GL functions under GL's own names, filled by install() from the context's loader; `params` is a parameter list, not an expression
#define OPENRAC_GL_STATS_DEFINE(ret, name, params)                                                 \
    using PFN_##name = ret(OPENRAC_GLAPI*) params;                                                 \
    PFN_##name name = nullptr;
OPENRAC_GL_STATS_FUNCTIONS(OPENRAC_GL_STATS_DEFINE)
#undef OPENRAC_GL_STATS_DEFINE

// The functions of gl.h that are counted, as the context gave them.
// Each member is the GL function of the same name that install() put a counter in front of.
struct Real {
    PFN_glDrawArrays glDrawArrays = nullptr;
    PFN_glDrawElements glDrawElements = nullptr;
    PFN_glDrawElementsInstanced glDrawElementsInstanced = nullptr;
    PFN_glActiveTexture glActiveTexture = nullptr;
    PFN_glBindTexture glBindTexture = nullptr;
    PFN_glTexImage2D glTexImage2D = nullptr;
    PFN_glGenerateMipmap glGenerateMipmap = nullptr;
    PFN_glDeleteTextures glDeleteTextures = nullptr;
    PFN_glBufferData glBufferData = nullptr;
    PFN_glBufferSubData glBufferSubData = nullptr;
    PFN_glUseProgram glUseProgram = nullptr;
    PFN_glBindFramebuffer glBindFramebuffer = nullptr;
    PFN_glCreateShader glCreateShader = nullptr;
    PFN_glShaderSource glShaderSource = nullptr;
    PFN_glCompileShader glCompileShader = nullptr;
    PFN_glDeleteShader glDeleteShader = nullptr;
    PFN_glAttachShader glAttachShader = nullptr;
    PFN_glLinkProgram glLinkProgram = nullptr;
    PFN_glDeleteProgram glDeleteProgram = nullptr;
};

// NOLINTEND(readability-identifier-naming,cppcoreguidelines-avoid-non-const-global-variables,bugprone-macro-parentheses)

// A 2D texture given an image, as its size is counted.
struct Texture {
    std::uint64_t base = 0;  // Level 0's bytes.
    bool mipmaps = false;    // True once glGenerateMipmap has run on it.
};

// A shader object as it was made: its stage and its source.
struct ShaderObject {
    GLenum type = 0;     // GL_VERTEX_SHADER or GL_FRAGMENT_SHADER.
    std::string source;  // The text glShaderSource gave it.
};

// A program: what the overlay shows, and the sources it was linked from.
struct ProgramRecord {
    Program shown;  // The overlay's view of it.
    // The sources it was linked from, for the overlay and for reload().
    std::string vertex_source, fragment_source;
};

// A timer query that has ended and waits for its result.
struct Pending {
    GLuint query;          // The query's id.
    std::uint64_t serial;  // The frame serial stats handed to timer_begin.
    int section;           // The section it timed.
};

// The texture units whose 2D binding is tracked.
constexpr int kUnits = 32;
// The most failures kept; the oldest goes first.
constexpr std::size_t kMaxFailures = 32;

// Everything this file keeps. Only the render thread, the one with the context, touches it.
struct State {
    bool installed = false;  // True once install() has run.
    Real real;               // The functions the counters forward to.
    Info info;               // What install() read of the context.
    // Textures: what is bound to GL_TEXTURE_2D on each unit, and every texture given an image.
    int unit = 0;
    GLuint bound[kUnits] = {};
    std::unordered_map<GLuint, Texture> textures;
    std::uint64_t texture_bytes = 0;
    // Shaders and programs.
    std::unordered_map<GLuint, ShaderObject> shaders;
    std::map<GLuint, ProgramRecord> programs;  // by id: the order they were made in, nearly always
    GLuint program = 0;                        // in use
    std::vector<std::string> failures;
    // Timer queries: ids free to use, the one running, those waiting for their result.
    std::vector<GLuint> free_queries;
    bool query_running = false;
    std::vector<Pending> pending;
};

// Returns the one State, made on first use.
State& state() {
    static State s;

    return s;
}

// Returns a texture's bytes: level 0, and a third more with mipmaps.
std::uint64_t bytes_of(const Texture& t) {
    return t.mipmaps ? t.base + t.base / 3 : t.base;
}

// Keeps `text` as the newest failure, without its trailing newlines, nulls and spaces.
void add_failure(std::string text) {
    State& s = state();

    // Driver logs end in newlines or a null; the overlay shows one tidy line.
    while (!text.empty() && (text.back() == '\n' || text.back() == '\0' || text.back() == ' ')) {
        text.pop_back();
    }

    // The list is capped; the oldest failure makes room.
    if (s.failures.size() >= kMaxFailures) {
        s.failures.erase(s.failures.begin());
    }

    s.failures.push_back(std::move(text));
}

// The built-in file a source is, by its text; null when it is none (put together at run time).
const stats::ShaderFile* file_of(const std::string& source) {
    // A source is a built-in file only when its text is that file's whole text.
    for (const stats::ShaderFile& f : stats::embedded_shaders()) {
        // The first file with the same text is the one.
        if (source == f.text) {
            return &f;
        }
    }

    return nullptr;
}

// Returns the part of `path` after its last slash.
std::string base_name(const std::string& path) {
    const std::size_t slash = path.find_last_of('/');

    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// ---- The counting functions ----

// Returns how many triangles a draw of `count` vertices in `mode` makes; 0 for points and lines.
std::uint64_t triangles_of(GLenum mode, GLsizei count) {
    // Fewer than three vertices make no triangle in any mode.
    if (count < 3) {
        return 0;
    }

    // A list takes three vertices a triangle; a strip or fan adds one per vertex after the second.
    switch (mode) {
        case GL_TRIANGLES:
            return static_cast<std::uint64_t>(count) / 3;
        case GL_TRIANGLE_STRIP:
        case GL_TRIANGLE_FAN:
            return static_cast<std::uint64_t>(count) - 2;
        default:
            return 0;
    }
}

// The counting functions below each count what their call does, then call the real function.
// Hot path: they run on every draw.

// Counts a draw and its triangles.
void OPENRAC_GLAPI counted_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    stats::count(stats::Counter::DrawCalls);
    stats::count(stats::Counter::Triangles, triangles_of(mode, count));
    state().real.glDrawArrays(mode, first, count);
}

// Counts a draw and its triangles.
void OPENRAC_GLAPI
counted_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    stats::count(stats::Counter::DrawCalls);
    stats::count(stats::Counter::Triangles, triangles_of(mode, count));
    state().real.glDrawElements(mode, count, type, indices);
}

// Counts a draw and the triangles of all its instances.
void OPENRAC_GLAPI counted_glDrawElementsInstanced(
    GLenum mode, GLsizei count, GLenum type, const void* indices, GLsizei instances
) {
    stats::count(stats::Counter::DrawCalls);
    stats::count(
        stats::Counter::Triangles,
        triangles_of(mode, count) * static_cast<std::uint64_t>(std::max(instances, 0))
    );
    state().real.glDrawElementsInstanced(mode, count, type, indices, instances);
}

// Notes which unit later binds go to; a unit past kUnits is tracked as unit 0.
void OPENRAC_GLAPI counted_glActiveTexture(GLenum texture) {
    State& s = state();
    const int unit = static_cast<int>(texture - GL_TEXTURE0);

    // A unit past the tracked ones is counted against unit 0.
    s.unit = unit >= 0 && unit < kUnits ? unit : 0;
    s.real.glActiveTexture(texture);
}

// Notes the 2D texture bound on the current unit.
void OPENRAC_GLAPI counted_glBindTexture(GLenum target, GLuint texture) {
    State& s = state();

    // Only 2D textures are counted.
    if (target == GL_TEXTURE_2D) {
        s.bound[s.unit] = texture;
    }

    s.real.glBindTexture(target, texture);
}

// Sizes the bound texture from its level 0 image, and counts an upload when pixels come with it.
// NOLINTNEXTLINE(readability-function-size): glTexImage2D, GL's own parameter list
void OPENRAC_GLAPI counted_glTexImage2D(
    GLenum target,
    GLint level,
    GLint internal_format,
    GLsizei w,
    GLsizei h,
    GLint border,
    GLenum format,
    GLenum type,
    const void* pixels
) {
    State& s = state();

    const std::uint64_t bytes =
        static_cast<std::uint64_t>(std::max(w, 0)) * static_cast<std::uint64_t>(std::max(h, 0)) * 4;

    // Level 0 sets the texture's size; the levels below it are counted by glGenerateMipmap.
    if (target == GL_TEXTURE_2D && level == 0 && s.bound[s.unit] != 0) {
        Texture& t = s.textures[s.bound[s.unit]];

        s.texture_bytes -= bytes_of(t);
        t.base = bytes;
        s.texture_bytes += bytes_of(t);
    }

    // A null `pixels` only reserves the storage; nothing is uploaded.
    if (pixels != nullptr) {
        stats::count(stats::Counter::TextureUploads);
        stats::count(stats::Counter::TextureUploadBytes, bytes);
    }

    s.real.glTexImage2D(target, level, internal_format, w, h, border, format, type, pixels);
}

// Adds the mipmaps' third to the bound texture's size, once.
void OPENRAC_GLAPI counted_glGenerateMipmap(GLenum target) {
    State& s = state();

    // Only 2D textures are counted.
    if (target == GL_TEXTURE_2D) {
        auto found = s.textures.find(s.bound[s.unit]);

        // A texture that already has mipmaps keeps its size.
        if (found != s.textures.end() && !found->second.mipmaps) {
            s.texture_bytes -= bytes_of(found->second);
            found->second.mipmaps = true;
            s.texture_bytes += bytes_of(found->second);
        }
    }

    s.real.glGenerateMipmap(target);
}

// Drops the deleted textures from the count and from every unit's binding.
void OPENRAC_GLAPI counted_glDeleteTextures(GLsizei n, const GLuint* textures) {
    State& s = state();

    // Each deleted texture leaves the count and every unit it was bound on.
    for (GLsizei i = 0; i < n; ++i) {
        auto found = s.textures.find(textures[i]);

        // Only a texture given an image was counted.
        if (found != s.textures.end()) {
            s.texture_bytes -= bytes_of(found->second);
            s.textures.erase(found);
        }

        // GL unbinds a deleted texture from every unit (documented), so the tracking does too.
        for (GLuint& bound : s.bound) {
            // Only a unit that held this texture is cleared.
            if (bound == textures[i]) {
                bound = 0;
            }
        }
    }

    s.real.glDeleteTextures(n, textures);
}

// Counts the bytes uploaded with the data.
void OPENRAC_GLAPI
counted_glBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    // A null `data` only reserves the storage; nothing is uploaded.
    if (data != nullptr && size > 0) {
        stats::count(stats::Counter::BufferUploadBytes, static_cast<std::uint64_t>(size));
    }

    state().real.glBufferData(target, size, data, usage);
}

// Counts the bytes uploaded.
void OPENRAC_GLAPI
counted_glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    // An empty update uploads nothing.
    if (size > 0) {
        stats::count(stats::Counter::BufferUploadBytes, static_cast<std::uint64_t>(size));
    }

    state().real.glBufferSubData(target, offset, size, data);
}

// Counts a program bind when the program changes, overall and on the program.
void OPENRAC_GLAPI counted_glUseProgram(GLuint program) {
    State& s = state();

    // Binding the program already in use is not a change, so it is not counted.
    if (program != s.program) {
        s.program = program;
        stats::count(stats::Counter::ProgramBinds);
        auto found = s.programs.find(program);

        // Program 0 and a program made before install() have no record.
        if (found != s.programs.end()) {
            found->second.shown.binds++;
            found->second.shown.binds_total++;
        }
    }

    s.real.glUseProgram(program);
}

// Counts a framebuffer bind.
void OPENRAC_GLAPI counted_glBindFramebuffer(GLenum target, GLuint framebuffer) {
    stats::count(stats::Counter::FramebufferBinds);
    state().real.glBindFramebuffer(target, framebuffer);
}

// Starts a record of the new shader's stage.
GLuint OPENRAC_GLAPI counted_glCreateShader(GLenum type) {
    State& s = state();
    const GLuint shader = s.real.glCreateShader(type);

    // 0 is GL's answer when the shader could not be made; there is nothing to record.
    if (shader != 0) {
        s.shaders[shader].type = type;
    }

    return shader;
}

// Keeps the shader's source, joined from its strings, so a program can be named and reloaded.
void OPENRAC_GLAPI counted_glShaderSource(
    GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths
) {
    State& s = state();
    auto found = s.shaders.find(shader);

    // A shader made before install() has no record to fill.
    if (found != s.shaders.end()) {
        found->second.source.clear();

        // Join the strings in order.
        for (GLsizei i = 0; i < count; ++i) {
            // With a length, take that many characters; without one, read to the null.
            if (lengths != nullptr && lengths[i] >= 0) {
                found->second.source.append(strings[i], static_cast<std::size_t>(lengths[i]));
            } else {
                found->second.source.append(strings[i]);
            }
        }
    }

    s.real.glShaderSource(shader, count, strings, lengths);
}

// Returns a shader's info log.
std::string shader_log(GLuint shader) {
    GLint size = 0;

    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &size);
    std::string log(static_cast<std::size_t>(size > 0 ? size : 1), '\0');

    glGetShaderInfoLog(shader, size, nullptr, log.data());

    return log;
}

// Returns a program's info log, without its trailing nulls and newlines.
std::string program_log(GLuint program) {
    GLint size = 0;

    glGetProgramiv(program, GL_INFO_LOG_LENGTH, &size);
    std::string log(static_cast<std::size_t>(size > 0 ? size : 1), '\0');

    glGetProgramInfoLog(program, size, nullptr, log.data());

    // The log's size counts its null, and drivers often end it with a newline.
    while (!log.empty() && (log.back() == '\0' || log.back() == '\n')) {
        log.pop_back();
    }

    return log;
}

// Compiles the shader and keeps a failure line, naming its file, when it does not compile.
void OPENRAC_GLAPI counted_glCompileShader(GLuint shader) {
    State& s = state();

    s.real.glCompileShader(shader);
    GLint ok = 0;

    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);

    // A compiled shader leaves nothing to report.
    if (ok == 0) {
        auto found = s.shaders.find(shader);

        const stats::ShaderFile* file =
            found != s.shaders.end() ? file_of(found->second.source) : nullptr;
        const char* kind = found != s.shaders.end() && found->second.type == GL_VERTEX_SHADER
                               ? "vertex"
                               : "fragment";
        add_failure(
            std::string(file != nullptr ? file->path : "a") + " (" + kind
            + " shader) did not compile: " + shader_log(shader)
        );
    }
}

// Drops the shader's record.
void OPENRAC_GLAPI counted_glDeleteShader(GLuint shader) {
    State& s = state();

    s.shaders.erase(shader);
    s.real.glDeleteShader(shader);
}

// Names a program after the built-in files of its two stages, or by its id when neither is one.
void name_program(ProgramRecord& p) {
    const stats::ShaderFile* vertex = file_of(p.vertex_source);
    const stats::ShaderFile* fragment = file_of(p.fragment_source);

    p.shown.vertex_file = vertex != nullptr ? vertex->path : "";
    p.shown.fragment_file = fragment != nullptr ? fragment->path : "";

    // A stage that is not a built-in file shows as "?".
    if (vertex != nullptr || fragment != nullptr) {
        p.shown.name = (vertex != nullptr ? base_name(vertex->path) : std::string("?")) + " + "
                       + (fragment != nullptr ? base_name(fragment->path) : std::string("?"));
    } else {
        p.shown.name = "program " + std::to_string(p.shown.id);
    }
}

// Copies the shader's source into its program's record, by stage.
void OPENRAC_GLAPI counted_glAttachShader(GLuint program, GLuint shader) {
    State& s = state();
    auto found = s.shaders.find(shader);

    // A shader made before install() has no source to copy.
    if (found != s.shaders.end()) {
        ProgramRecord& p = s.programs[program];

        p.shown.id = program;
        (found->second.type == GL_VERTEX_SHADER ? p.vertex_source : p.fragment_source) =
            found->second.source;
    }

    s.real.glAttachShader(program, shader);
}

// Links the program, names it and keeps its log, and a failure line when it does not link.
void OPENRAC_GLAPI counted_glLinkProgram(GLuint program) {
    State& s = state();

    s.real.glLinkProgram(program);
    ProgramRecord& p = s.programs[program];

    p.shown.id = program;
    name_program(p);
    GLint ok = 0;

    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    p.shown.linked = ok != 0;
    p.shown.log = program_log(program);

    // A linked program leaves nothing to report.
    if (ok == 0) {
        add_failure(p.shown.name + " did not link: " + p.shown.log);
    }
}

// Drops the program's record, and the program in use when it is that one.
void OPENRAC_GLAPI counted_glDeleteProgram(GLuint program) {
    State& s = state();

    s.programs.erase(program);

    // GL may hand the deleted id out again, so the next bind of it counts as a change.
    if (s.program == program) {
        s.program = 0;
    }

    s.real.glDeleteProgram(program);
}

// ---- GPU timers (stats::GpuHooks) ----

// Starts timing `section` of frame `serial` on the GPU. False when it cannot: no timer queries,
// or a query already running (GL runs one GL_TIME_ELAPSED query at a time (documented)).
bool timer_begin(std::uint64_t serial, int section) {
    State& s = state();

    // Without timer queries, or with one already running, the section goes untimed.
    if (!s.info.timer_queries || s.query_running) {
        return false;
    }

    GLuint query = 0;

    // Reuse a query whose result has been read; make one when none is free.
    if (!s.free_queries.empty()) {
        query = s.free_queries.back();
        s.free_queries.pop_back();
    } else {
        glGenQueries(1, &query);
    }

    // GL gave no query; the section goes untimed.
    if (query == 0) {
        return false;
    }

    glBeginQuery(GL_TIME_ELAPSED, query);
    s.query_running = true;
    s.pending.push_back({query, serial, section});

    return true;
}

// Ends the query timer_begin started, if one is running.
void timer_end() {
    State& s = state();

    // A section timer_begin declined has no query to end.
    if (s.query_running) {
        glEndQuery(GL_TIME_ELAPSED);
        s.query_running = false;
    }
}

// Hands stats the results that are back, oldest first, and frees their queries.
void timer_poll() {
    State& s = state();
    // In the order they were asked: a result is not back before an earlier one's.
    std::size_t done = 0;

    // Stop at the first query whose result is not back.
    for (; done < s.pending.size(); ++done) {
        const Pending& p = s.pending[done];

        // The newest query is still being timed while one runs; it has no result yet.
        if (s.query_running && done + 1 == s.pending.size()) {
            break;
        }

        GLuint available = 0;

        glGetQueryObjectuiv(p.query, GL_QUERY_RESULT_AVAILABLE, &available);

        // Not back yet, and nothing after it is either.
        if (available == 0) {
            break;
        }

        GLuint64 ns = 0;

        // The result is in nanoseconds; stats takes milliseconds.
        glGetQueryObjectui64v(p.query, GL_QUERY_RESULT, &ns);
        stats::gpu_result(p.serial, p.section, static_cast<double>(ns) * 1.0e-6);
        s.free_queries.push_back(p.query);
    }

    s.pending.erase(s.pending.begin(), s.pending.begin() + static_cast<std::ptrdiff_t>(done));
}

// True when `text` contains `word`, ignoring ASCII case.
bool contains_no_case(const std::string& text, const char* word) {
    const auto lower = [](std::string t) {
        std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return t;
    };

    return lower(text).find(lower(word)) != std::string::npos;
}

// Returns glGetString(name), or "" when the context gives none.
std::string gl_string(GLenum name) {
    const GLubyte* text = glGetString(name);

    return text != nullptr ? reinterpret_cast<const char*>(text) : "";
}

// ---- Reloading a program ----

// Reads the file at `path` into `out`. False when it cannot be opened.
bool read_text(const std::string& path, std::string& out) {
    const std::ifstream in(path, std::ios::binary);

    // A missing or unreadable file leaves `out` untouched.
    if (!in) {
        return false;
    }

    std::ostringstream text;

    text << in.rdbuf();
    out = text.str();

    return true;
}

// Compiles with the context's own functions: a trial is not one of the game's shaders.
GLuint compile_plain(GLenum type, const std::string& source, std::string& log) {
    const State& s = state();
    const GLuint shader = s.real.glCreateShader(type);
    const GLchar* text = source.data();
    const GLint length = static_cast<GLint>(source.size());

    s.real.glShaderSource(shader, 1, &text, &length);
    s.real.glCompileShader(shader);
    GLint ok = 0;

    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);

    // A failed trial is deleted at once; only its log is kept.
    if (ok == 0) {
        log = shader_log(shader);
        s.real.glDeleteShader(shader);
        return 0;
    }

    return shader;
}

// One uniform element's value, read from a program before a reload and written into it after.
struct UniformValue {
    std::string name;    // One element: "colour", "bones[3]".
    GLenum type = 0;     // Its GL type, such as GL_FLOAT_VEC4.
    GLfloat f[16] = {};  // A float type's value; a mat4's 16 floats at most.
    GLint i[4] = {};     // An int type's value; an ivec4's 4 ints at most.
};

// True when uniforms of `type` are read and written as floats.
bool is_float_type(GLenum type) {
    return type == GL_FLOAT || type == GL_FLOAT_VEC2 || type == GL_FLOAT_VEC3
           || type == GL_FLOAT_VEC4 || type == GL_FLOAT_MAT3 || type == GL_FLOAT_MAT4;
}

// Returns the value of every element of every active uniform outside a uniform block.
std::vector<UniformValue> read_uniforms(GLuint program) {
    std::vector<UniformValue> values;
    GLint count = 0;

    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);

    // Each active uniform; an array is read element by element.
    for (GLint index = 0; index < count; ++index) {
        // A name longer than 255 characters is cut; no uniform of the port's is that long.
        GLchar name[256] = {};
        GLsizei length = 0;
        GLint size = 0;
        GLenum type = 0;

        glGetActiveUniform(
            program, static_cast<GLuint>(index), sizeof(name), &length, &size, &type, name
        );
        std::string base(name, static_cast<std::size_t>(std::max(length, 0)));

        // GL names an array by its first element ("bones[0]"); the elements are named below.
        if (base.size() > 3 && base.ends_with("[0]")) {
            base.resize(base.size() - 3);
        }

        // `size` is the array's length, 1 for a plain uniform.
        for (GLint element = 0; element < size; ++element) {
            UniformValue v;

            v.name = size > 1 ? base + "[" + std::to_string(element) + "]" : base;
            v.type = type;
            const GLint location = glGetUniformLocation(program, v.name.c_str());

            // A uniform in a block has no location; the block's buffer keeps its value.
            if (location < 0) {
                continue;
            }

            // Floats and ints are read with different calls.
            if (is_float_type(type)) {
                glGetUniformfv(program, location, v.f);
            } else {
                glGetUniformiv(program, location, v.i);
            }

            values.push_back(std::move(v));
        }
    }

    return values;
}

// Writes `values` back into `program`, which must be the program in use, by name.
void write_uniforms(GLuint program, const std::vector<UniformValue>& values) {
    // Each value goes to the uniform of the same name in the new code.
    for (const UniformValue& v : values) {
        const GLint location = glGetUniformLocation(program, v.name.c_str());

        // The new code may have dropped a uniform; its old value has nowhere to go.
        if (location < 0) {
            continue;
        }

        // Each GL type has its own glUniform call.
        switch (v.type) {
            case GL_FLOAT:
                glUniform1fv(location, 1, v.f);
                break;
            case GL_FLOAT_VEC2:
                glUniform2fv(location, 1, v.f);
                break;
            case GL_FLOAT_VEC3:
                glUniform3fv(location, 1, v.f);
                break;
            case GL_FLOAT_VEC4:
                glUniform4fv(location, 1, v.f);
                break;
            case GL_FLOAT_MAT3:
                glUniformMatrix3fv(location, 1, GL_FALSE, v.f);
                break;
            case GL_FLOAT_MAT4:
                glUniformMatrix4fv(location, 1, GL_FALSE, v.f);
                break;
            case GL_INT_VEC2:
                glUniform2iv(location, 1, v.i);
                break;
            case GL_INT_VEC3:
                glUniform3iv(location, 1, v.i);
                break;
            case GL_INT_VEC4:
                glUniform4iv(location, 1, v.i);
                break;
            // int, bool and the samplers are all set as one int.
            default:
                glUniform1iv(location, 1, v.i);
                break;
        }
    }
}

// NOLINTBEGIN(bugprone-macro-parentheses): `name` is pasted into a type name and an identifier, which parentheses would break
// Loads this file's extra GL functions. OpenGL ES has GPU timer queries through
// GL_EXT_disjoint_timer_query only (Adreno, Mali), whose 64-bit result is read with the EXT form:
// without it the overlay's GPU times stay "not measured" on a phone, where the GPU is what most
// often holds the frame up.
void load_extra_functions(gl::GetProcAddress get) {
#define OPENRAC_GL_STATS_LOAD(ret, name, params) name = reinterpret_cast<PFN_##name>(get(#name));
    OPENRAC_GL_STATS_FUNCTIONS(OPENRAC_GL_STATS_LOAD)
#undef OPENRAC_GL_STATS_LOAD

    // ES reads the 64-bit result with the EXT form, or not at all.
    if (gl::is_es() && gl::has_extension("GL_EXT_disjoint_timer_query")) {
        glGetQueryObjectui64v =
            reinterpret_cast<PFN_glGetQueryObjectui64v>(get("glGetQueryObjectui64vEXT"));
    } else if (gl::is_es()) {
        glGetQueryObjectui64v = nullptr;
    }
}

// Puts a counter in front of each counted function of gl.h, keeping the context's own in s.real.
void wrap_counted_functions(State& s) {
#define OPENRAC_GL_STATS_WRAP(name)                                                                \
    s.real.name = gl::name;                                                                        \
    gl::name = counted_##name;
    OPENRAC_GL_STATS_WRAP(glDrawArrays)
    OPENRAC_GL_STATS_WRAP(glDrawElements)
    OPENRAC_GL_STATS_WRAP(glDrawElementsInstanced)
    OPENRAC_GL_STATS_WRAP(glActiveTexture)
    OPENRAC_GL_STATS_WRAP(glBindTexture)
    OPENRAC_GL_STATS_WRAP(glTexImage2D)
    OPENRAC_GL_STATS_WRAP(glGenerateMipmap)
    OPENRAC_GL_STATS_WRAP(glDeleteTextures)
    OPENRAC_GL_STATS_WRAP(glBufferData)
    OPENRAC_GL_STATS_WRAP(glBufferSubData)
    OPENRAC_GL_STATS_WRAP(glUseProgram)
    OPENRAC_GL_STATS_WRAP(glBindFramebuffer)
    OPENRAC_GL_STATS_WRAP(glCreateShader)
    OPENRAC_GL_STATS_WRAP(glShaderSource)
    OPENRAC_GL_STATS_WRAP(glCompileShader)
    OPENRAC_GL_STATS_WRAP(glDeleteShader)
    OPENRAC_GL_STATS_WRAP(glAttachShader)
    OPENRAC_GL_STATS_WRAP(glLinkProgram)
    OPENRAC_GL_STATS_WRAP(glDeleteProgram)
#undef OPENRAC_GL_STATS_WRAP
}

// NOLINTEND(bugprone-macro-parentheses)

// Reads what the context says of itself into `info`.
void read_info(Info& info) {
    info.vendor = gl_string(GL_VENDOR);
    info.renderer = gl_string(GL_RENDERER);
    info.version = gl_string(GL_VERSION);
    info.glsl = gl_string(GL_SHADING_LANGUAGE_VERSION);
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &info.max_texture_size);

    // The names software rasterisers give themselves in GL_RENDERER.
    for (const char* word :
         {"llvmpipe", "softpipe", "swiftshader", "software", "swrast", "basic render"}) {
        info.software = info.software || contains_no_case(info.renderer, word);
    }

    info.timer_queries = glGenQueries != nullptr && glBeginQuery != nullptr && glEndQuery != nullptr
                         && glGetQueryObjectuiv != nullptr && glGetQueryObjectui64v != nullptr;
}

// A program's reload in progress: its record, and the message the caller gets.
struct Reload {
    ProgramRecord& p;      // The program's record.
    std::string& message;  // What the caller is told.

    // Sets `message` and the program's reload status to `why`; returns false.
    [[nodiscard]] bool fail(const std::string& why) const {
        message = p.shown.name + ": " + why;
        p.shown.reload_status = why;

        return false;
    }
};

// Whether the context has every extra function a reload reads or restores uniforms with.
bool has_reload_functions() {
    return glGetAttachedShaders != nullptr && glDetachShader != nullptr
           && glGetActiveUniform != nullptr && glGetUniformfv != nullptr
           && glGetUniformiv != nullptr && glUniform1fv != nullptr && glUniformMatrix3fv != nullptr
           && glUniform4iv != nullptr;
}

// Reads the program's two files under `root` into `vertex` and `fragment`; false, through
// `reload.fail`, when either cannot be read.
bool read_sources(
    const Reload& reload, const std::string& root, std::string& vertex, std::string& fragment
) {
    const std::string vertex_path = root + "/" + reload.p.shown.vertex_file;
    const std::string fragment_path = root + "/" + reload.p.shown.fragment_file;

    // Either file missing under `root` leaves the program as it was.
    if (!read_text(vertex_path, vertex)) {
        return reload.fail("cannot read " + vertex_path);
    }

    // The same for the fragment stage.
    if (!read_text(fragment_path, fragment)) {
        return reload.fail("cannot read " + fragment_path);
    }

    return true;
}

// Compiles the two stages into `vs` and `fs`, then links them in a trial program, so that the
// program in use is only linked again with code that links. False, through `reload.fail`, with
// nothing left made, when either step fails.
bool compile_and_try(
    const Reload& reload,
    const std::string& vertex,
    const std::string& fragment,
    GLuint& vs,
    GLuint& fs
) {
    const State& s = state();
    std::string log;

    vs = compile_plain(GL_VERTEX_SHADER, vertex, log);

    // A stage that does not compile leaves the program as it was, with the compiler's log.
    if (vs == 0) {
        return reload.fail(reload.p.shown.vertex_file + ": " + log);
    }

    fs = compile_plain(GL_FRAGMENT_SHADER, fragment, log);

    // The same for the fragment stage; the vertex shader made above is deleted.
    if (fs == 0) {
        s.real.glDeleteShader(vs);
        return reload.fail(reload.p.shown.fragment_file + ": " + log);
    }

    const GLuint trial = glCreateProgram();

    s.real.glAttachShader(trial, vs);
    s.real.glAttachShader(trial, fs);
    s.real.glLinkProgram(trial);
    GLint ok = 0;

    glGetProgramiv(trial, GL_LINK_STATUS, &ok);

    // Code that does not link is dropped, and the program keeps its old code.
    if (ok == 0) {
        log = program_log(trial);
        s.real.glDeleteProgram(trial);
        s.real.glDeleteShader(vs);
        s.real.glDeleteShader(fs);
        return reload.fail("link: " + log);
    }

    s.real.glDeleteProgram(trial);

    return true;
}

// Links `program` again from `vs` and `fs` (which it deletes): its uniforms' values kept, its old
// shaders taken off, the new ones linked in, the values put back. Attribute locations set by the
// code stay with the program. False, through `reload.fail`, when the link fails.
bool relink(const Reload& reload, GLuint program, GLuint vs, GLuint fs) {
    const State& s = state();
    ProgramRecord& p = reload.p;
    const std::vector<UniformValue> values = read_uniforms(program);
    // A program has two stages here; 8 leaves room for more.
    std::array<GLuint, 8> old{};
    GLsizei old_count = 0;

    glGetAttachedShaders(program, static_cast<GLsizei>(old.size()), &old_count, old.data());

    // Take every old shader off before the new ones go on.
    for (GLsizei i = 0; i < old_count; ++i) {
        glDetachShader(program, old.at(static_cast<std::size_t>(i)));
    }

    s.real.glAttachShader(program, vs);
    s.real.glAttachShader(program, fs);
    s.real.glLinkProgram(program);
    s.real.glDeleteShader(vs);
    s.real.glDeleteShader(fs);
    GLint ok = 0;

    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    p.shown.linked = ok != 0;
    p.shown.log = program_log(program);

    // A link that fails here leaves the program unlinked, with the log saying why.
    if (ok == 0) {
        return reload.fail("link: " + p.shown.log);
    }

    // glUniform writes to the program in use, so bind it for the write, then put the old one back.
    s.real.glUseProgram(program);
    write_uniforms(program, values);
    s.real.glUseProgram(s.program);

    return true;
}

}  // namespace

void install(gl::GetProcAddress get) {
    State& s = state();

    // Once per context, and only after gl::load() has filled the table it wraps.
    if (s.installed || !gl::loaded()) {
        return;
    }

    s.installed = true;
    load_extra_functions(get);
    read_info(s.info);
    wrap_counted_functions(s);

    // Without timer queries stats keeps its GPU times "not measured".
    if (s.info.timer_queries) {
        stats::set_gpu_hooks({timer_begin, timer_end, timer_poll});
    }

    log::info(
        "OpenGL: {} / {} / {}{}",
        s.info.vendor,
        s.info.renderer,
        s.info.version,
        s.info.software ? " (a software rasteriser)" : ""
    );
}

bool installed() {
    return state().installed;
}

const Info& info() {
    return state().info;
}

Textures textures() {
    const State& s = state();

    return {s.textures.size(), s.texture_bytes};
}

std::vector<Program> programs() {
    std::vector<Program> list;

    // The map is ordered by id, which is nearly always the order they were made in.
    for (const auto& [id, p] : state().programs) {
        list.push_back(p.shown);
    }

    return list;
}

void reset_binds() {
    // Only the count since the last reset goes back to 0; binds_total keeps counting.
    for (auto& [id, p] : state().programs) {
        p.shown.binds = 0;
    }
}

const std::vector<std::string>& failures() {
    return state().failures;
}

bool reload(unsigned program, const std::string& root, std::string& message) {
    // A single native relink would invalidate stable locations and bypass the feature constants.
    if (shader_variants::owns(program)) {
        message = "feature shaders require a rebuild; individual program hot reload is unavailable";
        return false;
    }

    State& s = state();
    auto found = s.programs.find(program);

    // A program made before install(), or already deleted, has no record to reload from.
    if (found == s.programs.end()) {
        message = "no such program";
        return false;
    }

    ProgramRecord& p = found->second;
    const Reload reloading{p, message};

    // A context that lacks any of the extra functions cannot read or restore the uniforms.
    if (!has_reload_functions()) {
        return reloading.fail("this OpenGL context lacks what a reload needs");
    }

    // Only a program built from two built-in files has files to read again.
    if (p.shown.vertex_file.empty() || p.shown.fragment_file.empty()) {
        return reloading.fail("its sources are not two built-in files (put together at run time)");
    }

    std::string vertex;
    std::string fragment;
    GLuint vs = 0;
    GLuint fs = 0;

    // Sources that cannot be read, compiled, linked or put in leave the reason in `message`.
    if (!read_sources(reloading, root, vertex, fragment)
        || !compile_and_try(reloading, vertex, fragment, vs, fs)
        || !relink(reloading, program, vs, fs)) {
        return false;
    }

    p.vertex_source = std::move(vertex);
    p.fragment_source = std::move(fragment);
    p.shown.reloads++;
    p.shown.reload_status = "reloaded (" + std::to_string(p.shown.reloads) + ")";
    message = p.shown.name + ": reloaded";
    log::info("shader program {} ({}) reloaded from {}", program, p.shown.name, root);

    return true;
}

int reload_all(const std::string& root, std::string& message) {
    std::vector<unsigned> ids;

    // The ids are taken first, as reload() changes the records.
    for (const auto& [id, p] : state().programs) {
        // Only a program built from two built-in files can be reloaded.
        if (!p.shown.vertex_file.empty() && !p.shown.fragment_file.empty()) {
            ids.push_back(id);
        }
    }

    int done = 0;

    message.clear();

    // Each failure adds a line to `message`; the others still reload.
    for (const unsigned id : ids) {
        std::string one;

        // A reloaded program counts; a failed one says why.
        if (reload(id, root, one)) {
            ++done;
        } else {
            message += (message.empty() ? "" : "\n") + one;
        }
    }

    return done;
}

}  // namespace openrac::renderer::gl_stats
