// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What LevelScene gives back when a level goes: its textures, buffers, lists and shaders.

#include "polaris/backends/vulkan/vk.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"

namespace openrac::scene {

using namespace render_detail;

void LevelScene::release_textures(renderer::TexturePool& textures) {
    // Each swapped image gets its own texture back, so the loop below frees that one too.
    for (const TextureSwap& swap : m_swaps) {
        if (swap.image >= 0 && static_cast<std::size_t>(swap.image) < m_textures.size()) {
            m_textures[static_cast<std::size_t>(swap.image)] = swap.own;
        }
    }

    // An image that failed to load shares m_white, and remove() ignores a handle freed already.
    for (const renderer::TextureHandle texture : m_textures) {
        textures.remove(texture);
    }

    textures.remove(m_white);
    m_textures.clear();
    m_motion_opaque_images.clear();
    m_swaps = {};
    m_white = 0;
}

void LevelScene::release() {
    m_point_emitters.clear();
    m_culling_lines.reset();
    m_culling_lines_failed = false;
    // The registered static instances go with the level (once the frames reading them retire).
    vk::gpu_release_instances();
    m_motion_records.release();
    m_motion_records_ready = false;
    m_motion_words.data().clear();
    m_motion_batches.clear();
    m_motion_ranges.clear();
    m_motion_groups.clear();

    release_sun_shadows();
    release_shadow_lists();
    release_groups();
    release_level_buffers();
    release_colour_shaders();
    release_culling();
}

// Frees the sun's maps, the shadow atlas and their shaders.
void LevelScene::release_sun_shadows() {
    // Free the sun's cascade shadow maps.
    for (auto& map : m_sun_maps) {
        release_target(map);
    }

    m_sun_enabled = m_sun_ready = false;
    m_drawn_cascades = {};
    m_near_shadow_state.clear();
    m_shadow_caster_scratch.clear();
    m_far_shadow_states = {};
    m_near_shadow_state_valid = false;
    m_kept_cascades = 0;
    m_shadow_compact.inputs.release();
    m_shadow_compact.instances.release();
    m_shadow_compact = {};

    // Free each chunk's compacted shadow instances.
    for (DrawGroup& compact : m_chunk_shadow_compact) {
        compact.inputs.release();
        compact.instances.release();
    }

    m_chunk_shadow_compact.clear();
    m_shadow_survivors.clear();
    m_sun_culling = {};
    release_target(m_hero_map);
    m_hero_depth.release();
    m_shadow_solid.release();
    m_atlas_depth.release();
    m_atlas_solid.release();

    // Free the dry shadow shaders, for the sun maps and for the atlas.
    for (auto* shaders : {&m_dry_shadow, &m_dry_atlas}) {
        // Each set holds one shader per variant.
        for (auto& shader : *shaders) {
            shader.release();
        }
    }

    release_target(m_shadow_atlas);
    m_shadow_atlas_active = false;
    release_target(m_static_shadow);
    m_static_keys = {};
    m_far_terrain_cache = {};
}

// Empties the shadow draw lists and the hero's shadow state.
void LevelScene::release_shadow_lists() {
    release_scrolling_shadows();
    m_moby_layout.valid = false;
    m_folded_moby_source.clear();

    // The shadow draw lists hold the old level's groups; empty them.
    for (auto& bucket : m_shadow_draws) {
        bucket.clear();
    }

    m_shadow_solid_primitives.clear();
    m_moby_vertex_alpha.clear();
    m_static_shadow_ranges.clear();
    m_static_shadow_coverage.clear();
    m_prepass_coverage.clear();
    m_shadow_geometry.clear();
    m_hero_enabled = m_hero_ready = false;
    m_hero_logged_airborne.reset();
    m_hero_transition = {};
    m_hero_centre.reset();
    m_gravity_centre.reset();
    m_wetness_hero.reset();
}

// Frees the lighting, the depth programs, the palette and every group's buffers.
void LevelScene::release_groups() {
    // Only registered lighting has GPU objects to free.
    if (m_lighting) {
        m_lighting->release();
    }

    release_rigid_depth_programs();
    m_surface_depth.release();
    m_surface_depth_solid.release();
    m_early_capable = false;

    m_palette.release();
    m_palette_rows = 0;

    // Free the GPU objects of every group, drawn or idle, in every layer.
    for (auto* all : {&m_groups, &m_idle}) {
        // Each layer's list of groups.
        for (auto& groups : *all) {
            // A group owns its instance buffers and vertex arrays for the full, camera-culled and
            // PVS-culled draws.
            for (DrawGroup& g : groups) {
                g.inputs.release();
                g.instances.release();
                g.camera_inputs.release();
                g.camera_instances.release();
                g.pvs_inputs.release();
                g.pvs_instances.release();
            }

            groups.clear();
        }
    }
}

// Frees the level's vertex, index and model chunk buffers and its light colours.
void LevelScene::release_level_buffers() {
    m_terrain_morph_records.release();
    m_terrain_morph_count = 0;
    m_tie_morph_records.release();
    m_tie_morph_count = 0;

    // Without the packed positions the position stream is off.
    if (m_positions.id() != 0) {
        m_position_stream = false;
    }

    m_vertices.release();
    m_positions.release();
    m_indices.release();
    m_index_buffer_words = 0;

    // Free the buffers of each chunk of models loaded after the level.
    for (ChunkBuffers& chunk : m_chunks) {
        chunk.vertices.release();
        chunk.positions.release();
        chunk.indices.release();
    }

    m_chunks.clear();
    m_model_chunk.clear();
    m_known = {};

    m_lights.release();
    m_light_texels.clear();
    m_light_dirty.clear();
}

// Frees the colour, coverage and depth shaders.
void LevelScene::release_colour_shaders() {
    m_mesh.release();
    m_probe_fallback.release();
    m_probe_fallback_solid.release();

    // Free the forms for the game's own light.
    for (auto& shader : m_game_light) {
        shader.release();
    }

    m_static_translucent.release();
    m_static_translucent_full.release();
    m_static_translucent_early.release();
    m_colour_opaque.release();
    m_early_colour_opaque.release();

    // Free the specialised colour shaders.
    for (auto& shader : m_colour_specialised) {
        shader.release();
    }

    // Free the early specialised colour shaders.
    for (auto& shader : m_early_colour_specialised) {
        shader.release();
    }

    m_early_mesh.release();
    m_coverage.release();
    m_mesh_fast.release();
    m_coverage_solid.release();
    m_early_solid.release();
    m_solid.release();
    m_depth.release();
    m_depth_solid.release();
}

// Empties the culling state, the PVS models, the repaired windings and the scenery.
void LevelScene::release_culling() {
    m_camera_survivors.clear();
    m_camera_culling = {};
    m_pvs = {};
    m_camera_visibility = {};

    // Free each model's PVS-culled index buffer.
    for (auto& model : m_pvs_models) {
        model.indices.release();
    }

    m_pvs_models.clear();
    m_terrain_far.clear();
    m_terrain_lods.clear();
    m_terrain_lod_active = false;
    m_terrain_lod_revision = 0;
    m_terrain_chunk = -1;
    m_cpu_indices.clear();

    // Free the buffers of the repaired winding copies.
    for (auto& repair : m_repaired_winding) {
        repair.buffer.release();
    }

    m_repaired_winding.clear();
    // Nothing to choose from until the next level (choose_scenery).
    m_scenery = {};
    m_moved = {};
    m_moved_count = 0;
    m_sway = {};
    m_swaying = 0;
    m_shrub_draws.clear();
    m_shrub_billboards.clear();
    m_shrub_colours.clear();
    m_shrub_lod_shapes.clear();
    m_animated_base.clear();
    m_spins.clear();
    m_sky.release();
}

}  // namespace openrac::scene
