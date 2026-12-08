// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A GLSL program. Every shader is `#version 410 core`, OpenGOAL's baseline,
// so one source runs on every platform OpenGL 4.1 reaches; on an OpenGL ES 3.2
// context (Android) it is given as GLSL ES 3.20 (es_source). As in OpenGOAL,
// a sampler named tex_T<n> is bound to texture unit n when the program is
// built, so no renderer sets sampler uniforms by hand.

#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>

namespace openrac::renderer {

struct ShaderIntConstant {
    std::string_view name;
    int value;
};

// Specialise standalone `uniform int name;` declarations in our authored GLSL. Missing
// declarations are allowed when a shared variant description serves several stages. Keep
// storage formats and arithmetic unchanged; the compiler removes constant control flow.
std::string shader_constants(std::string source, std::initializer_list<ShaderIntConstant> values);

// A `#version 410 core` source as GLSL ES 3.20: the version line, the extensions it needs where the
// context has them (noperspective, gl_ClipDistance) and the precisions ES wants stated. Without the
// extensions, noperspective varyings are interpolated with perspective and clip distances are
// dropped. Any other source is returned as it is.
std::string es_source(std::string_view source, bool noperspective, bool clip_distance);

class Shader {
public:
    Shader() = default;
    ~Shader();
    Shader(Shader&& other) noexcept;
    Shader& operator=(Shader&& other) noexcept;
    Shader(const Shader&) = delete;
    Shader& operator=(const Shader&) = delete;

    // Compile and link; on failure the GL log is in `error`, prefixed with
    // the shader's name.
    bool build(
        std::string_view name,
        std::string_view vertex,
        std::string_view fragment,
        std::string& error
    );

    // Optional compute program; caller checks capabilities before using it.
    bool build_compute(std::string_view name, std::string_view source, std::string& error);
    void use() const;

    // Returns a stable location, or -1 for an absent declaration. Feature programs keep CPU
    // locations even when one exact variant removes the uniform; native locations are private.
    // Name lookups are cached because renderers ask for the same uniforms every frame.
    int uniform(const char* name) const;

    // Stable logical program handle; feature variants can bind a different native executable.
    unsigned id() const { return m_program; }

    // Delete the program (the context must be current).
    void release();

private:
    unsigned m_program = 0;

    // By the name's address (callers pass literals), with the name itself kept to tell a buffer
    // that was written again apart.
    struct Location {
        std::string name;
        int location = -1;
    };

    // libc++ hashes a pointer's bytes with its general hash; the address itself is enough.
    struct AddressHash {
        std::size_t operator()(const char* name) const noexcept {
            const auto at = reinterpret_cast<std::uintptr_t>(name);

            return static_cast<std::size_t>(at ^ (at >> 4) ^ (at >> 17));
        }
    };

    mutable std::unordered_map<const char*, Location, AddressHash> m_locations;
};

}  // namespace openrac::renderer
