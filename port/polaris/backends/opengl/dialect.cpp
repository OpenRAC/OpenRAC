// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The desktop's OpenGL and OpenGL ES told apart (dialect.h).

#include "polaris/backends/opengl/dialect.h"

#include <cstdio>
#include <set>
#include <string>
#include <string_view>

#include "polaris/core/shader_precision.h"

namespace openrac::renderer::gpu::opengl {
namespace {

// The names of the extensions a context has.
using Extensions = std::set<std::string, std::less<>>;

// Returns the text the context gives for `name`, empty when it gives none.
std::string_view text_of(const Calls& calls, GLenum name) {
    const auto* const text = reinterpret_cast<const char*>(calls.GetString(name));

    return text != nullptr ? std::string_view(text) : std::string_view();
}

// Reads the names of the current context's extensions.
Extensions read_extensions(const Calls& calls) {
    Extensions names;
    GLint count = 0;

    calls.GetIntegerv(GL_NUM_EXTENSIONS, &count);

    // Each has a number.
    for (GLint i = 0; i < count; ++i) {
        // A broken driver gives fewer than it says.
        if (const auto* const name = calls.GetStringi(GL_EXTENSIONS, static_cast<GLuint>(i))) {
            names.emplace(reinterpret_cast<const char*>(name));
        }
    }

    return names;
}

// Returns whether `version`, a desktop context's GL_VERSION, is at least `major`.`minor`.
bool is_at_least(std::string_view version, int major, int minor) {
    int has_major = 0;
    int has_minor = 0;

    // A text that does not start with two numbers counts as too old.
    if (std::sscanf(std::string(version).c_str(), "%d.%d", &has_major, &has_minor) != 2) {
        return false;
    }

    return has_major > major || (has_major == major && has_minor >= minor);
}

// Loads `name` into `call` where the context `has` it. A loader may hand out a function that the
// context does not have, so the pointer alone says nothing.
template <typename Call>
void load_optional(Loader load, bool has, const char* name, Call& call) {
    call = has ? reinterpret_cast<Call>(load(name)) : nullptr;
}

// Replaces every `from` in `text` with `to`.
void replace_all(std::string& text, std::string_view from, std::string_view to) {
    // The search goes on past each replacement.
    for (std::size_t at = text.find(from); at != std::string::npos;
         at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
    }
}

// Returns what a stage starts with on OpenGL ES, and changes in `body` what `dialect` lacks.
std::string es_opening(std::string& body, const Dialect& dialect) {
    std::string opening = "#version 320 es\n";

    // Without it, Gouraud colours and fog differ a little across a large triangle seen at an
    // angle, and nothing else.
    if (dialect.linear_interpolation) {
        opening += "#extension GL_NV_shader_noperspective_interpolation : require\n";
    } else {
        replace_all(body, "noperspective ", "");
    }

    // Only some stages cut at planes of their own.
    if (body.find("gl_ClipDistance") != std::string::npos) {
        // Without it the distances go to an array that nobody reads.
        if (dialect.clip_distance) {
            opening += "#extension GL_EXT_clip_cull_distance : require\n";
        } else {
            replace_all(body, "gl_ClipDistance", "openrac_clip_distance");
            opening += "float openrac_clip_distance[8];\n";
        }
    }

    // OpenGL ES has no default precision for these. The desktop's is high everywhere.
    return opening
           + "precision highp float;\nprecision highp int;\nprecision highp sampler2D;\n"
             "precision highp samplerBuffer;\nprecision highp usamplerBuffer;\n"
             "#line 1\n";
}

}  // namespace

Dialect read_dialect(Loader load, Calls& calls) {
    const std::string_view version = text_of(calls, GL_VERSION);
    const Extensions extensions = read_extensions(calls);

    const auto has = [&](const char* name) {
        return extensions.contains(std::string_view(name));
    };
    // The specification fixes how the version of an ES context starts.
    const bool es = version.starts_with("OpenGL ES");

    const auto desktop = [&](int major, int minor) {
        return !es && is_at_least(version, major, minor);
    };

    load_optional(
        load,
        desktop(4, 5) || has("GL_ARB_clip_control") || has("GL_EXT_clip_control"),
        es ? "glClipControlEXT" : "glClipControl",
        calls.ClipControl
    );
    load_optional(
        load,
        !es || has("GL_NV_polygon_mode"),
        es ? "glPolygonModeNV" : "glPolygonMode",
        calls.PolygonMode
    );
    load_optional(
        load,
        es || desktop(4, 3) || has("GL_ARB_invalidate_subdata"),
        "glInvalidateFramebuffer",
        calls.InvalidateFramebuffer
    );
    load_optional(
        load,
        !es || has("GL_EXT_disjoint_timer_query"),
        es ? "glGetQueryObjectui64vEXT" : "glGetQueryObjectui64v",
        calls.GetQueryObjectui64v
    );

    return {
        .es = es,
        .s3tc = has("GL_EXT_texture_compression_s3tc"),
        .bptc = desktop(4, 2) || has("GL_ARB_texture_compression_bptc")
                || has("GL_EXT_texture_compression_bptc"),
        .astc = es || has("GL_KHR_texture_compression_astc_ldr"),
        .astc_hdr = has("GL_KHR_texture_compression_astc_hdr"),
        .depth_clamp = !es || has("GL_EXT_depth_clamp"),
        .clip_distance = !es || has("GL_EXT_clip_cull_distance"),
        .anisotropy = desktop(4, 6) || has("GL_EXT_texture_filter_anisotropic")
                      || has("GL_ARB_texture_filter_anisotropic"),
        .linear_interpolation = !es || has("GL_NV_shader_noperspective_interpolation"),
        .links_aside =
            has("GL_KHR_parallel_shader_compile") || has("GL_ARB_parallel_shader_compile"),
    };
}

std::string stage_text(std::string_view source, const Dialect& dialect) {
    constexpr std::string_view kDesktop = "#version 410 core";
    // The names that shaders use for numbers a Vulkan device may keep in 16 bits.
    std::string text = shader_precision_source(source, false);

    // The desktop takes it as it is written.
    if (!dialect.es || !text.starts_with(kDesktop)) {
        return text;
    }

    text.erase(0, kDesktop.size());

    return es_opening(text, dialect) + text;
}

}  // namespace openrac::renderer::gpu::opengl
