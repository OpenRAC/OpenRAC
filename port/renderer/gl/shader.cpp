// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The GLSL program's code (shader.h): the desktop source rewritten as GLSL ES 3.20 on an ES
// context, the stages started compiling before the link (GL can compile them in parallel), the
// compiler's diagnostics logged on failure, and the program cache asked first.

#include "renderer/gl/shader.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <span>
#include <utility>
#include <vector>

#include "common/log.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/gl_warmup.h"
#include "renderer/gl/program_cache.h"
#include "renderer/gl/shader_modes.h"
#include "renderer/gl/shader_precision.h"
#include "renderer/gl/shader_sources.h"
#include "renderer/gl/shader_variants.h"
#include "renderer/textures/texture_filter.h"
#include "renderer_shaders.h"

namespace openrac::renderer {

using namespace openrac::gl;

namespace {

// The texture units a program's tex_T<n> samplers are bound to, tex_T0 to tex_T7.
constexpr int kSamplerUnits = 8;

}  // namespace

std::string es_source(std::string_view source, bool noperspective, bool clip_distance) {
    // The version line, and the first line after it that is not a comment, are where the ES
    // preamble goes; a source without "#version 410 core" first is given as it is.
    constexpr std::string_view kDesktop = "#version 410 core";

    // Only a desktop 4.1 source has a known translation to ES.
    if (source.substr(0, kDesktop.size()) != kDesktop) {
        return std::string(source);
    }

    std::string body(source.substr(kDesktop.size()));

    const auto replace_all = [&body](std::string_view from, std::string_view to) {
        // Every occurrence is replaced, searching on past each replacement.
        for (std::size_t at = body.find(from); at != std::string::npos;
             at = body.find(from, at + to.size())) {
            body.replace(at, from.size(), to);
        }
    };
    std::string out = "#version 320 es\n";

    // With the extension the qualifier stays; without it the qualifier is dropped.
    if (noperspective) {
        out += "#extension GL_NV_shader_noperspective_interpolation : require\n";
    } else {
        // Interpolated with perspective instead: Gouraud colours and fog differ a little across a
        // large triangle seen at an angle, and nothing else.
        replace_all("noperspective ", "");
    }

    // Only a source that writes clip distances needs either form.
    if (body.find("gl_ClipDistance") != std::string::npos) {
        // With the extension the distances are real; without it they go to a dummy array.
        if (clip_distance) {
            out += "#extension GL_EXT_clip_cull_distance : require\n";
        } else {
            // No user clip planes: the distances are written to a variable nobody reads, and the
            // renderer leaves the planes off (gl::has_extension).
            replace_all("gl_ClipDistance", "openrac_clip_distance");
            out += "float openrac_clip_distance[8];\n";
        }
    }

    // ES has no default precision for floats in a fragment shader or for the sampler types beyond
    // sampler2D and samplerCube; the desktop's is high everywhere.
    out += "precision highp float;\nprecision highp int;\nprecision highp sampler2D;\n"
           "precision highp sampler2DArray;\nprecision highp usampler2D;\nprecision highp "
           "isampler2D;\n"
           "precision highp samplerBuffer;\nprecision highp usamplerBuffer;\nprecision highp "
           "isamplerBuffer;\n";
    // Keep the source's own line numbers in compiler logs.
    out += "#line 1\n";
    out += body;

    return out;
}

namespace {

// Returns the source handed to the driver for a stage written for the desktop's GL: in ES's words
// on an ES context, with the enhanced rendering's switch, and the precision aliases.
std::string stage_source(std::string_view desktop_source) {
    std::string translated;
    std::string_view source = desktop_source;

    // An ES context takes the source in ES's words first.
    if (is_es()) {
        translated = es_source(
            desktop_source,
            has_extension("GL_NV_shader_noperspective_interpolation"),
            has_extension("GL_EXT_clip_cull_distance")
        );
        source = translated;
    }

    // Give shader stages the same single opt-in as the C++ resource gates.
    if (enhanced_rendering_available()) {
        translated = shader_enhanced_source(source, true);
        source = translated;
    }

    // Desktop GL and ES retain the same arithmetic sources with ordinary FP32 aliases.
    if (!is_vulkan()) {
        return renderer::shader_precision_source(source, false);
    }

    return std::string(source);
}

// A shader object made for one stage, and which stage it is.
struct ShaderStage {
    GLuint object;  // The shader object.
    GLenum type;    // GL_VERTEX_SHADER, GL_FRAGMENT_SHADER or GL_COMPUTE_SHADER.
};

// Makes a shader object of `type` from `source`, and starts its compile on GL. GL can compile
// stages in parallel before linking. Vulkan parses them during program linking.
ShaderStage create_stage(GLenum type, const std::string& source) {
    const GLuint shader = glCreateShader(type);
    const GLchar* text = source.data();
    const auto length = static_cast<GLint>(source.size());

    glShaderSource(shader, 1, &text, &length);

    // On Vulkan the source goes on as it is; GL and ES get the FP32 aliases here.
    if (!is_vulkan()) {
        glCompileShader(shader);
    }

    return {shader, type};
}

// The name a compile error gives the stage of `type`.
const char* stage_label(GLenum type) {
    // Vertex and fragment by name; anything else is the compute stage.
    if (type == GL_VERTEX_SHADER) {
        return "vertex shader";
    }

    return type == GL_FRAGMENT_SHADER ? "fragment shader" : "compute shader";
}

// Waits for the stage and reports its compiler diagnostics on failure.
bool check_stage(ShaderStage stage, std::string_view name, std::string& error) {
    GLint ok = 0;

    glGetShaderiv(stage.object, GL_COMPILE_STATUS, &ok);

    // A stage that compiled has nothing to report.
    if (ok != 0) {
        return true;
    }

    GLint size = 0;

    glGetShaderiv(stage.object, GL_INFO_LOG_LENGTH, &size);
    std::string log(static_cast<std::size_t>(std::max(size, 1)), '\0');

    glGetShaderInfoLog(stage.object, size, nullptr, log.data());
    error = std::format("{}: {}: {}", name, stage_label(stage.type), log);

    return false;
}

// Deletes the stages' shader objects when it goes out of scope, on every way out of
// build_stages, once linking has used them.
class StageRelease {
public:
    explicit StageRelease(std::span<const ShaderStage> stages) : m_stages(stages) {}

    StageRelease(const StageRelease&) = delete;
    StageRelease& operator=(const StageRelease&) = delete;
    StageRelease(StageRelease&&) = delete;
    StageRelease& operator=(StageRelease&&) = delete;

    // Deletes each stage's shader object.
    ~StageRelease() {
        // Every stage, whether it compiled or not.
        for (const auto& stage : m_stages) {
            glDeleteShader(stage.object);
        }
    }

private:
    std::span<const ShaderStage> m_stages;  // The stages to delete.
};

// Logs the diagnosis a substituted Vulkan program keeps after linking successfully (a missing
// variant).
void log_vulkan_diagnostic(GLuint program, std::string_view name) {
    GLint size = 0;

    glGetProgramiv(program, GL_INFO_LOG_LENGTH, &size);

    // A log of one byte holds only its terminator, so there is nothing to print.
    if (size > 1) {
        std::string diagnostic(static_cast<std::size_t>(size), '\0');
        GLsizei length = 0;

        glGetProgramInfoLog(program, size, &length, diagnostic.data());
        diagnostic.resize(static_cast<std::size_t>(std::max(length, 0)));
        log::error("{}: {}", name, diagnostic);
    }
}

// Frees a program whose link failed and puts the driver's log, labelled `step`, in `error`. On
// Vulkan, where a link failure stands for a source that did not parse, compiles each stage now to
// put the first failing stage's own diagnostics there instead.
void report_link_failure(
    GLuint program,
    std::string_view name,
    std::string_view step,
    std::span<const ShaderStage> stages,
    std::string& error
) {
    GLint size = 0;

    glGetProgramiv(program, GL_INFO_LOG_LENGTH, &size);
    std::string log(static_cast<std::size_t>(std::max(size, 1)), '\0');

    glGetProgramInfoLog(program, size, nullptr, log.data());
    glDeleteProgram(program);
    error = std::format("{}: {}: {}", name, step, log);

    // GL already checked each stage before linking.
    if (!is_vulkan()) {
        return;
    }

    // Compile each stage now to find the one that fails.
    for (const auto& stage : stages) {
        glCompileShader(stage.object);

        // The first stage that fails has its own diagnostics in `error`.
        if (!check_stage(stage, name, error)) {
            break;
        }
    }
}

// Links `stages` into a program and returns it, or 0 with the error (labelled `step`) in `error`.
// Owns these stages until compilation and linking have finished.
GLuint build_stages(
    std::string_view name,
    std::string_view step,
    std::span<const ShaderStage> stages,
    std::string& error
) {
    const StageRelease release{stages};
    const bool vulkan = is_vulkan();

    // On GL each stage is checked first, so a compile error names its stage.
    if (!vulkan && !std::ranges::all_of(stages, [&](auto stage) {
            return check_stage(stage, name, error);
        })) {
        return 0;
    }

    const GLuint program = glCreateProgram();

    program_cache::prepare(program);

    // Every stage goes into the one program.
    for (const auto& stage : stages) {
        glAttachShader(program, stage.object);
    }

    glLinkProgram(program);

    GLint ok = 0;

    glGetProgramiv(program, GL_LINK_STATUS, &ok);

    // A substituted Vulkan program links successfully but retains its missing-variant diagnosis.
    if (vulkan && ok != 0) {
        log_vulkan_diagnostic(program, name);
    }

    // A failed link frees the program and puts the driver's log in `error`.
    if (ok == 0) {
        report_link_failure(program, name, step, stages, error);
        return 0;
    }

    return program;
}

// Compiles and links a graphics program from final stage sources, or returns 0 with an error.
GLuint compile_program(
    std::string_view name,
    const std::string& vertex,
    const std::string& fragment,
    std::string& error
) {
    const ShaderStage stages[] =
        {create_stage(GL_VERTEX_SHADER, vertex), create_stage(GL_FRAGMENT_SHADER, fragment)};
    return build_stages(name, "link", stages, error);
}

// Lists declared feature modes; Vulkan and MoltenVK select them in their pipeline backend.
std::vector<std::string> feature_modes(const std::string& vertex, const std::string& fragment) {
    std::vector<std::string> modes;

    // GL and ES read the modes from the sources' markers here.
    if (!is_vulkan()) {
        shader_modes::append_names(vertex, modes);
        shader_modes::append_names(fragment, modes);
        std::erase_if(modes, [&](const std::string& mode) {
            return shader_modes::declaration(vertex, mode).first == std::string::npos
                   && shader_modes::declaration(fragment, mode).first == std::string::npos;
        });
    }

    return modes;
}

// Loads an exact native binary or compiles its identical sources through the supplied linker.
template <typename Link>
GLuint cached_program(const program_cache::Key& key, Link link, std::string& error) {
    GLuint program = program_cache::load(key);

    // Rejected or missing binaries are rebuilt without changing feature values.
    if (program == 0) {
        program = link(error);

        // The linker's error is already in `error`.
        if (program == 0) {
            return 0;
        }

        program_cache::store(key, program);
    }

    gl_warmup::note_program(program, key);

    return program;
}

// Owns graphics templates so later feature combinations cannot outlive their source strings.
shader_variants::Compiler graphics_variants(
    std::string name, std::string vertex, std::string fragment, std::vector<std::string> modes
) {
    return [name = std::move(name),
            vertex = std::move(vertex),
            fragment = std::move(fragment),
            modes = std::move(modes)](const std::vector<int>& values, std::string& error) {
        const auto vs = shader_variants::specialise(vertex, modes, values);
        const auto fs = shader_variants::specialise(fragment, modes, values);
        return cached_program(
            program_cache::key(vs, fs),
            [&](std::string& why) { return compile_program(name, vs, fs, why); },
            error
        );
    };
}

// Gives native compute GLSL its ES version and precision aliases before feature replacement.
std::string compute_source(std::string_view source) {
    std::string es;

    // GLSL ES compute starts at version 310, independently of desktop graphics' 410 baseline.
    if (is_es()) {
        es = "#version 310 es\nprecision highp float;\nprecision highp int;\n"
             "precision highp sampler2D;\n";
        es += source.substr(source.find('\n') + 1);
        source = es;
    }

    return stage_source(source);
}

// Links one native compute executable from final, already specialised stage source.
GLuint compile_compute(std::string_view name, const std::string& source, std::string& error) {
    const auto stage = create_stage(GL_COMPUTE_SHADER, source);

    return build_stages(name, "compute link", std::span(&stage, 1), error);
}

// Owns compute templates and caches each exact set of feature constants independently.
shader_variants::Compiler compute_variants(
    std::string name, std::string source, std::vector<std::string> modes
) {
    return [name = std::move(name),
            source = std::move(source),
            modes = std::move(modes)](const std::vector<int>& values, std::string& error) {
        const auto fixed = shader_variants::specialise(source, modes, values);
        return cached_program(
            program_cache::key(fixed, "OpenRAC compute variant v1"),
            [&](std::string& why) { return compile_compute(name, fixed, why); },
            error
        );
    };
}

// Sets the renderer's sampler contract through logical locations, including inactive samplers.
void initialise_samplers(GLuint program) {
    glUseProgram(program);

    // Each sampler tex_T<n> reads texture unit n.
    for (int unit = 0; unit < kSamplerUnits; ++unit) {
        const std::string sampler = std::format("tex_T{}", unit);
        const GLint location = glGetUniformLocation(program, sampler.c_str());

        // A sampler the program does not declare has no location to set.
        if (location >= 0) {
            glUniform1i(location, unit);
        }
    }

    glUniform1i(
        glGetUniformLocation(program, "upscaled_texture_colours"), kUpscaledTextureColoursUnit
    );
}

}  // namespace

// The program belongs to a context that may be gone by now; release() frees it while the context
// is current.
Shader::~Shader() = default;

Shader::Shader(Shader&& other) noexcept
    : m_program(std::exchange(other.m_program, 0)),
      m_locations(std::move(other.m_locations)),
      m_lists(std::move(other.m_lists)) {
    other.m_lists.clear();
}

Shader& Shader::operator=(Shader&& other) noexcept {
    // Moving into itself leaves the shader as it is.
    if (this != &other) {
        m_program = std::exchange(other.m_program, 0);
        m_locations = std::move(other.m_locations);
        m_lists = std::move(other.m_lists);
        other.m_locations.clear();
        other.m_lists.clear();
    }

    return *this;
}

bool Shader::build(
    std::string_view name, std::string_view vertex, std::string_view fragment, std::string& error
) {
    const std::string assembled = shader_fragment_source(fragment, enhanced_rendering_available());

    fragment = assembled;
    // The same sources as a program built before (this run, or an earlier one): the driver's
    // binary of it, without a compile (renderer/gl/program_cache.h).
    const std::string vertex_source = stage_source(vertex);
    const std::string fragment_source = stage_source(fragment);
    const auto modes = feature_modes(vertex_source, fragment_source);
    const auto make = graphics_variants(std::string(name), vertex_source, fragment_source, modes);

    const GLuint program = make(std::vector<int>(modes.size(), 0), error);

    // Initial zero-valued modes are an exact variant, never a generic executable.
    if (program == 0) {
        return false;
    }

    release();
    m_program = program;
    m_locations.clear();
    m_lists.clear();

    // Only programs with feature modes need logical uniform locations and selection hooks.
    if (!modes.empty()) {
        shader_variants::register_program(
            program, vertex_source + '\n' + fragment_source, modes, make
        );
    }

    initialise_samplers(m_program);

    return true;
}

bool Shader::build_compute(std::string_view name, std::string_view source, std::string& error) {
    const auto final_source = compute_source(source);
    const auto modes = feature_modes(final_source, {});
    const auto make = compute_variants(std::string(name), final_source, modes);
    const GLuint program = make(std::vector<int>(modes.size(), 0), error);

    // A failed exact link cannot become the Shader's executable.
    if (program == 0) {
        return false;
    }

    release();
    m_program = program;

    // Compute programs with feature modes use the same stable locations as graphics programs.
    if (!modes.empty()) {
        shader_variants::register_program(program, final_source, modes, make);
    }

    return true;
}

void Shader::use() const {
    glUseProgram(m_program);
}

int Shader::uniform(const char* name) const {
    const auto found = m_locations.find(name);

    // A cached location counts only if the name at that address is still the same. One pass over
    // the two texts: the name's length is not counted first.
    if (found != m_locations.end() && std::strcmp(found->second.name.c_str(), name) == 0) {
        return found->second.location;
    }

    const int location = glGetUniformLocation(m_program, name);

    m_locations[name] = Location{name, location};

    return location;
}

std::span<const int> Shader::uniforms(std::span<const char* const> names) const {
    // A list asked for before has its locations.
    for (const LocationList& list : m_lists) {
        if (list.names == names.data()) {
            return list.locations;
        }
    }

    LocationList& list = m_lists.emplace_back(names.data());

    list.locations.reserve(names.size());

    // Each name is looked up as uniform() does.
    for (const char* name : names) {
        list.locations.push_back(uniform(name));
    }

    return list.locations;
}

void Shader::release() {
    // Only a built program has anything to delete. One with feature modes is deleted through the
    // hook, which parks each of its native programs; another is parked here for the next build.
    if (m_program != 0) {
        if (shader_variants::owns(m_program) || !program_cache::park(m_program)) {
            glDeleteProgram(m_program);
        }

        m_program = 0;
    }

    m_locations.clear();
    m_lists.clear();
}

}  // namespace openrac::renderer
