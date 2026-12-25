// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Owned shader source requests collected by build recipes and strict package coverage tests.

#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace openrac::renderer {
// An owned source assembly request, with native Vulkan and raw-GLSL paths marked explicitly.
struct ShaderRecipe {
    // The diagnostic name, the graphics or compute sources, and a native recipe's definitions.
    std::string name, vertex, fragment, compute, definitions;
    bool native = false;  // True for a native Vulkan source with its own bindings.
    bool raw = false;     // Internal Vulkan shaders bypass Shader's enhanced preamble.
};

// Makes the program of `recipe` before a level asks for it, if gpu::wants_programs() waits for it.
// Returns the program, the caller's to free, or 0: most recipes are of choices nobody drew with.
[[nodiscard]] unsigned make_program_ahead(const ShaderRecipe& recipe);

// Appends source requests in a stable order shared by production assembly and package tests.
struct ShaderRecipes {
    // Keeps a graphics source pair; raw recipes bypass Shader's enhanced preamble.
    void graphics(
        std::string_view name, std::string_view vertex, std::string_view fragment, bool raw = false
    ) {
        entries.push_back(
            {std::string(name), std::string(vertex), std::string(fragment), {}, {}, false, raw}
        );
    }

    // Keeps one OpenGL-shaped compute source and its diagnostic name.
    void compute(std::string_view name, std::string_view source, bool raw = false) {
        entries.push_back({std::string(name), {}, {}, std::string(source), {}, false, raw});
    }

    // Keeps explicit native Vulkan bindings and preprocessor definitions.
    void native(std::string_view name, std::string_view source, std::string_view definitions = {}) {
        entries.push_back(
            {std::string(name), {}, {}, std::string(source), std::string(definitions), true, true}
        );
    }

    std::vector<ShaderRecipe> entries;  // Owned requests in first-use order.
};

// Appends the renderer, scene, enhanced and native families without creating a graphics context.
void renderer_shader_recipes(ShaderRecipes& recipes, bool enhanced);
// Appends the scene renderers' recipes, for enhanced or plain rendering by `enhanced`.
void scene_shader_recipes(ShaderRecipes& recipes, bool enhanced);
// Appends the enhanced renderer's recipes.
void enhanced_shader_recipes(ShaderRecipes& recipes);
// Appends the native Vulkan recipes.
void native_shader_recipes(ShaderRecipes& recipes);
// Appends the FSR recipes.
void fsr_shader_recipes(ShaderRecipes& recipes);
}  // namespace openrac::renderer
