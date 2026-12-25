// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Shared enumeration of enhanced postprocessing, lighting, water, probes and effect materials.

#include "polaris/core/shader_recipe.h"
#include "polaris/enhanced/renderer/shader_recipe_sources.h"
#include "polaris/features/effects/shader_sources.h"

namespace openrac::renderer {
namespace {
namespace ls = lighting::shaders;
namespace sources = enhanced::recipe_sources;

// Enumerates normal, refinement and Hi-Z choices for one GTAO evaluation scale.
void gtao_recipes(ShaderRecipes& recipes, int scale) {
    // Every GTAO variant: with and without normals.
    for (const bool normals : {false, true}) {
        // Quality and performance.
        for (const bool performance : {false, true}) {
            // With and without Hi-Z.
            for (const bool hi_z : {false, true}) {
                const auto [evaluate, composite] = sources::gtao(scale, normals, performance, hi_z);
                recipes.compute("GTAO horizons", evaluate);
                recipes.graphics("GTAO filter", shaders::gtao_vert, composite);
            }
        }
    }
}

// Enumerates colour transforms, bloom and GTAO quality combinations.
void postprocess_recipes(ShaderRecipes& recipes) {
    recipes.graphics("AgX", shaders::gtao_vert, shaders::agx_frag);
    recipes.graphics("bloom downsample", shaders::gtao_vert, shaders::bloom_downsample_frag);
    recipes.graphics("bloom upsample", shaders::gtao_vert, shaders::bloom_upsample_frag);
    recipes.graphics("bloom composite", shaders::gtao_vert, shaders::bloom_composite_frag);
    recipes.compute("GTAO depth bounds", shaders::gtao_depth_comp);

    // Full and half resolution.
    for (const int scale : {1, 2}) {
        gtao_recipes(recipes, scale);
    }
}

// Enumerates early GI, atmosphere and local-light preparation.
void lighting_recipes(ShaderRecipes& recipes) {
    const lighting::shader_sources::Options options;

    // Early lighting at both scales.
    for (const int scale : {2, 4}) {
        // With full and cheap shadows.
        for (const bool fast : {false, true}) {
            recipes.compute("early GI and cascades", sources::early_lighting(scale, fast, options));
        }
    }

    for (const int scale : {2, 4}) {
        recipes.compute("early GI upscale", sources::early_upscale(scale));
    }

    // The atmosphere with and without fog volumes.
    for (const bool no_volumes : {false, true}) {
        recipes.compute("atmosphere transport", sources::atmosphere(no_volumes));
    }

    recipes.graphics(
        "local fog over authored sky",
        shaders::gtao_vert,
        lighting::shader_sources::atmosphere_fragment(ls::atmosphere_sky_frag, options)
    );
    recipes.compute("Forward+ light culling", ls::local_lights_comp);
}

// Enumerates water, ocean, wetness and texture preparation.
void water_recipes(ShaderRecipes& recipes) {
    recipes.compute("water window metadata", ls::water_window_comp);
    recipes.compute("water surface waves", ls::water_comp);
    recipes.compute(
        "water lighting cache",
        std::string("#version 430 core\n#define OPENRAC_PROBE_PIXEL ivec2(-1)\n") + ls::probes_glsl
            + ls::water_lighting_comp
    );
    recipes.compute("ocean inverse FFT", ls::ocean_fft_comp);
    recipes.compute("water attachment momentum", sources::water_float());
    recipes.compute("Ratchet surface wetness", sources::wetness());
    recipes.compute("water authored UV animation", sources::water_uv());

    // Each of the four wrap modes.
    for (unsigned wrap = 0; wrap < 4; ++wrap) {
        recipes.compute("texture upscale", sources::texture_upscale(wrap));
    }
}

// Enumerates probe placement and reflection kernels.
void probe_recipes(ShaderRecipes& recipes) {
    recipes.compute("probe sphere compaction", ls::probe_spheres_comp);
    recipes.graphics("probe placement spheres", ls::probe_spheres_vert, ls::probe_spheres_frag);
    recipes.compute("tiled environment-probe culling", ls::environment_selection_comp);
    recipes.graphics(
        "environment capture spheres",
        ls::environment_preview_vert,
        std::string("#version 410 core\n") + ls::environment_glsl + ls::environment_preview_frag
    );
}

// Adds tested, fixed and untextured forms of one assembled effect material. `pairs`: the fixed
// and animated forms draw the quads, so they read the pair runs' second texture.
void emit_effect(
    ShaderRecipes& recipes, const std::string& vertex, const std::string& material, bool pairs
) {
    // Fixed and animated effect vertices.
    for (const bool fixed : {false, true}) {
        auto vertex_source = effect_sources::vertex(vertex);
        auto fragment = effect_sources::fragment(effect_sources::base_fragment(fixed), material);

        // The quads' shader takes the define in both stages (EffectRenderer::build_quad_shader).
        if (pairs) {
            vertex_source =
                effect_sources::with_define(std::move(vertex_source), "OPENRAC_EFFECT_PAIR");
            fragment = effect_sources::with_define(std::move(fragment), "OPENRAC_EFFECT_PAIR");
        }

        recipes.graphics("effect material", vertex_source, fragment);
    }

    // The plain material also draws the layered strips (EffectRenderer::build_layer_shader).
    if (pairs) {
        recipes.graphics(
            "effect material layers",
            effect_sources::with_define(effect_sources::vertex(vertex), "OPENRAC_EFFECT_LAYERS"),
            effect_sources::with_define(
                effect_sources::fragment(effect_sources::base_fragment(true), material),
                "OPENRAC_EFFECT_LAYERS"
            )
        );
    }

    recipes.graphics(
        "effect material tested",
        effect_sources::vertex(vertex),
        effect_sources::fragment(effect_sources::base_fragment(false), material)
    );
    recipes.graphics(
        "effect material untextured",
        effect_sources::vertex(vertex),
        effect_sources::fragment(effect_sources::untextured(), material)
    );
}

// Combines ocean, spectral-wave and local-water choices for one atmosphere source.
void water_effect_recipes(ShaderRecipes& recipes, const std::string& medium) {
    // Water with and without the ocean.
    for (const bool ocean : {false, true}) {
        // With and without a spectrum.
        for (const bool spectrum : {false, true}) {
            // A spectrum is available only for the ocean optics path.
            if (spectrum && !ocean) {
                continue;
            }

            // With the simulation local and over the whole domain.
            for (const bool local : {false, true}) {
                emit_effect(
                    recipes,
                    sources::water_vertex_source(ocean, spectrum, local),
                    sources::water_fragment_source(ocean, spectrum, local) + medium,
                    false
                );
            }
        }
    }
}

// Combines water optics with both atmosphere paths for effect materials.
void effect_recipes(ShaderRecipes& recipes) {
    const std::string plain = "vec3 effect_material(vec3 rgb){return rgb;}\n";

    // Effects with and without the atmosphere.
    for (const bool atmosphere : {false, true}) {
        const auto medium = atmosphere ? "#define OPENRAC_EFFECT_ATMOSPHERE 1\n"
                                             + lighting::shader_sources::sampling_source()
                                       : std::string{};
        emit_effect(recipes, {}, plain + medium, true);

        water_effect_recipes(recipes, medium);
    }
}
}  // namespace

void enhanced_shader_recipes(ShaderRecipes& recipes) {
    postprocess_recipes(recipes);
    lighting_recipes(recipes);
    water_recipes(recipes);
    probe_recipes(recipes);
    effect_recipes(recipes);
}
}  // namespace openrac::renderer
