// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Scene shader assembly shared by runtime upload and the CPU-only variant compiler.
#pragma once
#include <algorithm>
#include <cstring>
#include <string>

#include "renderer/gl/shader.h"
#include "renderer_shaders.h"
#include "scene/shader_slots.h"
#include "scene_shaders.h"

namespace openrac::scene {
// Owns the scene/provider assemblies used by every corresponding program slot.
struct SceneShaderInputs {
    std::string vertex;             // Mesh positions and surface interfaces.
    std::string fragment;           // Mesh colour with the chosen lighting provider.
    std::string early_fragment;     // Optional cached early-lighting colour path.
    std::string depth_vertex;       // Matching deformation for the depth prepass.
    bool lighting = false;          // Probe lighting declarations are available.
    bool early = false;             // Early-lighting source and outputs are available.
    bool enhanced = false;          // Matching surface-normal output is required.
    bool materials = false;         // Native batch material paths are supported.
    bool bake_probe_modes = false;  // Vulkan enhanced scene colour programs.
    // The mesh stages that draw only the game's own light; empty when there is no such form.
    std::string game_vertex;
    std::string game_fragment;
};

namespace shader_recipe_detail {

// The general mesh's alpha-split draws have exposed driver bugs after SPIR-V optimisation.
inline std::string preserve_alpha_control_flow(std::string source) {
    source.insert(source.find('\n') + 1, "#define OPENRAC_PRESERVE_SPIRV_CONTROL_FLOW 1\n");
    return source;
}

// Emits the probe fallback programs, probe mode 0, in slots 23 and 24.
template <class Emit>
bool probe_fallback_recipes(
    const SceneShaderInputs& input, const std::string& solid, Emit& emit, std::string& error
) {
    const auto fallback_vertex = renderer::shader_constants(input.vertex, {{"probe_mode", 0}});

    // The fallback programs, probe mode 0, in slots 23 and 24.
    return emit(
               23,
               "mesh (probe fallback)",
               fallback_vertex,
               preserve_alpha_control_flow(
                   renderer::shader_constants(input.fragment, {{"probe_mode", 0}})
               ),
               error
           )
           && emit(
               24,
               "mesh (solid) (probe fallback)",
               fallback_vertex,
               renderer::shader_constants(solid, {{"probe_mode", 0}}),
               error
           );
}

// Emits the probe lighting slots: the cheaper probe light and the coverage views, with the
// fallback programs when the probe mode is baked in.
template <class Emit>
bool probe_recipes(
    const SceneShaderInputs& input, const std::string& solid, Emit& emit, std::string& error
) {
    const auto& mesh_vertex = input.vertex;
    const auto& fragment = input.fragment;
    std::string coverage(fragment);
    std::string coverage_solid(solid);

    coverage.insert(coverage.find('\n') + 1, "#define OPENRAC_PROBE_COVERAGE 1\n");
    coverage_solid.insert(coverage_solid.find('\n') + 1, "#define OPENRAC_PROBE_COVERAGE 1\n");
    std::string coverage_vertex(mesh_vertex);

    // Vulkan's enhanced programs pick the probe mode as a constant, with mode 0 kept as a
    // fallback.
    if (input.bake_probe_modes) {
        coverage_vertex =
            renderer::shader_constants(std::move(coverage_vertex), {{"probe_mode", 4}});
        coverage = renderer::shader_constants(std::move(coverage), {{"probe_mode", 4}});
        coverage_solid = renderer::shader_constants(std::move(coverage_solid), {{"probe_mode", 4}});

        // The fallback programs, probe mode 0, come before the rest.
        if (!probe_fallback_recipes(input, solid, emit, error)) {
            return false;
        }
    }

    std::string fast(fragment);

    fast.insert(fast.find('\n') + 1, "#define OPENRAC_PROBE_FAST 1\n");

    // The cheaper probe light and the two coverage views, in slots 3 to 5.
    return emit(
               3,
               "mesh (cheaper probe light)",
               mesh_vertex,
               preserve_alpha_control_flow(fast),
               error
           )
           && emit(
               4,
               "mesh (probe coverage)",
               coverage_vertex,
               preserve_alpha_control_flow(coverage),
               error
           )
           && emit(5, "mesh (solid, probe coverage)", coverage_vertex, coverage_solid, error);
}

// Emits the early-lit mesh and its solid form, in slots 6 and 7.
template <class Emit>
bool early_recipes(const SceneShaderInputs& input, Emit& emit, std::string& error) {
    const std::string& early = input.early_fragment;
    std::string early_solid(early);

    early_solid.insert(early_solid.find('\n') + 1, "#define OPENRAC_SOLID 1\n");

    // The early-lit mesh and its solid form, in slots 6 and 7.
    return emit(6, "early lit mesh", input.vertex, preserve_alpha_control_flow(early), error)
           && emit(7, "early lit solid", input.vertex, early_solid, error);
}

// Emits the base, lighting diagnostics and early-lighting slots.
template <class Emit>
bool base_recipes(
    const SceneShaderInputs& input, const std::string& solid, Emit& emit, std::string& error
) {
    const auto& mesh_vertex = input.vertex;
    const auto& fragment = input.fragment;

    // The plain mesh, its solid form and the sky are always built; a failure stops the rest.
    if (!emit(0, "mesh", mesh_vertex, preserve_alpha_control_flow(fragment), error)
        || !emit(1, "mesh (solid)", mesh_vertex, solid, error)
        || !emit(2, "sky", shaders::sky_vert, shaders::sky_frag, error)) {
        return false;
    }

    // With probe lighting, the coverage view and the cheaper probe light get slots of their own.
    if (input.lighting && !probe_recipes(input, solid, emit, error)) {
        return false;
    }

    // With early lighting, its colour path gets a mesh and a solid slot.
    return !input.early || early_recipes(input, emit, error);
}

// Emits native opaque batches only when the renderer supports them.
template <class Emit>
bool batch_recipes(const SceneShaderInputs& input, Emit& emit, std::string& error) {
    const auto& mesh_vertex = input.vertex;
    const auto& fragment = input.fragment;

    // Only a renderer with native batch materials gets the batch programs.
    if (input.materials) {
        // The batch's opaque, non-solid geometry never draws an added effect.
        const auto opaque_source = [](std::string source) {
            const auto effect = source.find("uniform int probe_effect;");

            // A source without the uniform has no effect to switch off.
            if (effect != std::string::npos) {
                source.replace(
                    effect, std::strlen("uniform int probe_effect;"), "const int probe_effect = 0;"
                );
            }

            return source;
        };

        // The batch's colour program, and its early-lit form when early lighting is on.
        if (!emit(8, "opaque colour batch", mesh_vertex, opaque_source(fragment), error)
            || (input.early
                && !emit(
                    9,
                    "early opaque colour batch",
                    mesh_vertex,
                    opaque_source(input.early_fragment),
                    error
                ))) {
            return false;
        }
    }

    return true;
}

// Makes both stages agree on static/solid feature interfaces and constant pass controls.
inline std::string colour_fragment(std::string source, unsigned variant) {
    source.insert(source.find('\n') + 1, "#define OPENRAC_COLOUR_SPECIALISED 1\n");

    // Both stages must agree when static variants remove material-specific interfaces.
    if (variant < 2) {
        source.insert(source.find('\n') + 1, "#define OPENRAC_STATIC_COLOUR 1\n");
    }

    // Variant 0 is the solid static one, which also drops the alpha discard.
    if (variant == 0) {
        source.insert(source.find('\n') + 1, "#define OPENRAC_SOLID 1\n");
    }

    // The pass controls become constants 0, so the compiler drops the passes this program never
    // runs.
    for (const auto* name :
         {"metal_pass", "glow_pass", "translucent_pass", "effect_pass", "probe_effect"}) {
        source = renderer::shader_constants(std::move(source), {{name, 0}});
    }

    return source;
}

// Emits specialized static and animated colour programs, including early-lighting versions.
template <class Emit>
bool colour_recipes(const SceneShaderInputs& input, Emit& emit, std::string& error) {
    const auto& mesh_vertex = input.vertex;

    // The same small pass shaders also serve OpenGL and direct/CPU draws. No
    // material-buffer or batching capability is required to fix these controls.
    // Keep opaque features constant per native program. In particular,
    // static geometry never needs the joint-palette path, and solid
    // geometry must not inherit the alpha shader's discard instructions.
    // One program per variant: 0 solid static, 1 alpha static, 2 opaque moby.
    for (unsigned variant = 0; variant < 3u; ++variant) {
        std::string vertex(mesh_vertex);

        vertex.insert(vertex.find('\n') + 1, "#define OPENRAC_COLOUR_SPECIALISED 1\n");
        vertex = renderer::shader_constants(vertex, {{"metal_pass", 0}});

        // The two static variants drop the skinning path, since static geometry has no joints.
        if (variant < 2) {
            vertex.insert(vertex.find('\n') + 1, "#define OPENRAC_STATIC_COLOUR 1\n");
            vertex = renderer::shader_constants(vertex, {{"skinning", 0}});
        }

        const char* const names[] =
            {"solid static colour", "alpha static colour", "opaque moby colour"};

        // Slots 10 to 12 hold the colour variants, 13 to 15 their early-lit forms.
        if (!emit(
                10 + variant,
                names[variant],
                vertex,
                colour_fragment(input.fragment, variant),
                error
            )
            || (input.early
                && !emit(
                    13 + variant,
                    std::string("early ") + names[variant],
                    vertex,
                    colour_fragment(input.early_fragment, variant),
                    error
                ))) {
            return false;
        }
    }

    return true;
}

// Adds the early-lighting controls for static translucent geometry.
inline std::string early_translucent_fragment(std::string early) {
    // Mark the source early-lit translucent, specialised and static.
    for (const char* define :
         {"#define OPENRAC_EARLY_TRANSLUCENT 1\n",
          "#define OPENRAC_COLOUR_SPECIALISED 1\n",
          "#define OPENRAC_STATIC_COLOUR 1\n"}) {
        early.insert(early.find('\n') + 1, define);
    }

    // Only the translucent pass runs: the other pass controls become constant 0.
    for (const auto* name : {"metal_pass", "glow_pass", "effect_pass", "probe_effect"}) {
        early = renderer::shader_constants(std::move(early), {{name, 0}});
    }

    early = renderer::shader_constants(std::move(early), {{"translucent_pass", 1}});

    return early;
}

// Emits the inexpensive and reference translucent paths, then optional early lighting.
template <class Emit>
bool translucent_recipes(const SceneShaderInputs& input, Emit& emit, std::string& error) {
    const auto& mesh_vertex = input.vertex;
    const auto& fragment = input.fragment;
    std::string static_vertex(mesh_vertex);
    std::string static_translucent(fragment);

    static_vertex.insert(static_vertex.find('\n') + 1, "#define OPENRAC_COLOUR_SPECIALISED 1\n");
    static_translucent
        .insert(static_translucent.find('\n') + 1, "#define OPENRAC_COLOUR_SPECIALISED 1\n");
    static_vertex.insert(static_vertex.find('\n') + 1, "#define OPENRAC_STATIC_COLOUR 1\n");
    static_translucent
        .insert(static_translucent.find('\n') + 1, "#define OPENRAC_STATIC_COLOUR 1\n");
    static_vertex = renderer::shader_constants(std::move(static_vertex), {{"skinning", 0}});
    static_vertex = renderer::shader_constants(std::move(static_vertex), {{"metal_pass", 0}});

    // Only the translucent pass runs: the other pass controls become constant 0.
    for (const auto* name : {"metal_pass", "glow_pass", "effect_pass", "probe_effect"}) {
        static_translucent = renderer::shader_constants(std::move(static_translucent), {{name, 0}});
    }

    static_translucent =
        renderer::shader_constants(std::move(static_translucent), {{"translucent_pass", 1}});
    // The default blended static pass reads cheaper probe light and shadows (Enhanced is
    // allowed to be lossy, probe-fast-blended); the full one stays as the reference.
    std::string static_fast(static_translucent);

    static_fast.insert(static_fast.find('\n') + 1, "#define OPENRAC_PROBE_FAST 1\n");

    // The cheaper static translucent program in slot 16, the full reference in 17.
    if (!emit(16, "static translucent colour", static_vertex, static_fast, error)
        || !emit(
            17,
            "static translucent colour, full probe light",
            static_vertex,
            static_translucent,
            error
        )) {
        return false;
    }

    // With early lighting, static translucent geometry gets an early-lit program too.
    if (input.early) {
        const auto early = early_translucent_fragment(input.early_fragment);

        // The early-lit static translucent program, in slot 18.
        if (!emit(18, "static translucent colour, early lighting", static_vertex, early, error)) {
            return false;
        }
    }

    return true;
}

// Emits minimal depth programs and optional matching normal outputs.
template <class Emit>
bool depth_recipes(const SceneShaderInputs& input, Emit& emit, std::string& error) {
    const std::string depth_source = input.depth_vertex;
    std::string depth_vertex(depth_source);
    std::string depth_fragment(shaders::mesh_depth_frag);

    depth_vertex.insert(depth_vertex.find('\n') + 1, "#define OPENRAC_DEPTH_SOLID 1\n");
    depth_fragment.insert(depth_fragment.find('\n') + 1, "#define OPENRAC_DEPTH_SOLID 1\n");

    // The depth programs for alpha-tested and solid geometry, in slots 19 and 20.
    if (!emit(19, "mesh depth", depth_source, shaders::mesh_depth_frag, error)
        || !emit(20, "mesh depth solid", depth_vertex, depth_fragment, error)) {
        return false;
    }

    // Compatibility rendering retains the minimal depth-only shaders.
    if (input.enhanced) {
        const std::string define = "#define OPENRAC_DEPTH_NORMALS 1\n";
        std::string vertex(depth_source);
        std::string normal_fragment(shaders::mesh_depth_frag);

        normal_fragment
            .insert(normal_fragment.find('\n') + 1, renderer::shaders::shading_normal_glsl);
        depth_fragment
            .insert(depth_fragment.find('\n') + 1, renderer::shaders::shading_normal_glsl);
        vertex.insert(vertex.find('\n') + 1, define);
        normal_fragment.insert(normal_fragment.find('\n') + 1, define);
        depth_vertex.insert(depth_vertex.find('\n') + 1, define);
        depth_fragment.insert(depth_fragment.find('\n') + 1, define);

        // The depth programs with surface normals, in slots 21 and 22.
        if (!emit(21, "mesh surface depth", vertex, normal_fragment, error)
            || !emit(22, "mesh solid surface depth", depth_vertex, depth_fragment, error)) {
            return false;
        }
    }

    return true;
}

// Emits the forms for the game's own light alone: the same recipes over the leaner stages, each
// program into the slot kGameLightSlots gives its source slot. The other slots have no such form.
template <class Emit>
bool game_light_recipes(const SceneShaderInputs& input, Emit& emit, std::string& error) {
    SceneShaderInputs lean = input;

    lean.vertex = input.game_vertex;
    lean.fragment = input.game_fragment;
    lean.early = false;
    std::string solid(lean.fragment);

    solid.insert(solid.find('\n') + 1, "#define OPENRAC_SOLID 1\n");
    auto to_slot = [&emit](
                       unsigned slot,
                       std::string_view name,
                       const std::string& vertex,
                       const std::string& fragment,
                       std::string& why
                   ) {
        const auto at =
            std::ranges::find(kGameLightSlots, slot, [](const auto& pair) { return pair.first; });

        return at == kGameLightSlots.end()
               || emit(at->second, std::string(name) + ", game light", vertex, fragment, why);
    };

    return base_recipes(lean, solid, to_slot, error) && batch_recipes(lean, to_slot, error)
           && colour_recipes(lean, to_slot, error) && translucent_recipes(lean, to_slot, error);
}
}  // namespace shader_recipe_detail

// Emits stable destination slots for LevelScene and build recipes; stops at the first failure.
template <class Emit>
bool scene_shader_recipes(const SceneShaderInputs& input, Emit emit, std::string& error) {
    // mesh.frag again with OPENRAC_SOLID, after its version line (which has to stay the first).
    // The registered lighting puts its GLSL into the mesh shader; without it the scene's own.
    const std::string fragment = input.fragment;
    std::string solid(fragment);

    solid.insert(solid.find('\n') + 1, "#define OPENRAC_SOLID 1\n");

    return shader_recipe_detail::base_recipes(input, solid, emit, error)
           && shader_recipe_detail::batch_recipes(input, emit, error)
           && shader_recipe_detail::colour_recipes(input, emit, error)
           && shader_recipe_detail::translucent_recipes(input, emit, error)
           && shader_recipe_detail::depth_recipes(input, emit, error)
           && (input.game_fragment.empty()
               || shader_recipe_detail::game_light_recipes(input, emit, error));
}
}  // namespace openrac::scene
