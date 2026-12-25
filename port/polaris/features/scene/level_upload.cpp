// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The level's upload (LevelScene): its vertices, indices, light colours, textures and shaders, the
// copies made for glow, sorting and shadows, and the models added while the level runs.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <limits>
#include <unordered_map>

#include "common/log.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/level_layer_internal.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"
#include "polaris/features/scene/shader_recipes.h"
#include "scene_shaders.h"

namespace openrac::scene {

using namespace render_detail;

namespace {

// Makes the GPU textures of `handles` that have none yet (TexturePool::prepare). On Vulkan their
// texels go through one staging buffer, waited on each time it fills: through the frame's ring,
// a level's pack pictures would all be staged at once (gigabytes for a big pack).
renderer::PreparedTextures prepare_textures(
    renderer::TexturePool& textures, const std::vector<renderer::TextureHandle>& handles
) {
    vk::BulkTextureUpload staging(textures.prepare_bytes(handles));
    const renderer::PreparedTextures made = textures.prepare(handles);

    staging.finish();

    return made;
}

// Whether vertex `absolute` of `level` is a glow vertex, drawn by the mobys' glow pass.
bool glow_vertex(const LevelData& level, std::size_t absolute) {
    return is_glow_slot(level.vertices[absolute].light_slot);
}

// Whether the normals of the triangle `a`, `b`, `c` point away from each other and, between them,
// pass through the plane of its face `face`, where the lighting flips.
bool normals_cross_face(const Vertex& a, const Vertex& b, const Vertex& c, const Vec3& face) {
    const Vec3 na = std::to_array(a.normal);
    const Vec3 nb = std::to_array(b.normal);
    const Vec3 nc = std::to_array(c.normal);

    // They all point the same way, or the face has no area.
    if (std::min({renderer::dot(na, nb), renderer::dot(nb, nc), renderer::dot(nc, na)}) >= 0.0f
        || renderer::dot(face, face) == 0.0f) {
        return false;
    }

    const Vec3 plane = renderer::normalize(face);
    const auto [low, high] =
        std::minmax({renderer::dot(plane, na), renderer::dot(plane, nb), renderer::dot(plane, nc)});

    // orient_shading_normal's tolerance for normals that nearly lie in the plane.
    return low < 0.1f && high > -0.1f;
}

// The terrain's vertices whose normals flip the lighting across a flat wall, each with the sum of
// its faces' normals by area, to use in their place.
std::unordered_map<std::uint32_t, Vec3> terrain_normal_repairs(const LevelData& level) {
    std::unordered_map<std::uint32_t, Vec3> repairs;

    // Adds the face of the triangle `corners` to its vertices, when their normals need it.
    const auto repair = [&](std::span<const std::uint32_t> corners) {
        const Vertex& a = level.vertices[corners[0]];
        const Vertex& b = level.vertices[corners[1]];
        const Vertex& c = level.vertices[corners[2]];

        const auto from_a = [&](const Vertex& v) {
            return Vec3{
                v.position[0] - a.position[0],
                v.position[1] - a.position[1],
                v.position[2] - a.position[2],
            };
        };

        const Vec3 face = renderer::cross(from_a(b), from_a(c));

        if (!normals_cross_face(a, b, c, face)) {
            return;
        }

        // A face wound the other way counts on the side of the ones before it.
        for (const std::uint32_t index : corners) {
            Vec3& sum = repairs[index];
            const float sign = renderer::dot(sum, face) < 0.0f ? -1.0f : 1.0f;

            for (std::size_t axis = 0; axis < 3; ++axis) {
                sum[axis] += sign * face[axis];
            }
        }
    };

    // Every triangle of the terrain.
    for (const auto& instance : level.instances[static_cast<std::size_t>(Layer::Terrain)]) {
        for (const Primitive& primitive : level.models[instance.model].primitives) {
            const auto indices =
                std::span(level.indices).subspan(primitive.first_index, primitive.index_count);

            for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
                repair(indices.subspan(i, 3));
            }
        }
    }

    return repairs;
}

// Whether every primitive of `level`'s models from `first` on has its indices and material in the
// level, and indices only from `first_vertex` on; when not, `error` says which model fails.
bool loaded_models_valid(
    const LevelData& level, std::size_t first, std::size_t first_vertex, std::string& error
) {
    // Check every primitive of the new models.
    for (std::size_t m = first; m < level.models.size(); ++m) {
        // Every primitive of the model is checked.
        for (const Primitive& p : level.models[m].primitives) {
            const std::size_t end = static_cast<std::size_t>(p.first_index) + p.index_count;

            // A primitive's indices and material must lie in the level.
            if (end > level.indices.size() || p.material < 0
                || static_cast<std::size_t>(p.material) >= level.materials.size()) {
                error = std::format("model {} has a primitive that is out of range", m);
                return false;
            }

            const auto outside = [&](std::uint32_t index) {
                return index < first_vertex || index >= level.vertices.size();
            };

            // An index before the new vertices, or past the last, fails the load.
            if (std::any_of(
                    level.indices.begin() + p.first_index,
                    level.indices.begin() + static_cast<std::ptrdiff_t>(end),
                    outside
                )) {
                error = std::format("model {} has an index outside its own vertices", m);
                return false;
            }
        }
    }

    return true;
}

// Renumbers the primitives of `added`, models of `level`, into `indices`, the chunk's own
// numbering from `first_vertex`, in the order the primitives come; each primitive notes whether
// it has a glow vertex.
void renumber_loaded_models(
    const LevelData& level,
    std::size_t first_vertex,
    std::vector<Model>& added,
    std::vector<std::uint32_t>& indices
) {
    // Renumber the new models' indices into the chunk's own numbering.
    for (Model& model : added) {
        // Each primitive notes whether it has a glow vertex, then has its indices copied.
        for (Primitive& p : model.primitives) {
            const std::size_t end = static_cast<std::size_t>(p.first_index) + p.index_count;

            p.glow_vertices = std::any_of(
                level.indices.begin() + p.first_index,
                level.indices.begin() + static_cast<std::ptrdiff_t>(end),
                [&level](std::size_t absolute) { return glow_vertex(level, absolute); }
            );
            p.first_index = static_cast<std::uint32_t>(indices.size());

            // Copy the primitive's indices, made relative to the chunk's first vertex.
            for (std::size_t i = end - p.index_count; i < end; ++i) {
                indices.push_back(static_cast<std::uint32_t>(level.indices[i] - first_vertex));
            }
        }
    }
}

// Copies the triangles of `p` that have a glow vertex after the rest of `indices`, as upload
// does, for the mobys' glow pass; none when every triangle glows (the primitive's own serve).
void copy_glow_triangles(
    const LevelData& level,
    std::size_t first_vertex,
    Primitive& p,
    std::vector<std::uint32_t>& indices
) {
    const std::size_t end = static_cast<std::size_t>(p.first_index) + p.index_count;
    const auto glow_first = static_cast<std::uint32_t>(indices.size());

    const auto glows = [&](std::uint32_t v) {
        return glow_vertex(level, first_vertex + v);
    };

    // Copy each triangle that has a glow vertex.
    for (std::size_t t = p.first_index; t < end; t += 3) {
        const std::array<std::uint32_t, 3> triangle{indices[t], indices[t + 1], indices[t + 2]};

        // A triangle with no glow vertex is discarded whole by the glow pass, so it is not copied.
        if (std::any_of(triangle.begin(), triangle.end(), glows)) {
            indices.insert(indices.end(), triangle.begin(), triangle.end());
        }
    }

    const auto count = static_cast<std::uint32_t>(indices.size()) - glow_first;

    // When every triangle glows, the copies are dropped.
    if (count == p.index_count) {
        indices.resize(glow_first);  // every triangle glows: the primitive's own serve
        return;
    }

    p.glow_first = glow_first;
    p.glow_count = count;
}

// The three position floats of each vertex of `level` from `first_vertex` on, packed.
std::vector<float> packed_positions(const LevelData& level, std::size_t first_vertex) {
    std::vector<float> positions;

    positions.reserve((level.vertices.size() - first_vertex) * 3);

    // Pack each new vertex's three position floats.
    for (std::size_t v = first_vertex; v < level.vertices.size(); ++v) {
        positions.insert(
            positions.end(),
            std::begin(level.vertices[v].position),
            std::end(level.vertices[v].position)
        );
    }

    return positions;
}

// Whether each of `primitives` is solid for shadows: its indices lie in `indices` (from
// `first_vertex` of `level`) and every vertex's alpha is finite and at least 0.5.
std::vector<bool> solid_primitives(
    const std::vector<Primitive>& primitives,
    const LevelData& level,
    const std::vector<std::uint32_t>& indices,
    std::size_t first_vertex
) {
    std::vector<bool> solids;

    // A primitive is solid for shadows when every vertex's alpha is finite and at least 0.5.
    for (const Primitive& p : primitives) {
        bool solid = std::size_t(p.first_index) + p.index_count <= indices.size();

        // Stop at the first vertex that fails.
        for (std::size_t i = p.first_index; solid && i < std::size_t(p.first_index) + p.index_count;
             ++i) {
            const Vertex& vertex = level.vertices[first_vertex + indices[i]];

            solid = std::isfinite(vertex.colour[3]) && vertex.colour[3] >= 0.5f;
        }

        solids.push_back(solid);
    }

    return solids;
}

// The static passes of `primitives` with `materials`: 1 for a solid material, 2 for a cutout one;
// metal adds none.
std::uint8_t static_passes(
    const std::vector<Primitive>& primitives, const std::vector<Material>& materials
) {
    std::uint8_t prepass = 0;

    // Record the model's static passes: 1 for a solid material, 2 for a cutout one; metal adds
    // none.
    for (const Primitive& p : primitives) {
        const Material& material = materials[static_cast<std::size_t>(p.material)];

        // A primitive that draws something and is not metal adds its material's pass.
        if (p.index_count && !material.metal) {
            prepass |= material.cutout ? 2u : 1u;
        }
    }

    return prepass;
}

// Whether vertex `i` of `level` is a glow packet's vertex (light slot -2, mesh.vert); an index past
// the vertices counts as one, so that a broken primitive is still drawn.
bool level_glow_vertex(const LevelData& level, std::uint32_t i) {
    return i >= level.vertices.size() || is_glow_slot(level.vertices[i].light_slot);
}

// Copies each triangle of `p`, a primitive of `level` with a glow vertex, that has a glow vertex
// after the rest of `indices`; none when every triangle glows (the primitive's own indices serve).
void copy_level_glow_triangles(
    const LevelData& level, Primitive& p, std::vector<std::uint32_t>& indices
) {
    const std::size_t end = static_cast<std::size_t>(p.first_index) + p.index_count;
    const auto first = static_cast<std::uint32_t>(indices.size());

    const auto glows = [&level](std::uint32_t i) {
        return level_glow_vertex(level, i);
    };

    // Copy each triangle that has a glow vertex.
    for (std::size_t t = p.first_index; t < end; t += 3) {
        const auto triangle = level.indices.begin() + static_cast<std::ptrdiff_t>(t);

        // A triangle with no glow vertex is discarded whole by the glow pass, so it is not copied.
        if (std::any_of(triangle, triangle + 3, glows)) {
            indices.insert(indices.end(), triangle, triangle + 3);
        }
    }

    const auto count = static_cast<std::uint32_t>(indices.size()) - first;

    // Every triangle glows: the primitive's own indices serve.
    if (count == p.index_count) {
        indices.resize(first);
        return;
    }

    p.glow_first = first;
    p.glow_count = count;
}

// Finds models where the entire skin is exactly one joint. Reject mixed rigid/skinned meshes
// and chrome, whose shine distance intentionally uses the original model origin.
int model_single_joint(
    const Model& model,
    std::span<const std::uint32_t> indices,
    std::span<const Vertex> vertices,
    std::span<const Material> materials
) {
    if (!model.name.starts_with("moby_") || model.joints == 0) {
        return -1;
    }

    int common = -1;

    for (const auto& primitive : model.primitives) {
        if (primitive.material < 0 || std::size_t(primitive.material) >= materials.size()
            || materials[primitive.material].metal
            || std::size_t(primitive.first_index) + primitive.index_count > indices.size()) {
            return -1;
        }

        for (const auto index : indices.subspan(primitive.first_index, primitive.index_count)) {
            if (index >= vertices.size()) {
                return -1;
            }

            const auto& vertex = vertices[index];

            if (vertex.weights[0] != 1.f || vertex.weights[1] != 0.f || vertex.weights[2] != 0.f
                || vertex.weights[3] != 0.f) {
                return -1;
            }

            const int joint = vertex.joints[0];

            if (common >= 0 && common != joint) {
                return -1;
            }

            common = joint;
        }
    }

    return common;
}

// Include one because a glow packet can replace its authored vertex alpha with one.
std::array<float, 2> moby_vertex_alpha(
    const Model& model, std::span<const std::uint32_t> indices, std::span<const Vertex> vertices
) {
    constexpr std::array unknown{0.f, std::numeric_limits<float>::infinity()};

    if (!model.name.starts_with("moby_")) {
        return unknown;
    }

    std::array bounds{1.f, 1.f};

    for (const auto& primitive : model.primitives) {
        const auto end = std::size_t(primitive.first_index) + primitive.index_count;

        if (end > indices.size()) {
            return unknown;
        }

        for (std::size_t i = primitive.first_index; i < end; ++i) {
            const auto vertex = indices[i];

            if (vertex >= vertices.size()) {
                return unknown;
            }

            const float alpha = vertices[vertex].colour[3];

            if (!std::isfinite(alpha) || alpha < 0.f) {
                return unknown;
            }

            bounds[0] = std::min(bounds[0], alpha);
            bounds[1] = std::max(bounds[1], alpha);
        }
    }

    return bounds;
}

// Copies the glow triangles of the `added` models' primitives after the rest of `indices`, as
// upload does; their vertices are numbered from `first_vertex`.
void copy_loaded_glow_triangles(
    const LevelData& level,
    std::size_t first_vertex,
    std::vector<Model>& added,
    std::vector<std::uint32_t>& indices
) {
    // Copy the glow triangles of the new primitives after the rest, as upload does.
    for (Model& model : added) {
        // Primitives without a glow vertex, or not whole triangles, need no copy.
        for (Primitive& p : model.primitives) {
            // Only a primitive of whole triangles with a glow vertex gets its glow triangles.
            if (p.glow_vertices && p.index_count % 3 == 0) {
                copy_glow_triangles(level, first_vertex, p, indices);
            }
        }
    }
}

}  // namespace

// ---- Scene upload ----

void LevelScene::take_pictures(LevelData& level) {
    m_taken_pictures = std::exchange(level.image_pictures, {});
}

void LevelScene::add_textures(
    const LevelData& level, std::size_t first_image, renderer::TexturePool& textures
) {
    // The cutout materials' moby textures (the hologram's lettering, fences, foliage) with one
    // level, bilinear: the GS samples moby textures without mip levels (TEX1 MXL 0), and a mipmap
    // chain averages a cutout's alpha away at a distance (thin, broken letters).
    std::vector<bool> cutout_moby(level.images.size(), false);

    // A cutout material whose image is a moby texture marks that image.
    for (const Material& m : level.materials) {
        // Only cutout materials with a valid image from the moby texture folder count.
        if (m.cutout && m.image >= 0 && static_cast<std::size_t>(m.image) < level.images.size()
            && level.image_paths[static_cast<std::size_t>(m.image)].find("/textures/moby_")
                   != std::string::npos) {
            cutout_moby[static_cast<std::size_t>(m.image)] = true;
        }
    }

    // Taken pictures go one by one below; else the level keeps its own.
    std::vector<renderer::pcsx2_pack::Picture> taken = std::exchange(m_taken_pictures, {});
    const auto& pictures = taken.empty() ? level.image_pictures : taken;

    // Each new image becomes a texture, or white when it has no pixels.
    for (std::size_t i = first_image; i < level.images.size(); ++i) {
        const auto& pixels = level.images[i].pixels;

        // Original images and their immutable ASTC blocks are safe; animated or externally
        // replaced coverage may change without rebuilding the scene's static groups.
        const bool pictured = i < pictures.size() && pictures[i];

        m_near_shadow_sources_static &=
            !(i < level.image_animations.size() && level.image_animations[i])
            && !(i < level.image_blocks.size() && level.image_blocks[i]) && !pictured;
        bool opaque = !(i < level.image_animations.size() && level.image_animations[i])
                      && !(i < level.image_blocks.size() && level.image_blocks[i]) && !pictured;

        for (std::size_t a = 3; opaque && a < pixels.size(); a += 4) {
            opaque = pixels[a] == 255;
        }

        m_motion_opaque_images.push_back(opaque);
        m_textures.push_back(
            level.images[i].width > 0 ? textures.add(
                                            level.images[i],
                                            renderer::AlphaScale::Full,
                                            level.image_paths[i],
                                            !cutout_moby[i],
                                            cutout_moby[i]
                                        )
                                      : m_white
        );

        // A texture pack's animated replacement draws its frames by the game's tick.
        if (i < level.image_animations.size() && level.image_animations[i] != nullptr
            && level.images[i].width > 0) {
            textures.animate(m_textures.back(), level.image_animations[i]);
        }

        // A PCSX2 pack's picture is drawn by the GPU, from its blocks when it has them; the pool
        // keeps the original texels.
        if (pictured && level.images[i].width > 0) {
            textures.set_level_picture(m_textures.back(), pictures[i]);
        }

        // A texture pack KTX2's picture is kept on the GPU in blocks.
        if (i < level.image_blocks.size() && level.image_blocks[i] != nullptr
            && level.images[i].width > 0) {
            textures.set_blocks(m_textures.back(), level.image_blocks[i]);
        } else if (i < level.original_image_blocks.size() && level.original_image_blocks[i]) {
            textures.set_blocks(m_textures.back(), level.original_image_blocks[i]);
        }
    }
}

namespace {

// Cache-local triangle order, without changing vertex IDs, winding or provoking vertices.
std::vector<std::uint32_t> reorder_moby_triangles(std::span<const std::uint32_t> indices) {
    constexpr std::size_t cache_size = 16;

    using Triangle = std::array<std::uint32_t, 3>;
    const std::size_t count = indices.size() / 3;

    if (count < cache_size) {
        return {};
    }

    std::vector<Triangle> triangles(count);
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> adjacency;

    for (std::size_t i = 0; i < count; ++i) {
        std::copy_n(indices.begin() + i * 3, 3, triangles[i].begin());

        for (auto vertex : triangles[i]) {
            adjacency[vertex].push_back(i);
        }
    }

    std::vector<bool> emitted(count);
    std::vector<std::uint32_t> cache;

    cache.reserve(cache_size + 1);
    auto touch = [&](std::uint32_t vertex) {
        const auto found = std::ranges::find(cache, vertex);
        const bool miss = found == cache.end();

        if (!miss) {
            cache.erase(found);
        }

        cache.insert(cache.begin(), vertex);

        if (cache.size() > cache_size) {
            cache.pop_back();
        }

        return miss;
    };
    std::size_t old_misses = 0;

    for (const auto vertex : indices) {
        old_misses += touch(vertex);
    }

    cache.clear();
    std::vector<std::uint32_t> ordered;

    ordered.reserve(indices.size());
    std::size_t first = 0;
    std::size_t new_misses = 0;

    for (std::size_t i = 0; i < count; ++i) {
        std::size_t best = count;
        int best_hits = -1;
        std::size_t best_degree = 0;

        for (const auto cached : cache) {
            for (const auto triangle : adjacency[cached]) {
                if (emitted[triangle]) {
                    continue;
                }

                int hits = 0;
                std::size_t degree = 0;

                for (const auto vertex : triangles[triangle]) {
                    hits += std::ranges::find(cache, vertex) != cache.end();
                    degree += adjacency[vertex].size();
                }

                if (hits > best_hits
                    || (hits == best_hits
                        && (degree < best_degree || (degree == best_degree && triangle < best)))) {
                    best = triangle;
                    best_hits = hits;
                    best_degree = degree;
                }
            }
        }

        if (best == count) {
            while (emitted[first]) {
                ++first;
            }

            best = first;
        }

        emitted[best] = true;

        for (const auto vertex : triangles[best]) {
            new_misses += touch(vertex);
            ordered.push_back(vertex);
        }
    }

    if (new_misses >= old_misses) {
        return {};
    }

    return ordered;
}

}  // namespace

bool LevelScene::upload(
    const LevelData& level, renderer::TexturePool& textures, std::string& error
) {
    // A scene shader that cannot be built stops the upload with `error` set.
    if (!build_scene_shaders(error)) {
        return false;
    }

    keep_scenery(level);
    prepare_shrub_colours(level);
    mark_glow_primitives(level);
    keep_level_lights(level);
    add_level_textures(level, textures);
    m_pvs = level.pvs;
    m_camera_visibility = {};
    // The static layers' models again, their primitives in material order, for the opaque pass:
    // the level's terrain is one model of a primitive per fragment and material, two thousand
    // draws in a frame, and in material order a material's fragments are one run of indices,
    // one draw (draw_layer joins them). Depth decides what is in front in that pass, so the order
    // does not change the picture; the blended passes keep the stored order.
    std::vector<std::uint32_t> indices = level.indices;

    if (renderer::enhanced_rendering_available()) {
        // Keep original triangle order for effects and all transparent draws.
        for (auto& model : m_models) {
            if (!model.name.starts_with("moby_")) {
                continue;
            }

            for (auto& primitive : model.primitives) {
                if (primitive.material < 0
                    || std::size_t(primitive.material) >= m_materials.size()) {
                    continue;
                }

                const auto& material = m_materials[primitive.material];

                const bool opaque = material.image < 0
                                    || (std::size_t(material.image) < m_motion_opaque_images.size()
                                        && m_motion_opaque_images[material.image]);

                if (!opaque || material.blend || material.cutout || material.metal
                    || material.colour[3] != 1.0f || primitive.glow_vertices
                    || primitive.index_count % 3 != 0
                    || std::size_t(primitive.first_index) + primitive.index_count
                           > indices.size()) {
                    continue;
                }

                auto ordered = reorder_moby_triangles(
                    std::span(indices).subspan(primitive.first_index, primitive.index_count)
                );

                if (!ordered.empty()) {
                    primitive.opaque_first = static_cast<std::uint32_t>(indices.size());
                    indices.insert(indices.end(), ordered.begin(), ordered.end());
                }
            }
        }
    }

    prepare_tie_lods(level, indices);
    prepare_classic_materials();
    add_sorted_copies(level, indices);
    prepare_terrain_lods(level, indices);
    add_glow_copies(level, indices);
    mark_solid_primitives(level, indices);
    prepare_static_shadow_ranges();
    prepare_static_shadow_geometry(level, indices);
    upload_level_buffers(level, indices);
    upload_light_colours(level);
    finish_upload(level, textures);

    return true;
}

// Builds every scene shader from its recipe; false, with `error` set, when one fails.
bool LevelScene::build_scene_shaders(std::string& error) {
    SceneShaderInputs recipe_input;

    recipe_input.vertex = deformation_vertex(shaders::mesh_vert);
    recipe_input.fragment =
        m_lighting ? m_lighting->mesh_fragment(shaders::mesh_frag) : shaders::mesh_frag;
    recipe_input.depth_vertex = deformation_vertex(shaders::mesh_depth_vert);
    recipe_input.lighting = m_lighting != nullptr;
    recipe_input.enhanced = renderer::enhanced_rendering_available();
    recipe_input.bake_probe_modes = recipe_input.enhanced && recipe_input.lighting;

    // The forms for the game's own light alone go with the baked probe modes.
    if (recipe_input.bake_probe_modes) {
        recipe_input.game_vertex = m_lighting->game_light_vertex(shaders::mesh_vert);
        recipe_input.game_fragment = m_lighting->game_light_fragment(shaders::mesh_frag);
    }

    m_early_capable = recipe_input.early = m_lighting && m_lighting->early_supported();

    // The early fragment shader is built only when the lighting supports the early pass.
    if (m_early_capable) {
        recipe_input.early_fragment = m_lighting->early_fragment(shaders::mesh_frag);
    }

    recipe_input.materials = vk::gpu_materials_active();
    const auto destinations = shader_destinations();

    // Every scene shader is built from its recipe into its slot; a failure stops the upload with
    // `error` set.
    if (!scene_shader_recipes(
            recipe_input,
            [&](unsigned slot,
                std::string_view name,
                const std::string& vertex,
                const std::string& fragment,
                std::string& why) {
                // Without the forms for the game's own light, Classic draws with all of them.
                const bool always = !recipe_input.bake_probe_modes || classic_shader_slot(slot);

                return destinations[slot]->build(
                    name,
                    vertex,
                    fragment,
                    why,
                    always ? renderer::gpu::ProgramUse::Always : renderer::gpu::ProgramUse::Enhanced
                );
            },
            error
        )) {
        return false;
    }

    // The rigid prepass programs need enhanced rendering.
    if (renderer::enhanced_rendering_available()) {
        std::string rigid_error;

        // Without the rigid programs the level still loads; only a warning is logged.
        if (!make_rigid_depth_programs(rigid_error)) {
            log::warn("rigid prepass variants unavailable: {}", rigid_error);
        }
    }

    return true;
}

// The scene shaders, in the order of their recipes' slots (scene_shader_recipes).
std::array<renderer::Shader*, kSceneShaderSlots> LevelScene::shader_destinations() {
    return {
        &m_mesh,
        &m_solid,
        &m_sky,
        &m_mesh_fast,
        &m_coverage,
        &m_coverage_solid,
        &m_early_mesh,
        &m_early_solid,
        &m_colour_opaque,
        &m_early_colour_opaque,
        &m_colour_specialised[0],
        &m_colour_specialised[1],
        &m_colour_specialised[2],
        &m_early_colour_specialised[0],
        &m_early_colour_specialised[1],
        &m_early_colour_specialised[2],
        &m_static_translucent,
        &m_static_translucent_full,
        &m_static_translucent_early,
        &m_depth,
        &m_depth_solid,
        &m_surface_depth,
        &m_surface_depth_solid,
        &m_probe_fallback,
        &m_probe_fallback_solid,
        &m_game_light[0],
        &m_game_light[1],
        &m_game_light[2],
        &m_game_light[3],
        &m_game_light[4],
        &m_game_light[5],
        &m_game_light[6],
        &m_game_light[7],
    };
}

// The form of `full` for the game's own light alone, or `full` when it has none.
const renderer::Shader* LevelScene::game_light_shader(const renderer::Shader* full) const {
    // The shaders of kGameLightSlots' source slots, in its order.
    const std::array<const renderer::Shader*, kGameLightSlots.size()> sources = {
        &m_mesh_fast,
        &m_colour_opaque,
        &m_colour_specialised[0],
        &m_colour_specialised[1],
        &m_colour_specialised[2],
        &m_static_translucent,
        &m_probe_fallback,
        &m_probe_fallback_solid,
    };

    // The form of the source that matches, once it is built.
    for (std::size_t i = 0; i < sources.size(); ++i) {
        // A match with a built form.
        if (sources[i] == full && m_game_light[i].id()) {
            return &m_game_light[i];
        }
    }

    return full;
}

// Keeps the level's models, animated scenery and spins, and the scenery layers' instances.
void LevelScene::keep_scenery(const LevelData& level) {
    m_models = level.models;
    m_moby_lod_history.clear();
    m_animated_base = level.instances[static_cast<std::size_t>(Layer::Animated)];
    m_spins = level.spins;

    // Each scenery layer keeps its loaded instances and the draw distances that choose among them.
    for (std::size_t k = 0; k < m_scenery.size(); ++k) {
        Scenery& scenery = m_scenery[k];
        const auto layer = static_cast<std::size_t>(kSceneryLayers[k]);
        const auto& distances = level.draw_distances[layer];
        const bool sized = distances.size() == level.instances[layer].size();
        const bool chosen = sized && !distances.empty();

        // The instances as loaded are kept for every level: the game may move some
        // (move_scenery); only a layer with distances is chosen by them (choose_scenery).
        scenery.source = level.instances[layer];
        scenery.distances = chosen ? distances : std::vector<float>{};
        scenery.centres.clear();

        // An instance's centre is its model's bounds centre, or its position when its model is
        // missing.
        for (const Instance& instance : scenery.source) {
            scenery.centres.push_back(
                instance.model < level.models.size()
                    ? bounds_centre(level.models[instance.model], instance.matrix)
                    : Vec3{instance.matrix[12], instance.matrix[13], instance.matrix[14]}
            );
        }

        scenery.drawn.clear();
        scenery.render_models.clear();
        m_moved[k] = {};
    }

    m_sway = {};
    m_swaying = 0;
}

// Keeps the shrubs' billboards and their colours.
void LevelScene::prepare_shrub_colours(const LevelData& level) {
    m_mod_hidden_ties.clear();
    // The shrubs' billboards and, for those that have one, their colour: their 24 lit colours'
    // average, channel by channel, truncated (LightShrubs' word at the instance's +0x1C).
    const auto& shrubs = level.instances[static_cast<std::size_t>(Layer::Shrubs)];

    m_shrub_draws.clear();
    m_shrub_billboards = level.shrub_billboards.size() == shrubs.size() ? level.shrub_billboards
                                                                        : std::vector<int>{};
    m_shrub_colours.assign(m_shrub_billboards.size(), {1.0f, 1.0f, 1.0f, 1.0f});
    prepare_shrub_lod_shapes(level);

    // Each shrub with a billboard takes the average of its 24 lit colours as its colour.
    for (std::size_t i = 0; i < m_shrub_billboards.size(); ++i) {
        const int first = shrubs[i].lights;

        // A shrub without a billboard, or whose 24 colours run past the level's light colours,
        // stays white.
        if (m_shrub_billboards[i] < 0 || first < 0
            || static_cast<std::size_t>(first) + 24 > level.light_colours.size()) {
            continue;
        }

        std::array<std::uint32_t, 3> sum{};

        // Add up the shrub's 24 colour words.
        for (int c = 0; c < 24; ++c) {
            const std::uint32_t word =
                level.light_colours[static_cast<std::size_t>(first) + static_cast<std::size_t>(c)];

            // A word holds red, green and blue in its low three bytes.
            for (int channel = 0; channel < 3; ++channel) {
                sum[static_cast<std::size_t>(channel)] += (word >> (8 * channel)) & 0xFF;
            }
        }

        // Each channel's sum becomes its truncated average, over 128.
        for (std::size_t channel = 0; channel < 3; ++channel) {
            // NOLINTNEXTLINE(bugprone-integer-division): the game's truncated average, on purpose
            m_shrub_colours[i][channel] = static_cast<float>(sum[channel] / 24) / 128.0f;
        }
    }
}

// Marks the primitives that have a glow vertex.
void LevelScene::mark_glow_primitives(const LevelData& level) {
    // The primitives without a glow packet's vertex, which the mobys' glow pass would draw only to
    // discard every fragment (mesh.frag: v_glow != glow_pass): left out of it (draw_layer).
    for (Model& model : m_models) {
        // Every primitive of the model is checked for a glow vertex.
        for (Primitive& p : model.primitives) {
            // A primitive whose indices run past the level's is kept as drawn.
            if (static_cast<std::size_t>(p.first_index) + p.index_count > level.indices.size()) {
                continue;  // kept as drawn
            }

            p.glow_vertices = std::any_of(
                level.indices.begin() + p.first_index,
                level.indices.begin() + p.first_index + p.index_count,
                [&level](std::uint32_t i) { return level_glow_vertex(level, i); }
            );
        }
    }
}

// Keeps the level's materials and light sets.
void LevelScene::keep_level_lights(const LevelData& level) {
    m_materials = level.materials;
    m_light_sets = level.light_sets;
    m_fill_light_enabled = level.fill_light;
    m_gravity_centre = level.gravity_centre;
    m_level_directional_lights = {};

    // When the level gives all 16 by 16 light sets, its directional lights are the first of them.
    if (m_light_sets.size() == std::size_t{16} * 16) {
        std::copy_n(
            m_light_sets.begin(),
            m_level_directional_lights.size(),
            m_level_directional_lights.begin()
        );
    }
}

// Adds the white texture, the level's textures and the pictures of its swapped ones.
void LevelScene::add_level_textures(const LevelData& level, renderer::TexturePool& textures) {
    renderer::Rgba8Image white(1, 1);

    white.set_texel(0, 0, 0xFFFFFFFFu);
    m_white = textures.add(std::move(white), renderer::AlphaScale::Full, "white");
    m_near_shadow_sources_static = level.mod_roots.empty() && !level.overridden_models;
    m_near_shadow_state_valid = false;
    add_textures(level, 0, textures);
    m_swaps = {};

    // Each texture the game swaps that the level names with a valid image.
    for (std::size_t i = 0; i < m_swaps.size(); ++i) {
        const SwappedTexture& swapped = level.swapped_textures[i];

        // Without one there is nothing to swap.
        if (swapped.image < 0 || static_cast<std::size_t>(swapped.image) >= m_textures.size()) {
            continue;
        }

        m_swaps[i].image = swapped.image;
        m_swaps[i].own = m_textures[static_cast<std::size_t>(swapped.image)];

        // Each picture becomes its texture, or the faces' own one when it is not valid.
        for (const int image : swapped.images) {
            m_swaps[i].variants.push_back(
                image >= 0 && static_cast<std::size_t>(image) < m_textures.size()
                    ? m_textures[static_cast<std::size_t>(image)]
                    : m_swaps[i].own
            );
        }
    }
}

// Records each model's material slots for the classic pass.
void LevelScene::prepare_classic_materials() {
    m_opaque.assign(m_models.size(), 0);
    m_classic_materials.clear();
    m_classic_materials.reserve(m_models.size());
    std::vector<int> materials;

    // Each model's distinct materials, and whether any of them is cutout or metal, for the classic
    // pass.
    for (const Model& model : m_models) {
        materials.clear();
        materials.reserve(model.primitives.size());

        // Gather the material of every primitive.
        for (const Primitive& primitive : model.primitives) {
            materials.push_back(primitive.material);
        }

        std::ranges::sort(materials);
        const auto duplicates = std::ranges::unique(materials);
        auto& classic = m_classic_materials.emplace_back();

        classic.slots.assign(materials.begin(), duplicates.begin());

        // Any cutout material that is not metal makes the model cutout; any metal one makes it
        // metal.
        for (const int slot : classic.slots) {
            const auto& material = m_materials[static_cast<std::size_t>(slot)];

            classic.cutout |= material.cutout && !material.metal;
            classic.metal |= material.metal;
        }
    }
}

// Adds a material-sorted copy of each static model.
void LevelScene::add_sorted_copies(const LevelData& level, std::vector<std::uint32_t>& indices) {
    std::vector<bool> fixed(m_models.size(), false);

    // Mark the models the static layers (terrain, ties and shrubs) use.
    for (const Layer layer : {Layer::Terrain, Layer::Ties, Layer::Shrubs}) {
        // Each instance of the layer marks its model.
        for (const Instance& instance : level.instances[static_cast<std::size_t>(layer)]) {
            // An instance whose model is out of range marks nothing.
            if (instance.model < fixed.size()) {
                fixed[instance.model] = true;
            }
        }
    }

    for (const auto& lods : m_tie_lods) {
        for (const auto& lod : lods) {
            fixed[lod.model] = true;
        }
    }

    // Authored LOD indices were appended before material-sorted copies are made.
    const auto lod_indices = m_tie_lods.empty() ? std::vector<std::uint32_t>{} : indices;
    const std::span<const std::uint32_t> source = m_tie_lods.empty() ? level.indices : lod_indices;

    // Each static model of two or more primitives gets a copy sorted by material, added after the
    // models.
    for (std::uint32_t m = 0; m < m_opaque.size(); ++m) {
        m_opaque[m] = m;
        const Model& model = m_models[m];

        // A model no static layer uses, or of one primitive, draws as it is.
        if (!fixed[m] || model.primitives.size() < 2) {
            continue;
        }

        Model sorted = model;

        std::stable_sort(
            sorted.primitives.begin(),
            sorted.primitives.end(),
            [](const Primitive& a, const Primitive& b) { return a.material < b.material; }
        );

        // Copy each primitive's indices to the end of the index buffer, in the sorted order.
        for (Primitive& p : sorted.primitives) {
            const std::uint32_t first = static_cast<std::uint32_t>(indices.size());

            // A primitive whose indices run past the level's keeps its old ones.
            if (static_cast<std::size_t>(p.first_index) + p.index_count > source.size()) {
                continue;
            }

            indices.insert(
                indices.end(),
                source.begin() + p.first_index,
                source.begin() + p.first_index + p.index_count
            );
            p.first_index = first;
        }

        m_opaque[m] = static_cast<std::uint32_t>(m_models.size());
        m_models.push_back(std::move(sorted));
    }
}

// Copies the glow primitives' glow triangles after the rest of `indices`.
void LevelScene::add_glow_copies(const LevelData& level, std::vector<std::uint32_t>& indices) {
    // The glow primitives' triangles with a glow vertex, copied after the rest: a triangle without
    // one has v_glow 0 at its provoking vertex, whichever that is, so the glow pass discards all of
    // it (mesh.frag). The kept triangles keep their order, so what the pass draws is unchanged.
    for (Model& model : m_models) {
        // Every primitive with a glow vertex gets its glow triangles copied.
        for (Primitive& p : model.primitives) {
            const std::size_t end = static_cast<std::size_t>(p.first_index) + p.index_count;

            // Primitives without a glow vertex, or not whole triangles in range, need no copy.
            if (p.glow_vertices && p.index_count % 3 == 0 && end <= level.indices.size()) {
                copy_level_glow_triangles(level, p, indices);
            }
        }
    }
}

// Records which primitives can cast solid shadows.
void LevelScene::mark_solid_primitives(
    const LevelData& level, const std::vector<std::uint32_t>& indices
) {
    m_cpu_indices = indices;
    m_pvs_models.resize(m_models.size());
    // A material's opaque flag alone does not guarantee coverage: vertex alpha
    // may still cut holes. Sorted copies use the same vertices and their new indices.
    m_shadow_solid_primitives.clear();
    m_moby_vertex_alpha.clear();
    m_moby_vertex_alpha.reserve(m_models.size());

    // For each primitive of each model, whether all its vertices are opaque enough to cast a solid
    // shadow.
    for (auto& model : m_models) {
        model.single_joint = model_single_joint(model, indices, level.vertices, m_materials);
        m_moby_vertex_alpha.push_back(moby_vertex_alpha(model, indices, level.vertices));
        auto& eligible = m_shadow_solid_primitives.emplace_back();

        // A primitive is solid when its indices are in range and every vertex's alpha is finite and
        // at least 0.5.
        for (const auto& primitive : model.primitives) {
            bool solid =
                std::size_t(primitive.first_index) + primitive.index_count <= indices.size();

            // Stop at the first vertex that fails.
            for (std::size_t i = primitive.first_index;
                 solid && i < std::size_t(primitive.first_index) + primitive.index_count;
                 ++i) {
                const auto vertex = indices[i];

                solid = vertex < level.vertices.size()
                        && std::isfinite(level.vertices[vertex].colour[3])
                        && level.vertices[vertex].colour[3] >= 0.5f;
            }

            eligible.push_back(solid);
        }
    }
}

// Records each static model's prepass and shadow ranges.
void LevelScene::prepare_static_shadow_ranges() {
    m_static_shadow_ranges.clear();
    m_static_shadow_ranges.resize(m_models.size());
    m_static_shadow_coverage.assign(m_models.size(), 0);
    m_prepass_coverage.assign(m_models.size(), 3);

    // Include every model a later static-layer instance update can select.
    for (const auto model : m_opaque) {
        auto& coverage = m_prepass_coverage[model];

        coverage = 0;

        // Record the model's static passes: 1 for a solid material, 2 for a cutout one; metal adds
        // none.
        for (const auto& primitive : m_models[model].primitives) {
            const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];

            // A primitive that draws something and is not metal adds its material's pass.
            if (primitive.index_count && !material.metal) {
                coverage |= material.cutout ? 2u : 1u;
            }
        }

        // The model's shadow ranges, without and with the solid shader allowed.
        for (unsigned solid = 0; solid < 2; ++solid) {
            m_static_shadow_ranges[model][solid] = prepare_shadow_draws(
                m_models[model].primitives,
                m_materials,
                m_shadow_solid_primitives[model],
                solid != 0
            );
        }

        // The ranges with the solid shader allowed tell whether the model casts alpha-tested (1) or
        // solid (2) shadows.
        for (const auto& range : m_static_shadow_ranges[model][1]) {
            m_static_shadow_coverage[model] |= range.solid ? 2 : 1;
        }
    }
}

// Makes the static models' shadow geometry.
void LevelScene::prepare_static_shadow_geometry(
    const LevelData& level, const std::vector<std::uint32_t>& indices
) {
    m_shadow_geometry.clear();
    m_shadow_geometry.resize(m_models.size());
    // A custom provider may add other vertex inputs: only the unmodified dry shader is safe.
    const bool position_only =
        !m_lighting
        || m_lighting->dry_shadow_vertex(std::string(shaders::shadow_depth_vert))
               == shaders::shadow_depth_vert;

    // A custom dry caster shader may depend on inputs outside the built-in caster state.
    m_near_shadow_sources_static &= position_only;

    // Shadow geometry is made only with enhanced rendering and the plain dry shadow shader.
    if (renderer::enhanced_rendering_available() && position_only) {
        // Each static model gets geometry for its shadow ranges with the solid shader allowed.
        for (const auto model : m_opaque) {
            m_shadow_geometry[model] =
                prepare_shadow_geometry(m_static_shadow_ranges[model][1], level.vertices, indices);

            // A morphed refinement point stays inside its authored ancestors' convex hull.
            // Expand terrain chunk bounds by the conservative maximum displacement.
            if (m_terrain_morph_count
                && std::ranges::any_of(m_models[model].primitives, [](const Primitive& p) {
                       return p.terrain_fragment >= 0;
                   })) {
                for (auto& chunk : m_shadow_geometry[model]) {
                    for (int axis = 0; axis < 3; ++axis) {
                        chunk.low[axis] -= m_terrain_morph_padding[axis];
                        chunk.high[axis] += m_terrain_morph_padding[axis];
                    }
                }
            }

            if (tie_morphing_model(model)) {
                const auto source = m_models[model].material_source.value_or(model);

                for (auto& chunk : m_shadow_geometry[model]) {
                    for (int axis = 0; axis < 3; ++axis) {
                        chunk.low[axis] -= m_tie_morph_padding[source][axis];
                        chunk.high[axis] += m_tie_morph_padding[source][axis];
                    }
                }
            }
        }
    }
}

// Same GPU allocation size and indices as Vertex, with the packed surface stream followed by
// the skin stream. All attributes retain their original precision and representation.
void LevelScene::upload_split_vertices(
    renderer::gpu::Buffer& buffer, std::span<const Vertex> vertices, const LevelData* level
) {
    std::vector<std::byte> packed(vertices.size_bytes());
    const auto surface_bytes = vertices.size() * sizeof(SurfaceVertex);

    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const auto& vertex = vertices[i];
        auto* surface = packed.data() + i * sizeof(SurfaceVertex);

        std::memcpy(surface, &vertex, offsetof(Vertex, joints));
        std::memcpy(
            surface + offsetof(SurfaceVertex, light_slot), &vertex.light_slot, sizeof(float)
        );
        std::memcpy(
            packed.data() + surface_bytes + i * sizeof(SkinVertex),
            reinterpret_cast<const std::byte*>(&vertex) + offsetof(Vertex, joints),
            sizeof(SkinVertex)
        );
    }

    // Enhanced's lights show a flipped normal on a flat wall.
    if (level != nullptr && renderer::enhanced_rendering_available()) {
        for (const auto& [index, sum] : terrain_normal_repairs(*level)) {
            const Vec3 normal = renderer::normalize(sum);
            auto* surface = packed.data() + index * sizeof(SurfaceVertex);

            std::memcpy(surface + offsetof(SurfaceVertex, normal), normal.data(), sizeof(normal));
        }
    }

    buffer.write(packed, renderer::gpu::Usage::Static);
}

// Writes the level's vertex, position and index buffers.
void LevelScene::upload_level_buffers(
    const LevelData& level, const std::vector<std::uint32_t>& indices
) {
    m_vertex_count = level.vertices.size();
    upload_split_vertices(m_vertices, level.vertices, &level);
    // The same positions again, tightly packed (vertex-position-stream).
    std::vector<float> positions;

    positions.reserve(level.vertices.size() * 3);

    // Pack each vertex's three position floats.
    for (const Vertex& vertex : level.vertices) {
        positions.insert(positions.end(), std::begin(vertex.position), std::end(vertex.position));
    }

    m_positions.write(renderer::gpu::bytes_of(positions), renderer::gpu::Usage::Static);
    m_position_stream =
        renderer::render_opt::enabled(renderer::render_opt::Opt::VertexPositionStream);
    std::vector<std::uint16_t> packed;
    constexpr auto max_short_index = std::numeric_limits<std::uint32_t>::max();

    if (renderer::enhanced_rendering_available() && indices.size() <= max_short_index / 2) {
        for (const auto model_index : m_opaque) {
            auto& model = m_models[model_index];

            if (!model.name.starts_with("tie_") && !model.name.starts_with("shrub_")
                && !model.name.starts_with("moby_")) {
                continue;
            }

            std::uint32_t low = std::numeric_limits<std::uint32_t>::max();
            std::uint32_t high = 0;

            for (const auto& primitive : model.primitives) {
                const auto first =
                    primitive.opaque_first ? primitive.opaque_first : primitive.first_index;

                if (primitive.index_count == 0
                    || std::size_t(first) + primitive.index_count > indices.size()) {
                    continue;
                }

                const auto range = std::span(indices).subspan(first, primitive.index_count);
                const auto bounds = std::ranges::minmax(range);

                low = std::min(low, bounds.min);
                high = std::max(high, bounds.max);
            }

            if (high < low || high - low > std::numeric_limits<std::uint16_t>::max()
                || low > std::numeric_limits<int>::max()) {
                continue;
            }

            for (auto& primitive : model.primitives) {
                const auto first =
                    primitive.opaque_first ? primitive.opaque_first : primitive.first_index;
                const auto short_first = indices.size() * 2 + packed.size();

                if (primitive.index_count == 0
                    || std::size_t(first) + primitive.index_count > indices.size()
                    || short_first > max_short_index
                    || primitive.index_count > max_short_index - short_first) {
                    continue;
                }

                primitive.short_first = static_cast<std::uint32_t>(short_first);
                primitive.short_base = static_cast<int>(low);
                const auto range = std::span(indices).subspan(first, primitive.index_count);

                for (const auto index : range) {
                    packed.push_back(static_cast<std::uint16_t>(index - low));
                }
            }
        }
    }

    // Both index types share the same GPU buffer; the run's first index uses its own unit.
    std::vector<std::uint32_t> gpu_indices;
    std::span<const std::uint32_t> upload = indices;

    if (!packed.empty()) {
        gpu_indices = indices;
        gpu_indices.resize(indices.size() + (packed.size() + 1) / 2);
        std::memcpy(
            gpu_indices.data() + indices.size(),
            packed.data(),
            packed.size() * sizeof(std::uint16_t)
        );
        upload = gpu_indices;
    }

    m_index_buffer_words = upload.size();
    m_indices.write(std::as_bytes(upload), renderer::gpu::Usage::Static);
}

// Keeps the relighting data and uploads the light colours.
void LevelScene::upload_light_colours(const LevelData& level) {
    m_tie_relight_classes = level.tie_relight_classes;
    m_tie_relight = level.tie_relight;
    m_tie_slots = level.tie_slots;
    m_light_colours = level.light_colours;
    m_shrub_relight_classes = level.shrub_relight_classes;
    m_shrub_relight = level.shrub_relight;

    // The level's light colours go to a texture kLightWidth texels wide, its last row padded with
    // zeros.
    if (!level.light_colours.empty()) {
        const std::size_t rows = (level.light_colours.size() + kLightWidth - 1) / kLightWidth;
        std::vector<std::uint32_t> texels(rows * kLightWidth, 0u);

        std::copy(level.light_colours.begin(), level.light_colours.end(), texels.begin());
        m_lights.make(
            {.width = kLightWidth,
             .height = static_cast<int>(rows),
             .sampler = renderer::gpu::kNearest},
            renderer::gpu::bytes_of(texels)
        );
        m_light_texels = std::move(texels);
    }
}

// Builds the groups, loads the lighting and prepares the textures.
void LevelScene::finish_upload(const LevelData& level, renderer::TexturePool& textures) {
    // Build the instance groups of every layer.
    for (std::size_t layer = 0; layer < kLayerCount; ++layer) {
        build_groups(static_cast<Layer>(layer), level.instances[layer], false);
    }

    m_moby_layout.valid = false;
    m_folded_moby_source.clear();
    ++m_static_generation;

    // The level's probe bake, found and uploaded by the registered lighting.
    if (m_lighting) {
        m_lighting->load(level);
    }

    // The materials' textures made now, while the level loads, so that its first frames make
    // none (texture-prepare, docs/port/RENDER_PERF.md); off, each is made at its first draw.
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::TexturePrepare)) {
        constexpr double kMiB = 1024.0 * 1024.0;

        const renderer::PreparedTextures made =
            prepare_textures(textures, material_textures(m_materials, m_textures, m_white));
        log::verbose(
            "level textures: {} made at the load, {:.1f} MiB uploaded, {:.1f} MiB with mip chains, "
            "{} batches",
            made.textures,
            static_cast<double>(made.staged_bytes) / kMiB,
            static_cast<double>(made.resident_bytes) / kMiB,
            made.batches
        );
    }

    remember_level_sizes(level);
}

// Records the sizes of the level the scene now holds, which add_loaded_models checks.
void LevelScene::remember_level_sizes(const LevelData& level) {
    m_known =
        {level.models.size(),
         level.vertices.size(),
         level.indices.size(),
         level.materials.size(),
         level.images.size()};
}

void LevelScene::align_models(LevelData& level) const {
    // Grow the level's model list to the scene's, which holds the sorted copies after the loaded
    // models.
    if (level.models.size() < m_models.size()) {
        level.models.resize(m_models.size());
    }
}

bool LevelScene::add_loaded_models(
    const LevelData& level, renderer::TexturePool& textures, std::string& error
) {
    const std::size_t first = m_models.size();

    // The level must be the one uploaded, only grown since, with its models aligned to the scene's.
    if (m_vertices.id() == 0 || m_materials.size() != m_known.materials
        || m_textures.size() != m_known.images || level.models.size() < first
        || level.vertices.size() < m_known.vertices || level.indices.size() < m_known.indices
        || level.materials.size() < m_known.materials || level.images.size() < m_known.images) {
        error = "the level is not the one uploaded, or its models were not aligned";
        return false;
    }

    // No models were loaded since the upload.
    if (level.models.size() == first) {
        return true;  // nothing was loaded
    }

    // Every index of the new primitives must be one of the vertices loaded since: the chunk is
    // numbered from the first of them.
    const std::size_t first_vertex = m_known.vertices;

    // A primitive out of range fails the load.
    if (!loaded_models_valid(level, first, first_vertex, error)) {
        return false;
    }

    // The new models with their primitives' indices in the chunk's own numbering, in the order
    // the primitives come, then (as upload does for the level) the triangles of the primitives
    // that have a glow vertex copied after them, for the mobys' glow pass.
    std::vector<Model> added(
        level.models.begin() + static_cast<std::ptrdiff_t>(first), level.models.end()
    );
    std::vector<std::uint32_t> indices;

    renumber_loaded_models(level, first_vertex, added, indices);
    copy_loaded_glow_triangles(level, first_vertex, added, indices);

    add_loaded_materials(level, textures);
    const std::uint32_t chunk = upload_loaded_chunk(level, first_vertex, indices);

    // What upload keeps per model, for the new ones: a model of the live layer is its own opaque
    // copy (m_opaque), and the static layers' tables (shadow geometry and its ranges) are not
    // read for it.
    // Models before the new ones that have no opaque copy are their own.
    for (std::size_t n = m_opaque.size(); n < first; ++n) {
        m_opaque.push_back(static_cast<std::uint32_t>(n));
    }

    m_model_chunk.resize(first, 0);

    // Fill the per-model tables for each new model.
    for (Model& model : added) {
        add_loaded_model(level, std::move(model), {indices, first_vertex, chunk});
    }

    m_pvs_models.resize(m_models.size());

    remember_level_sizes(level);

    return true;
}

// Adds the materials and textures loaded since the upload.
void LevelScene::add_loaded_materials(const LevelData& level, renderer::TexturePool& textures) {
    // The new materials and their textures.
    const std::size_t first_material = m_materials.size();

    m_materials.insert(
        m_materials.end(),
        level.materials.begin() + static_cast<std::ptrdiff_t>(m_known.materials),
        level.materials.end()
    );
    add_textures(level, m_known.images, textures);

    // With texture-prepare on, the new materials' textures are made now, as upload does for the
    // level.
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::TexturePrepare)) {
        const std::vector<Material> made(
            m_materials.begin() + static_cast<std::ptrdiff_t>(first_material), m_materials.end()
        );
        prepare_textures(textures, material_textures(made, m_textures, m_white));
    }
}

// Writes the buffers of the chunk of models loaded since the upload; returns its number.
std::uint32_t LevelScene::upload_loaded_chunk(
    const LevelData& level, std::size_t first_vertex, const std::vector<std::uint32_t>& indices
) {
    // The chunk's buffers, written once like the level's.
    const std::size_t vertex_count = level.vertices.size() - first_vertex;

    // A chunk with no new vertices gets no buffers and stays chunk 0.
    if (vertex_count == 0) {
        return 0;
    }

    ChunkBuffers buffers;

    buffers.first_vertex = first_vertex;
    buffers.vertex_count = vertex_count;
    buffers.index_count = indices.size();
    upload_split_vertices(buffers.vertices, std::span(level.vertices).subspan(first_vertex));
    buffers.positions.write(
        renderer::gpu::bytes_of(packed_positions(level, first_vertex)), renderer::gpu::Usage::Static
    );
    buffers.indices.write(renderer::gpu::bytes_of(indices), renderer::gpu::Usage::Static);
    m_chunks.push_back(std::move(buffers));

    return static_cast<std::uint32_t>(m_chunks.size());
}

// Adds one model loaded since the upload, with its per-model tables.
void LevelScene::add_loaded_model(const LevelData& level, Model&& added, const LoadedChunk& chunk) {
    const auto model = static_cast<std::uint32_t>(m_models.size());

    std::vector<bool> solids =
        solid_primitives(added.primitives, level, chunk.indices, chunk.first_vertex);
    const std::uint8_t prepass = static_passes(added.primitives, m_materials);
    std::array<std::vector<ShadowDrawRange>, 2> ranges;
    std::uint8_t coverage = 0;

    // The model's shadow ranges, without and with the solid shader allowed.
    for (unsigned solid = 0; solid < 2; ++solid) {
        ranges[solid] = prepare_shadow_draws(added.primitives, m_materials, solids, solid != 0);
    }

    // The ranges with the solid shader allowed tell whether the model casts alpha-tested (1) or
    // solid (2) shadows.
    for (const ShadowDrawRange& range : ranges[1]) {
        coverage |= range.solid ? 2 : 1;
    }

    add_classic_materials(model, added.primitives);
    const auto vertices = std::span(level.vertices).subspan(chunk.first_vertex);

    added.single_joint = model_single_joint(added, chunk.indices, vertices, m_materials);
    m_moby_vertex_alpha.push_back(moby_vertex_alpha(added, chunk.indices, vertices));
    m_models.push_back(std::move(added));
    m_opaque.push_back(model);
    m_model_chunk.push_back(chunk.number);
    m_shadow_solid_primitives.push_back(std::move(solids));
    m_prepass_coverage.push_back(prepass);
    m_static_shadow_ranges.push_back(std::move(ranges));
    m_static_shadow_coverage.push_back(coverage);
    m_shadow_geometry.emplace_back();
}

// Records the material slots of loaded model `model`'s primitives and whether any is cutout or
// metal.
void LevelScene::add_classic_materials(
    std::uint32_t model, const std::vector<Primitive>& primitives
) {
    // The material slots the model's primitives use (the table upload fills for the level; the
    // opaque copies upload appended after it are never looked up, so they stay empty).
    m_classic_materials.resize(model);
    auto& classic = m_classic_materials.emplace_back();

    // Gather the material of every primitive.
    for (const Primitive& p : primitives) {
        classic.slots.push_back(p.material);
    }

    std::ranges::sort(classic.slots);
    classic.slots.erase(std::ranges::unique(classic.slots).begin(), classic.slots.end());

    // Any cutout material that is not metal makes the model cutout; any metal one makes it
    // metal.
    for (const int slot : classic.slots) {
        const auto& material = m_materials[static_cast<std::size_t>(slot)];

        classic.cutout |= material.cutout && !material.metal;
        classic.metal |= material.metal;
    }
}

}  // namespace openrac::scene
