// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A GLSL program. Every shader is `#version 410 core`; the Vulkan backend takes its packaged or
// compiled SPIR-V. A sampler named tex_T<n> is bound to texture unit n when the program is built,
// so no renderer sets sampler uniforms by hand.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "polaris/gpu/submit.h"

namespace openrac::renderer {

// One integer uniform to turn into a compile-time constant (shader_constants).
struct ShaderIntConstant {
    std::string_view name;  // The uniform's name in the GLSL.
    int value;              // The value the constant takes.
};

// Returns `source` with each `uniform int name;` declaration of `values` replaced by a constant of
// that value, in the port's own GLSL. A name with no declaration is allowed, for a variant
// description that serves several stages. Storage formats and arithmetic stay as they are; the
// compiler removes the control flow that the constants decide.
std::string shader_constants(std::string source, std::initializer_list<ShaderIntConstant> values);

// A linked GLSL program and its cached uniform locations.
//
// Move-only. The destructor frees nothing: the owner calls release() while the graphics device
// is open. Only the render thread uses it.
class Shader {
public:
    Shader() = default;
    // Frees nothing; release() frees the program while the device is open.
    ~Shader();
    // Takes `other`'s program and locations, leaving it empty.
    Shader(Shader&& other) noexcept;
    // Takes `other`'s program and locations, leaving it empty. Does not free a program this one
    // held.
    Shader& operator=(Shader&& other) noexcept;
    Shader(const Shader&) = delete;
    Shader& operator=(const Shader&) = delete;

    // Compiles and links `vertex` and `fragment`, replacing any program held before. False on
    // failure, with the log in `error` prefixed with the shader's name.
    bool build(
        std::string_view name,
        std::string_view vertex,
        std::string_view fragment,
        std::string& error,
        gpu::ProgramUse use = gpu::ProgramUse::Always
    );

    // Compiles and links a compute program from `source`, as build() does. The caller checks that
    // the context has compute before using it.
    bool build_compute(std::string_view name, std::string_view source, std::string& error);
    // Makes the program the one that draws use.
    void use() const;

    // Returns a stable location, or -1 for an absent declaration. Feature programs keep CPU
    // locations even when one exact variant removes the uniform; native locations are private.
    // Name lookups are cached because renderers ask for the same uniforms every frame.
    int uniform(const char* name) const;

    // Sets a constant of the program. It keeps the value until it is set again, and it is what the
    // draws after this read; the program need not be in use. `at` is the constant's name in the
    // shader or its place (uniform()); a program without it ignores the call. `values` is one
    // number, two to four floats, or an array of floats, vectors or matrices.
    template <typename... Values>
    void set(const char* at, const Values&... values) const {
        set(uniform(at), values...);
    }

    void set(int at, int value) const { write(at, std::as_bytes(std::span(&value, 1))); }

    void set(int at, unsigned value) const { write(at, std::as_bytes(std::span(&value, 1))); }

    void set(int at, float value) const { write(at, std::as_bytes(std::span(&value, 1))); }

    void set(int at, float x, float y) const { set(at, std::array{x, y}); }

    void set(int at, float x, float y, float z) const { set(at, std::array{x, y, z}); }

    void set(int at, float x, float y, float z, float w) const { set(at, std::array{x, y, z, w}); }

    template <std::size_t Count>
    void set(int at, const std::array<float, Count>& values) const {
        write(at, std::as_bytes(std::span(values)));
    }

    void set(int at, std::span<const float> values) const { write(at, std::as_bytes(values)); }

    template <std::size_t Count>
    void set(int at, std::span<const std::array<float, Count>> values) const {
        write(at, std::as_bytes(values));
    }

    // Returns the locations of `names`, in their order, as uniform() gives them. `names` must be a
    // constant array at namespace scope: its address finds the locations again without any name
    // lookup. The result stays valid until the program is built again, released or moved.
    std::span<const int> uniforms(std::span<const char* const> names) const;

    // Stable logical program handle; feature variants can bind a different native executable.
    unsigned id() const { return m_program; }

    // Deletes the program and forgets its locations (the device must be open).
    void release();

private:
    // Sets the constant or the sampler at `at` to `values`.
    void write(int at, std::span<const std::byte> values) const;

    // The logical program; 0 when none is built.
    unsigned m_program = 0;

    // By the name's address (callers pass literals), with the name itself kept to tell a buffer
    // that was written again apart.
    struct Location {
        std::string name;   // The name as it was when looked up.
        int location = -1;  // Its location; -1 for an absent declaration.
    };

    // The locations of one list of names given to uniforms().
    struct LocationList {
        const char* const* names;    // The list's address, which names it.
        std::vector<int> locations;  // Its names' locations, in the list's order.
    };

    // libc++ hashes a pointer's bytes with its general hash; the address itself is enough.
    struct AddressHash {
        // Returns the hash of `name`'s address, with its higher bits folded into the low ones.
        std::size_t operator()(const char* name) const noexcept {
            const auto at = reinterpret_cast<std::uintptr_t>(name);

            return static_cast<std::size_t>(at ^ (at >> 4) ^ (at >> 17));
        }
    };

    // The locations uniform() has looked up, by the name's address.
    mutable std::unordered_map<const char*, Location, AddressHash> m_locations;
    // The lists uniforms() has looked up; a program is asked for a few.
    mutable std::vector<LocationList> m_lists;
};

}  // namespace openrac::renderer
