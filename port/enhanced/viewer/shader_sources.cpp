// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Context-free composition of probe, water, atmosphere and mesh lighting sources.

#include "enhanced/viewer/shader_sources.h"

#include "enhanced_viewer_shaders.h"
#include "renderer/gl/shader.h"
#include "renderer_shaders.h"

namespace openrac::lighting::shader_sources {
const std::string& local_light_source() {
    const static std::string source = [] {
        std::string result = shaders::probes_glsl;
        result.insert(result.find("// Default local lights"), shaders::local_lights_glsl);
        return result;
    }();

    return source;
}

std::string probe_shader_source(std::string source, const Options& options) {
    // Without enhanced rendering the source is used as it is.
    if (!options.enhanced) {
        return source;
    }

    source.insert(source.find('\n') + 1, local_light_source());
    source.insert(source.find('\n') + 1, shaders::shading_brdf_glsl);
    source.insert(source.find('\n') + 1, renderer::shaders::shading_normal_glsl);

    // Vulkan can gather shadow samples in one fetch.
    if (options.vulkan && options.gather) {
        source.insert(source.find('\n') + 1, "#define OPENRAC_SHADOW_GATHER 1\n");
    }

    // The reference filter is for tests that compare filters.
    if (options.filter_reference) {
        source.insert(source.find('\n') + 1, "#define OPENRAC_SHADOW_FILTER_REFERENCE 1\n");
    }

    return source;
}

std::string probe_mesh_fragment(std::string source, const Options& options) {
    // Without enhanced rendering the source is used as it is.
    if (!options.enhanced) {
        return source;
    }

    source.insert(source.find('\n') + 1, shaders::environment_glsl);
    source += "\n#if !defined(OPENRAC_SOLID)\n";
    source += shaders::glass_composite_glsl;
    source += shaders::thin_glass_glsl;
    source += "\n#endif\n";
    source = probe_shader_source(std::move(source), options);
    // Shared sunlight code reads the cloud attenuation declared by this prelude.
    source.insert(source.find('\n') + 1, shaders::cloud_shadows_glsl);

    return source;
}

std::string probe_early_fragment(std::string source, const Options& options) {
    // Only enhanced rendering has early lighting.
    if (options.enhanced) {
        source.insert(source.find('\n') + 1, "#define OPENRAC_EARLY_LIGHTING 1\n");
        source += shaders::early_lighting_glsl;
    }

    return probe_mesh_fragment(std::move(source), options);
}

std::string sampling_source() {
    return std::string(shaders::atmosphere_transport_glsl) + "\n"
           + std::string(shaders::atmosphere_sample_glsl) + "\n";
}

std::string atmosphere_fragment(std::string source, const Options& options) {
    // The atmosphere is only on the Vulkan renderer with enhanced rendering.
    if (!options.vulkan || !options.enhanced) {
        return source;
    }

    source.insert(source.find('\n') + 1, "#define OPENRAC_ATMOSPHERE 1\n");
    source.insert(source.find("void main()"), sampling_source());

    return source;
}

std::string water_vertex(std::string source, const Options& options) {
    // The water vertex code is only on the Vulkan renderer with enhanced rendering.
    if (!options.vulkan || !options.enhanced) {
        return source;
    }

    source.replace(0, source.find('\n'), "#version 430 core");
    source.insert(
        source.find('\n') + 1,
        "#define OPENRAC_WATER_FLOAT 1\n#define OPENRAC_WATER_FLOAT_FILTERED 1\n"
    );
    std::string helpers = std::string(shaders::water_window_glsl) + "\n"
                          + std::string(shaders::water_swell_glsl) + "\n"
                          + std::string(shaders::water_displacement_glsl) + "\n"
                          + std::string(shaders::water_float_glsl) + "\n";

    // A local water simulation reads its own window.
    if (options.water_local) {
        helpers.insert(0, "#define OPENRAC_WATER_LOCAL 1\n");
        helpers = renderer::shader_constants(std::move(helpers), {{"water_sim_local", 1}});
    }

    source.insert(source.find("void main()"), helpers);

    return source;
}

std::string hero_only_source(const char* source) {
    return std::string("#ifndef OPENRAC_STATIC_COLOUR\n") + source + "\n#endif\n";
}

std::string hero_shader(
    std::string source, const char* fur_source, bool fragment, const Options& options
) {
    // Hero wetness needs GLSL 4.3, so it is only on Vulkan with enhanced rendering.
    if (options.vulkan && options.enhanced) {
        source.replace(0, source.find('\n'), "#version 430 core");
        source.insert(source.find('\n') + 1, "#define OPENRAC_HERO_WETNESS 1\n");
        // Static world variants cannot contain the live, skinned hero: keep their fur path absent.
        source.insert(
            source.find('\n') + 1,
            "#ifndef OPENRAC_STATIC_COLOUR\n#define OPENRAC_HERO_FUR 1\n#endif\n"
        );
        source.insert(source.find('\n') + 1, hero_only_source(fur_source));
        source.insert(source.find('\n') + 1, hero_only_source(shaders::fur_shell_glsl));

        // The fragment stage of the fur gets its own define.
        if (fragment) {
            source.insert(source.find('\n') + 1, "#define OPENRAC_FUR_FRAGMENT 1\n");
        }
    }

    return source;
}

std::string hero_fragment(std::string source, const Options& options) {
    // On Vulkan with enhanced rendering the hero's probe surface is wrapped with wetness.
    if (options.vulkan && options.enhanced) {
        const auto surface = source.find("vec3 probe_surface(");

        // Material response shares existing lighting helpers and never changes coverage or depth.
        if (surface != std::string::npos) {
            source.insert(surface, shaders::foliage_glsl);
        }

        const auto fur_surface = source.find("vec3 probe_surface(");

        // The fur's surface goes before the hero's probe surface when the source has one.
        if (fur_surface != std::string::npos) {
            source.insert(
                fur_surface,
                hero_only_source(shaders::fur_lighting_glsl)
                    + hero_only_source(shaders::fur_environment_glsl)
            );
        }

        source.insert(source.find('\n') + 1, hero_only_source(shaders::fur_detail_glsl));
    }

    return hero_shader(std::move(source), shaders::fur_glsl, true, options);
}

std::string mesh_vertex(std::string source, const Options& options) {
    source = hero_shader(std::move(source), shaders::fur_vertex_glsl, false, options);

    // The game's own light floats nothing on the water.
    return options.game_light ? source : water_vertex(std::move(source), options);
}

std::string mesh_fragment(std::string source, const Options& options) {
    source = hero_fragment(probe_mesh_fragment(std::move(source), options), options);

    // The game's own light: the define leaves the probe and reflection code out, and no fog.
    if (options.game_light) {
        source.insert(source.find('\n') + 1, "#define OPENRAC_GAME_LIGHT 1\n");
        return source;
    }

    return atmosphere_fragment(std::move(source), options);
}

std::string motion_fragment(std::string source, const Options& options) {
    return hero_shader(std::move(source), shaders::fur_glsl, true, options);
}

std::string early_fragment(std::string source, const Options& options) {
    return atmosphere_fragment(
        hero_fragment(probe_early_fragment(std::move(source), options), options), options
    );
}
}  // namespace openrac::lighting::shader_sources
