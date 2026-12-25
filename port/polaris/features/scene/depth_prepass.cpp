// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// LevelScene's rigid depth prepass programs, part of level_renderer.h: the depth-only shaders for
// static geometry, built with and without shading normals and for alpha-tested and solid draws.

#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/features/scene/level_lighting.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/terrain_morph_shader.h"
#include "renderer_shaders.h"
#include "scene_shaders.h"

namespace openrac::scene {
// Also clears any shaders made before a later variant failed to compile.
void LevelScene::release_rigid_depth_programs() {
    // Both program sets, plain depth and depth with normals, are freed the same way.
    for (auto* programs : {&m_rigid_depth, &m_rigid_surface_depth}) {
        // Each set holds one program per alpha mode.
        for (auto& shader : *programs) {
            shader.release();
        }
    }
}

bool LevelScene::make_rigid_depth_programs(std::string& error) {
    release_rigid_depth_programs();
    const auto source = m_lighting
                            ? m_lighting->rigid_depth_vertex(std::string(shaders::mesh_depth_vert))
                            : std::optional<std::string>{shaders::mesh_depth_vert};

    // A lighting hook may have no rigid depth prepass at all; that is not a failure.
    if (!source) {
        return true;
    }

    // The second pass builds the variant that also writes shading normals.
    for (unsigned normals = 0; normals < 2; ++normals) {
        auto& programs = normals ? m_rigid_surface_depth : m_rigid_depth;

        // Program 0 tests alpha masks; program 1 draws solid geometry with no alpha test.
        for (unsigned solid = 0; solid < 2; ++solid) {
            std::string vertex =
                renderer::enhanced_rendering_available() ? terrain_morph_vertex(*source) : *source;
            std::string fragment(shaders::mesh_depth_frag);

            vertex.insert(vertex.find('\n') + 1, "#define OPENRAC_DEPTH_RIGID 1\n");

            // The normals variant adds the shading normal helper and writes normals.
            if (normals) {
                vertex.insert(vertex.find('\n') + 1, "#define OPENRAC_DEPTH_NORMALS 1\n");
                fragment.insert(fragment.find('\n') + 1, renderer::shaders::shading_normal_glsl);
                fragment.insert(fragment.find('\n') + 1, "#define OPENRAC_DEPTH_NORMALS 1\n");
            }

            // Solid geometry skips the alpha test in both stages.
            if (solid) {
                vertex.insert(vertex.find('\n') + 1, "#define OPENRAC_DEPTH_SOLID 1\n");
                fragment.insert(fragment.find('\n') + 1, "#define OPENRAC_DEPTH_SOLID 1\n");
            }

            // A failed build leaves no half-made set behind.
            if (!programs[solid].build(
                    std::string(normals ? "rigid surface prepass " : "rigid depth prepass ")
                        + (solid ? "solid" : "alpha"),
                    vertex,
                    fragment,
                    error,
                    renderer::gpu::ProgramUse::Enhanced
                )) {
                release_rigid_depth_programs();
                return false;
            }
        }
    }

    return true;
}
}  // namespace openrac::scene
