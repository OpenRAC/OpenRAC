// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "scene/level_renderer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <stdexcept>

#include "common/log.h"
#include "common/stats.h"
#include "renderer/frame/colour_graph.h"
#include "renderer/frame/surface_chain.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/precise_depth.h"
#include "renderer/settings/render_opt.h"
#include "renderer/world/fog.h"
#include "renderer/world/gl_world.h"
#include "renderer/world/gs_pass.h"
#include "renderer_shaders.h"
#include "scene/hero_shadow.h"
#include "scene/level_renderer_internal.h"
#include "scene/moby_passes.h"
#include "scene/shader_recipes.h"
#include "scene/shadow_atlas.h"
#include "scene_shaders.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::scene {

void LevelScene::floating_anchors(
    std::vector<std::pair<renderer::Vec3, std::uint64_t>>& anchors
) const {
    anchors.clear();

    for (const auto& layer : m_groups) {
        for (const auto& group : layer) {
            if (!group.floats_on_water) {
                continue;
            }

            for (std::size_t i = 0; i < group.cpu_instances.size(); ++i) {
                const auto& instance = group.cpu_instances[i];

                renderer::Vec3 anchor{
                    instance.matrix[12], instance.matrix[13], instance.matrix[14]
                };

                if (std::all_of(anchor.begin(), anchor.end(), [](float v) {
                        return std::isfinite(v);
                    })) {
                    anchors.emplace_back(anchor, group.floating_ids[i]);
                }
            }
        }
    }
}

using namespace openrac::gl;
using renderer::Bucket;
using namespace render_detail;

namespace {

constexpr unsigned kSolidPass = 1u << 0;
constexpr unsigned kCutoutPass = 1u << 1;
constexpr unsigned kBlendedPass = 1u << 2;

struct LayerGaugeNames {
    std::string camera_submitted, camera_culled;
    std::string rigid_draws, empty_groups;
    std::string pvs_instances, pvs_primitives;
};

const LayerGaugeNames& layer_gauge_names(Layer layer) {
    static const auto names = [] {
        std::array<LayerGaugeNames, kLayerCount> labels;

        for (std::size_t index = 0; index < labels.size(); ++index) {
            const std::string name = layer_name(static_cast<Layer>(index));

            labels[index] =
                {"camera " + name + " submitted",
                 "camera " + name + " culled",
                 "prepass rigid draws " + name,
                 "prepass empty groups " + name,
                 "pvs " + name + " instances culled",
                 "pvs " + name + " primitive passes culled"};
        }

        return labels;
    }();

    return names[static_cast<std::size_t>(layer)];
}

bool prepares_scenery_colour(Layer layer) {
    return (layer == Layer::Terrain || layer == Layer::Ties || layer == Layer::Shrubs)
           && renderer::colour_graph_enabled();
}

bool prepares_moby_colour(Layer layer) {
    return layer == Layer::Mobys && renderer::colour_graph_enabled()
           && enhanced_rendering_available();
}

bool profiles_moby_colour(Layer layer) {
    static const bool& enabled =
        stats::probe("OPENRAC_PROFILE_MOBY_COLOUR", "Break down CPU time for moby colour passes");
    return layer == Layer::Mobys && enabled && stats::enabled();
}

using ProfileClock = std::chrono::steady_clock;

// Accumulate timings in the colour round and publish once, even with hundreds of draws.
class CpuInterval {
public:
    explicit CpuInterval(ProfileClock::duration* total)
        : m_total(total),
          m_start(total ? ProfileClock::now() : ProfileClock::time_point{}) {}

    ~CpuInterval() { stop(); }

    void stop() {
        if (m_total) {
            *m_total += ProfileClock::now() - m_start;
            m_total = nullptr;
        }
    }

private:
    ProfileClock::duration* m_total;
    ProfileClock::time_point m_start;
};

struct MobyRecordingProfile {
    ProfileClock::duration recording{}, shader{}, groups{}, materials{}, submission{};
    std::uint64_t groups_seen = 0, groups_admitted = 0, primitives_seen = 0;
    std::uint64_t shader_binds = 0, material_changes = 0, texture_changes = 0;
    std::uint64_t direct_draws = 0, indirect_draws = 0;
#if defined(OPENRAC_VULKAN)
    vkgl::DrawSubmissionProfile opaque, blended;
    std::uint64_t opaque_same_group_neighbors = 0;
#endif

    void publish(int phase) const {
        const auto gauge = [phase](std::string_view name, double value) {
            std::array<char, 64> label;
            const auto formatted = std::format_to_n(
                label.data(),
                label.size(),
                "mobys recording {} {}",
                name,
                phase < 0    ? "late"
                : phase == 0 ? "phase 0"
                             : "phase 1"
            );
            stats::add_gauge(
                {label.data(), static_cast<std::size_t>(formatted.out - label.data())}, value
            );
        };
        const auto ms = [](ProfileClock::duration time) {
            return std::chrono::duration<double, std::milli>(time).count();
        };
        gauge("scan and bookkeeping ms", ms(recording - groups - materials - submission));
        gauge("shader and pass setup ms", ms(shader));
        gauge("group bindings ms", ms(groups));
        gauge("material lookup and bindings ms", ms(materials));
        gauge("submission ms", ms(submission));
        gauge("groups seen", double(groups_seen));
        gauge("groups admitted", double(groups_admitted));
        gauge("primitives seen", double(primitives_seen));
        gauge("shader binds", double(shader_binds));
        gauge("material changes", double(material_changes));
        gauge("texture changes", double(texture_changes));
        gauge("direct draws", double(direct_draws));
        gauge("indirect draws", double(indirect_draws));
#if defined(OPENRAC_VULKAN)
        gauge("Vulkan sampled resources ms", ms(opaque.samples + blended.samples));
        gauge("Vulkan image lookups", double(opaque.image_lookups + blended.image_lookups));
        gauge(
            "Vulkan image lookup matches",
            double(opaque.image_lookup_matches + blended.image_lookup_matches)
        );
        gauge("Vulkan geometry setup ms", ms(opaque.geometry + blended.geometry));
        gauge("Vulkan pipeline lookup ms", ms(opaque.pipelines + blended.pipelines));
        gauge("Vulkan material and descriptors ms", ms(opaque.descriptors + blended.descriptors));
        gauge("Vulkan material records ms", ms(opaque.material_records + blended.material_records));
        gauge(
            "Vulkan descriptor lookup ms", ms(opaque.descriptor_lookup + blended.descriptor_lookup)
        );
        gauge(
            "Vulkan material bindings", double(opaque.material_bindings + blended.material_bindings)
        );
        gauge(
            "Vulkan material record reuses",
            double(opaque.material_record_reuses + blended.material_record_reuses)
        );
        gauge("Vulkan descriptor sets", double(opaque.descriptor_sets + blended.descriptor_sets));
        gauge(
            "Vulkan descriptor reuses", double(opaque.descriptor_reuses + blended.descriptor_reuses)
        );
        gauge("opaque Vulkan draws", double(opaque.draws));
        gauge("opaque adjacent indirect", double(opaque.indirect_neighbors));
        gauge("opaque indirect merged", double(opaque.merged));
        gauge("opaque same group and material", double(opaque_same_group_neighbors));
        gauge("opaque breaks pipeline", double(opaque.pipeline_breaks));
        gauge("opaque breaks descriptors", double(opaque.descriptor_breaks));
        gauge("opaque breaks uniforms", double(opaque.uniform_breaks));
        gauge("opaque breaks geometry", double(opaque.geometry_breaks));
        gauge("opaque breaks material page", double(opaque.material_breaks));
        gauge("opaque breaks arguments", double(opaque.argument_breaks));
#endif
    }
};

std::span<const MobyPassStep> moby_colour_steps(bool opaque_effects) {
    return opaque_effects ? std::span<const MobyPassStep>(kMobyOpaqueSplitSteps)
                          : std::span<const MobyPassStep>(kMobyPassSteps);
}

bool runs_colour_step(bool batch, int phase, bool opaque, bool static_solid) {
    return !batch || (phase < 0 ? !opaque : opaque && ((phase == 0) == static_solid));
}

bool runs_moby_effect_step(const MobyPassStep& step, int blend) {
    // A depth-only copy (blend 6) draws with the depth writes, before the blended rest.
    if (blend == 6) {
        return step.depth_write;
    }

    // Additive effects and the billboard's colour-only packet never enter the opaque split.
    return step.glow_split != 1 || (blend != 2 && (blend != 5 || step.opacity_split <= 0));
}

bool sorts_moby_effect_faces(const MobyPassStep& step, int blend) {
    return !step.depth_write && (blend == 1 || blend == 3);
}

Bucket bucket_of(Layer layer) {
    switch (layer) {
        case Layer::Sky:
            return Bucket::Sky;
        case Layer::Terrain:
            return Bucket::Terrain;
        case Layer::Ties:
            return Bucket::Ties;
        case Layer::Shrubs:
            return Bucket::Shrubs;
        case Layer::Animated:
            return Bucket::Mobys;
        default:
            return Bucket::Mobys;
    }
}

// Returns the textures `materials` draw with, in their order: each one's image and emission image,
// `white` where it has none, as the layer and sky passes pick them (`textures` is by image).
std::vector<renderer::TextureHandle> material_textures(
    const std::vector<Material>& materials,
    const std::vector<renderer::TextureHandle>& textures,
    renderer::TextureHandle white
) {
    const auto of = [&](int image) {
        // A material without an image, or with one the level does not hold, draws white.
        return image >= 0 && static_cast<std::size_t>(image) < textures.size()
                   ? textures[static_cast<std::size_t>(image)]
                   : white;
    };
    std::vector<renderer::TextureHandle> used;

    used.reserve(materials.size() * 2 + 1);  // two a material, and white
    used.push_back(white);

    // Two a material: the colour image, then the emission image (white without one).
    for (const Material& material : materials) {
        used.push_back(of(material.image));
        used.push_back(of(material.emission_image));
    }

    return used;
}

}  // namespace

std::string LevelScene::deformation_vertex(std::string source) const {
    return m_lighting ? m_lighting->mesh_vertex(std::move(source)) : source;
}

std::string LevelScene::motion_fragment(std::string source) const {
    return m_lighting ? m_lighting->motion_fragment(std::move(source)) : source;
}

bool LevelScene::deformation_active() const {
    return m_lighting && m_lighting->deformation_active();
}

// ---- Scene upload ----

void LevelScene::add_textures(
    const LevelData& level, std::size_t first_image, renderer::TexturePool& textures
) {
    // The cutout materials' moby textures (the hologram's lettering, fences, foliage) with one
    // level, bilinear: the GS samples moby textures without mip levels (TEX1 MXL 0), and a mipmap
    // chain averages a cutout's alpha away at a distance (thin, broken letters).
    std::vector<bool> cutout_moby(level.images.size(), false);

    for (const Material& m : level.materials) {
        if (m.cutout && m.image >= 0 && static_cast<std::size_t>(m.image) < level.images.size()
            && level.image_paths[static_cast<std::size_t>(m.image)].find("/textures/moby_")
                   != std::string::npos) {
            cutout_moby[static_cast<std::size_t>(m.image)] = true;
        }
    }

    for (std::size_t i = first_image; i < level.images.size(); ++i) {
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
        if (i < level.image_pictures.size() && level.images[i].width > 0) {
            const auto& picture = level.image_pictures[i];

            if (picture.blocks != nullptr) {
                textures.set_drawn_blocks(m_textures.back(), picture.blocks);
            } else if (picture.image != nullptr) {
                textures.set_drawn_picture(m_textures.back(), picture.image);
            }
        }

        // A texture pack KTX2's picture is kept on the GPU in blocks.
        if (i < level.image_blocks.size() && level.image_blocks[i] != nullptr
            && level.images[i].width > 0) {
            textures.set_blocks(m_textures.back(), level.image_blocks[i]);
        }
    }
}

bool LevelScene::upload(
    const LevelData& level, renderer::TexturePool& textures, std::string& error
) {
    SceneShaderInputs recipe_input;

    recipe_input.vertex =
        m_lighting ? m_lighting->mesh_vertex(shaders::mesh_vert) : shaders::mesh_vert;
    recipe_input.fragment =
        m_lighting ? m_lighting->mesh_fragment(shaders::mesh_frag) : shaders::mesh_frag;
    recipe_input.depth_vertex = deformation_vertex(shaders::mesh_depth_vert);
    recipe_input.lighting = m_lighting != nullptr;
    recipe_input.enhanced = gl::enhanced_rendering_available();
    recipe_input.bake_probe_modes =
        gl::is_vulkan() && recipe_input.enhanced && recipe_input.lighting;
    m_early_capable = recipe_input.early = m_lighting && m_lighting->early_supported();

    if (m_early_capable) {
        recipe_input.early_fragment = m_lighting->early_fragment(shaders::mesh_frag);
    }
#if defined(OPENRAC_VULKAN)
    recipe_input.materials = vkgl::gpu_materials_active();
#endif
    renderer::Shader* destinations[] = {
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
    };

    if (!scene_shader_recipes(
            recipe_input,
            [&](unsigned slot,
                std::string_view name,
                const std::string& vertex,
                const std::string& fragment,
                std::string& why) {
                return destinations[slot]->build(name, vertex, fragment, why);
            },
            error
        )) {
        return false;
    }

    if (gl::enhanced_rendering_available()) {
        std::string rigid_error;

        if (!make_rigid_depth_programs(rigid_error)) {
            log::warn("Rigid prepass variants unavailable: {}", rigid_error);
        }
    }

    m_models = level.models;
    m_animated_base = level.instances[static_cast<std::size_t>(Layer::Animated)];
    m_spins = level.spins;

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

        for (const Instance& instance : scenery.source) {
            scenery.centres.push_back(
                instance.model < level.models.size()
                    ? bounds_centre(level.models[instance.model], instance.matrix)
                    : Vec3{instance.matrix[12], instance.matrix[13], instance.matrix[14]}
            );
        }

        scenery.drawn.clear();
        m_moved[k] = {};
    }

    m_mod_hidden_ties.clear();
    // The shrubs' billboards and, for those that have one, their colour: their 24 lit colours'
    // average, channel by channel, truncated (LightShrubs' word at the instance's +0x1C).
    const auto& shrubs = level.instances[static_cast<std::size_t>(Layer::Shrubs)];

    m_shrub_draws.clear();
    m_shrub_billboards = level.shrub_billboards.size() == shrubs.size() ? level.shrub_billboards
                                                                        : std::vector<int>{};
    m_shrub_colours.assign(m_shrub_billboards.size(), {1.0f, 1.0f, 1.0f, 1.0f});

    for (std::size_t i = 0; i < m_shrub_billboards.size(); ++i) {
        const int first = shrubs[i].lights;

        if (m_shrub_billboards[i] < 0 || first < 0
            || static_cast<std::size_t>(first) + 24 > level.light_colours.size()) {
            continue;
        }

        std::array<std::uint32_t, 3> sum{};

        for (int c = 0; c < 24; ++c) {
            const std::uint32_t word = level.light_colours[static_cast<std::size_t>(first + c)];

            for (int channel = 0; channel < 3; ++channel) {
                sum[static_cast<std::size_t>(channel)] += (word >> (8 * channel)) & 0xFF;
            }
        }

        for (std::size_t channel = 0; channel < 3; ++channel) {
            m_shrub_colours[i][channel] = static_cast<float>(sum[channel] / 24) / 128.0f;
        }
    }

    // A glow packet's vertex (light slot -2, mesh.vert); an index past the vertices counts as one,
    // so that a broken primitive is still drawn.
    const auto glow_vertex = [&level](std::uint32_t i) {
        return i >= level.vertices.size() || level.vertices[i].light_slot < -1.5f;
    };

    // The primitives without a glow packet's vertex, which the mobys' glow pass would draw only to
    // discard every fragment (mesh.frag: v_glow != glow_pass): left out of it (draw_layer).
    for (Model& model : m_models) {
        for (Primitive& p : model.primitives) {
            if (static_cast<std::size_t>(p.first_index) + p.index_count > level.indices.size()) {
                continue;  // kept as drawn
            }

            p.glow_vertices = std::any_of(
                level.indices.begin() + p.first_index,
                level.indices.begin() + p.first_index + p.index_count,
                glow_vertex
            );
        }
    }

    m_materials = level.materials;
    m_light_sets = level.light_sets;
    m_fill_light_enabled = level.fill_light;
    m_level_directional_lights = {};

    if (m_light_sets.size() == 16 * 16) {
        std::copy_n(
            m_light_sets.begin(),
            m_level_directional_lights.size(),
            m_level_directional_lights.begin()
        );
    }

    renderer::Rgba8Image white(1, 1);

    white.set_texel(0, 0, 0xFFFFFFFFu);
    m_white = textures.add(std::move(white), renderer::AlphaScale::Full, "white");
    add_textures(level, 0, textures);
    m_variant_image = -1;
    m_variants.clear();

    if (level.variant_image >= 0
        && static_cast<std::size_t>(level.variant_image) < m_textures.size()) {
        m_variant_image = level.variant_image;

        for (const int image : level.variant_images) {
            m_variants.push_back(
                image >= 0 && static_cast<std::size_t>(image) < m_textures.size()
                    ? m_textures[static_cast<std::size_t>(image)]
                    : m_textures[static_cast<std::size_t>(m_variant_image)]
            );
        }
    }

    m_pvs = level.pvs;
    m_camera_visibility = {};
    // The static layers' models again, their primitives in material order, for the opaque pass:
    // the level's terrain is one model of a primitive per fragment and material, two thousand
    // draws in a frame, and in material order a material's fragments are one run of indices,
    // one draw (draw_layer joins them). Depth decides what is in front in that pass, so the order
    // does not change the picture; the blended passes keep the stored order.
    std::vector<std::uint32_t> indices = level.indices;

    m_opaque.assign(m_models.size(), 0);
    m_classic_materials.clear();
    m_classic_materials.reserve(m_models.size());
    std::vector<int> materials;

    for (const Model& model : m_models) {
        materials.clear();
        materials.reserve(model.primitives.size());

        for (const Primitive& primitive : model.primitives) {
            materials.push_back(primitive.material);
        }

        std::ranges::sort(materials);
        const auto duplicates = std::ranges::unique(materials);
        auto& classic = m_classic_materials.emplace_back();

        classic.slots.assign(materials.begin(), duplicates.begin());

        for (int slot : classic.slots) {
            const auto& material = m_materials[static_cast<std::size_t>(slot)];

            classic.cutout |= material.cutout && !material.metal;
            classic.metal |= material.metal;
        }
    }

    std::vector<bool> fixed(m_models.size(), false);

    for (const Layer layer : {Layer::Terrain, Layer::Ties, Layer::Shrubs}) {
        for (const Instance& instance : level.instances[static_cast<std::size_t>(layer)]) {
            if (instance.model < fixed.size()) {
                fixed[instance.model] = true;
            }
        }
    }

    for (std::uint32_t m = 0; m < m_opaque.size(); ++m) {
        m_opaque[m] = m;
        const Model& model = m_models[m];

        if (!fixed[m] || model.primitives.size() < 2) {
            continue;
        }

        Model sorted = model;

        std::stable_sort(
            sorted.primitives.begin(),
            sorted.primitives.end(),
            [](const Primitive& a, const Primitive& b) { return a.material < b.material; }
        );

        for (Primitive& p : sorted.primitives) {
            const std::uint32_t first = static_cast<std::uint32_t>(indices.size());

            if (static_cast<std::size_t>(p.first_index) + p.index_count > level.indices.size()) {
                continue;
            }

            indices.insert(
                indices.end(),
                level.indices.begin() + p.first_index,
                level.indices.begin() + p.first_index + p.index_count
            );
            p.first_index = first;
        }

        m_opaque[m] = static_cast<std::uint32_t>(m_models.size());
        m_models.push_back(std::move(sorted));
    }

    // The glow primitives' triangles with a glow vertex, copied after the rest: a triangle without
    // one has v_glow 0 at its provoking vertex, whichever that is, so the glow pass discards all of
    // it (mesh.frag). The kept triangles keep their order, so what the pass draws is unchanged.
    for (Model& model : m_models) {
        for (Primitive& p : model.primitives) {
            const std::size_t end = static_cast<std::size_t>(p.first_index) + p.index_count;

            if (!p.glow_vertices || p.index_count % 3 != 0 || end > level.indices.size()) {
                continue;
            }

            const auto first = static_cast<std::uint32_t>(indices.size());

            for (std::size_t t = p.first_index; t < end; t += 3) {
                const auto triangle = level.indices.begin() + static_cast<std::ptrdiff_t>(t);

                if (std::any_of(triangle, triangle + 3, glow_vertex)) {
                    indices.insert(indices.end(), triangle, triangle + 3);
                }
            }

            const auto count = static_cast<std::uint32_t>(indices.size()) - first;

            // Every triangle glows: the primitive's own indices serve.
            if (count == p.index_count) {
                indices.resize(first);
                continue;
            }

            p.glow_first = first;
            p.glow_count = count;
        }
    }

    m_cpu_indices = indices;
    m_pvs_models.resize(m_models.size());
    // A material's opaque flag alone does not guarantee coverage: vertex alpha
    // may still cut holes. Sorted copies use the same vertices and their new indices.
    m_shadow_solid_primitives.clear();

    for (const auto& model : m_models) {
        auto& eligible = m_shadow_solid_primitives.emplace_back();

        for (const auto& primitive : model.primitives) {
            bool solid =
                std::size_t(primitive.first_index) + primitive.index_count <= indices.size();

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

    m_static_shadow_ranges.clear();
    m_static_shadow_ranges.resize(m_models.size());
    m_static_shadow_coverage.assign(m_models.size(), 0);
    m_prepass_coverage.assign(m_models.size(), 3);

    // Include every model a later static-layer instance update can select.
    for (const auto model : m_opaque) {
        auto& coverage = m_prepass_coverage[model];

        coverage = 0;

        for (const auto& primitive : m_models[model].primitives) {
            const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];

            if (primitive.index_count && !material.metal) {
                coverage |= material.cutout ? 2u : 1u;
            }
        }

        for (unsigned solid = 0; solid < 2; ++solid) {
            m_static_shadow_ranges[model][solid] = prepare_shadow_draws(
                m_models[model].primitives,
                m_materials,
                m_shadow_solid_primitives[model],
                solid != 0
            );
        }

        for (const auto& range : m_static_shadow_ranges[model][1]) {
            m_static_shadow_coverage[model] |= range.solid ? 2 : 1;
        }
    }

    m_shadow_geometry.clear();
    m_shadow_geometry.resize(m_models.size());
    // A custom provider may add other vertex inputs: only the unmodified dry shader is safe.
    const bool position_only =
        !m_lighting
        || m_lighting->dry_shadow_vertex(std::string(shaders::shadow_depth_vert))
               == shaders::shadow_depth_vert;

    if (gl::enhanced_rendering_available() && position_only) {
        for (const auto model : m_opaque) {
            m_shadow_geometry[model] =
                prepare_shadow_geometry(m_static_shadow_ranges[model][1], level.vertices, indices);
        }
    }

    m_vertex_count = level.vertices.size();
    glGenBuffers(1, &m_vertices);
    glBindBuffer(GL_ARRAY_BUFFER, m_vertices);
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(level.vertices.size() * sizeof(Vertex)),
        level.vertices.data(),
        GL_STATIC_DRAW
    );
    // The same positions again, tightly packed (vertex-position-stream).
    std::vector<float> positions;

    positions.reserve(level.vertices.size() * 3);

    for (const Vertex& vertex : level.vertices) {
        positions.insert(positions.end(), std::begin(vertex.position), std::end(vertex.position));
    }

    glGenBuffers(1, &m_positions);
    glBindBuffer(GL_ARRAY_BUFFER, m_positions);
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(positions.size() * sizeof(float)),
        positions.data(),
        GL_STATIC_DRAW
    );
    m_position_stream =
        renderer::render_opt::enabled(renderer::render_opt::Opt::VertexPositionStream);
    // Buffers have no type of their own: the indices are filled through the
    // array target, before any vertex array exists to hold the element binding.
    glGenBuffers(1, &m_indices);
    glBindBuffer(GL_ARRAY_BUFFER, m_indices);
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(indices.size() * sizeof(std::uint32_t)),
        indices.data(),
        GL_STATIC_DRAW
    );

    m_tie_relight_classes = level.tie_relight_classes;
    m_tie_relight = level.tie_relight;
    m_tie_slots = level.tie_slots;
    m_light_colours = level.light_colours;
    m_shrub_relight_classes = level.shrub_relight_classes;
    m_shrub_relight = level.shrub_relight;

    if (!level.light_colours.empty()) {
        const std::size_t rows = (level.light_colours.size() + kLightWidth - 1) / kLightWidth;
        std::vector<std::uint32_t> texels(rows * kLightWidth, 0u);

        std::copy(level.light_colours.begin(), level.light_colours.end(), texels.begin());
        glGenTextures(1, &m_lights);
        glBindTexture(GL_TEXTURE_2D, m_lights);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            GL_RGBA8,
            kLightWidth,
            static_cast<GLsizei>(rows),
            0,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            texels.data()
        );
        glBindTexture(GL_TEXTURE_2D, 0);
        m_light_texels = std::move(texels);
    }

    for (std::size_t layer = 0; layer < kLayerCount; ++layer) {
        build_groups(static_cast<Layer>(layer), level.instances[layer], false);
    }

    m_moby_layout.valid = false;
    ++m_static_generation;
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    // The level's probe bake, found and uploaded by the registered lighting.
    if (m_lighting) {
        m_lighting->load(level);
    }

    // The materials' textures made now, while the level loads, so that its first frames make
    // none (texture-prepare, docs/port/RENDER_PERF.md); off, each is made at its first draw.
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::TexturePrepare)) {
        constexpr double kMiB = 1024.0 * 1024.0;

        const renderer::PreparedTextures made =
            textures.prepare(material_textures(m_materials, m_textures, m_white));
        log::verbose(
            "level textures: {} made at the load, {:.1f} MiB uploaded, {:.1f} MiB with mip chains, "
            "{} batches",
            made.textures,
            static_cast<double>(made.staged_bytes) / kMiB,
            static_cast<double>(made.resident_bytes) / kMiB,
            made.batches
        );
    }

    m_known =
        {level.models.size(),
         level.vertices.size(),
         level.indices.size(),
         level.materials.size(),
         level.images.size()};

    return true;
}

void LevelScene::align_models(LevelData& level) const {
    if (level.models.size() < m_models.size()) {
        level.models.resize(m_models.size());
    }
}

bool LevelScene::add_loaded_models(
    const LevelData& level, renderer::TexturePool& textures, std::string& error
) {
    const std::size_t first = m_models.size();

    if (m_vertices == 0 || m_materials.size() != m_known.materials
        || m_textures.size() != m_known.images || level.models.size() < first
        || level.vertices.size() < m_known.vertices || level.indices.size() < m_known.indices
        || level.materials.size() < m_known.materials || level.images.size() < m_known.images) {
        error = "the level is not the one uploaded, or its models were not aligned";
        return false;
    }

    if (level.models.size() == first) {
        return true;  // nothing was loaded
    }

    // Every index of the new primitives must be one of the vertices loaded since: the chunk is
    // numbered from the first of them.
    const std::size_t first_vertex = m_known.vertices;

    for (std::size_t m = first; m < level.models.size(); ++m) {
        for (const Primitive& p : level.models[m].primitives) {
            const std::size_t end = static_cast<std::size_t>(p.first_index) + p.index_count;

            if (end > level.indices.size() || p.material < 0
                || static_cast<std::size_t>(p.material) >= level.materials.size()) {
                error = std::format("model {} has a primitive that is out of range", m);
                return false;
            }

            for (std::size_t i = p.first_index; i < end; ++i) {
                if (level.indices[i] < first_vertex || level.indices[i] >= level.vertices.size()) {
                    error = std::format("model {} has an index outside its own vertices", m);
                    return false;
                }
            }
        }
    }

    // The new models with their primitives' indices in the chunk's own numbering, in the order
    // the primitives come, then (as upload does for the level) the triangles of the primitives
    // that have a glow vertex copied after them, for the mobys' glow pass.
    std::vector<Model> added(
        level.models.begin() + static_cast<std::ptrdiff_t>(first), level.models.end()
    );
    std::vector<std::uint32_t> indices;

    const auto glow_vertex = [&level](std::size_t absolute) {
        return level.vertices[absolute].light_slot < -1.5f;
    };

    for (Model& model : added) {
        for (Primitive& p : model.primitives) {
            const std::size_t end = static_cast<std::size_t>(p.first_index) + p.index_count;

            p.glow_vertices = std::any_of(
                level.indices.begin() + p.first_index,
                level.indices.begin() + static_cast<std::ptrdiff_t>(end),
                glow_vertex
            );
            p.first_index = static_cast<std::uint32_t>(indices.size());

            for (std::size_t i = end - p.index_count; i < end; ++i) {
                indices.push_back(static_cast<std::uint32_t>(level.indices[i] - first_vertex));
            }
        }
    }

    for (Model& model : added) {
        for (Primitive& p : model.primitives) {
            const std::size_t end = static_cast<std::size_t>(p.first_index) + p.index_count;

            if (!p.glow_vertices || p.index_count % 3 != 0) {
                continue;
            }

            const auto glow_first = static_cast<std::uint32_t>(indices.size());

            for (std::size_t t = p.first_index; t < end; t += 3) {
                const std::array<std::uint32_t, 3> triangle{
                    indices[t], indices[t + 1], indices[t + 2]
                };

                if (std::any_of(triangle.begin(), triangle.end(), [&](std::uint32_t v) {
                        return glow_vertex(first_vertex + v);
                    })) {
                    indices.insert(indices.end(), triangle.begin(), triangle.end());
                }
            }

            const auto count = static_cast<std::uint32_t>(indices.size()) - glow_first;

            if (count == p.index_count) {
                indices.resize(glow_first);  // every triangle glows: the primitive's own serve
                continue;
            }

            p.glow_first = glow_first;
            p.glow_count = count;
        }
    }

    // The new materials and their textures.
    const std::size_t first_material = m_materials.size();

    m_materials.insert(
        m_materials.end(),
        level.materials.begin() + static_cast<std::ptrdiff_t>(m_known.materials),
        level.materials.end()
    );
    add_textures(level, m_known.images, textures);

    if (renderer::render_opt::enabled(renderer::render_opt::Opt::TexturePrepare)) {
        const std::vector<Material> made(
            m_materials.begin() + static_cast<std::ptrdiff_t>(first_material), m_materials.end()
        );
        textures.prepare(material_textures(made, m_textures, m_white));
    }

    // The chunk's buffers, written once like the level's.
    std::uint32_t chunk = 0;
    const std::size_t vertex_count = level.vertices.size() - first_vertex;

    if (vertex_count != 0) {
        MeshBuffers buffers;

        buffers.first_vertex = first_vertex;
        buffers.vertex_count = vertex_count;
        buffers.index_count = indices.size();
        glGenBuffers(1, &buffers.vertices);
        glBindBuffer(GL_ARRAY_BUFFER, buffers.vertices);
        glBufferData(
            GL_ARRAY_BUFFER,
            static_cast<GLsizeiptr>(vertex_count * sizeof(Vertex)),
            level.vertices.data() + first_vertex,
            GL_STATIC_DRAW
        );
        std::vector<float> positions;

        positions.reserve(vertex_count * 3);

        for (std::size_t v = first_vertex; v < level.vertices.size(); ++v) {
            positions.insert(
                positions.end(),
                std::begin(level.vertices[v].position),
                std::end(level.vertices[v].position)
            );
        }

        glGenBuffers(1, &buffers.positions);
        glBindBuffer(GL_ARRAY_BUFFER, buffers.positions);
        glBufferData(
            GL_ARRAY_BUFFER,
            static_cast<GLsizeiptr>(positions.size() * sizeof(float)),
            positions.data(),
            GL_STATIC_DRAW
        );
        glGenBuffers(1, &buffers.indices);
        glBindBuffer(GL_ARRAY_BUFFER, buffers.indices);
        glBufferData(
            GL_ARRAY_BUFFER,
            static_cast<GLsizeiptr>(indices.size() * sizeof(std::uint32_t)),
            indices.data(),
            GL_STATIC_DRAW
        );
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        m_chunks.push_back(buffers);
        chunk = static_cast<std::uint32_t>(m_chunks.size());
    }

    // What upload keeps per model, for the new ones: a model of the live layer is its own opaque
    // copy (m_opaque), and the static layers' tables (shadow geometry and its ranges) are not
    // read for it.
    for (std::size_t n = m_opaque.size(); n < first; ++n) {
        m_opaque.push_back(static_cast<std::uint32_t>(n));
    }

    m_model_chunk.resize(first, 0);

    for (std::size_t k = 0; k < added.size(); ++k) {
        const auto model = static_cast<std::uint32_t>(first + k);
        std::vector<bool> solid_primitives;

        for (const Primitive& p : added[k].primitives) {
            bool solid = std::size_t(p.first_index) + p.index_count <= indices.size();

            for (std::size_t i = p.first_index;
                 solid && i < std::size_t(p.first_index) + p.index_count;
                 ++i) {
                const Vertex& vertex = level.vertices[first_vertex + indices[i]];

                solid = std::isfinite(vertex.colour[3]) && vertex.colour[3] >= 0.5f;
            }

            solid_primitives.push_back(solid);
        }

        std::uint8_t prepass = 0;

        for (const Primitive& p : added[k].primitives) {
            const Material& material = m_materials[static_cast<std::size_t>(p.material)];

            if (p.index_count && !material.metal) {
                prepass |= material.cutout ? 2u : 1u;
            }
        }

        std::array<std::vector<ShadowDrawRange>, 2> ranges;
        std::uint8_t coverage = 0;

        for (unsigned solid = 0; solid < 2; ++solid) {
            ranges[solid] = prepare_shadow_draws(
                added[k].primitives, m_materials, solid_primitives, solid != 0
            );
        }

        for (const ShadowDrawRange& range : ranges[1]) {
            coverage |= range.solid ? 2 : 1;
        }

        // The material slots the model's primitives use (the table upload fills for the level; the
        // opaque copies upload appended after it are never looked up, so they stay empty).
        m_classic_materials.resize(model);
        auto& classic = m_classic_materials.emplace_back();

        for (const Primitive& p : added[k].primitives) {
            classic.slots.push_back(p.material);
        }

        std::ranges::sort(classic.slots);
        classic.slots.erase(std::ranges::unique(classic.slots).begin(), classic.slots.end());

        for (int slot : classic.slots) {
            const auto& material = m_materials[static_cast<std::size_t>(slot)];

            classic.cutout |= material.cutout && !material.metal;
            classic.metal |= material.metal;
        }

        m_models.push_back(std::move(added[k]));
        m_opaque.push_back(model);
        m_model_chunk.push_back(chunk);
        m_shadow_solid_primitives.push_back(std::move(solid_primitives));
        m_prepass_coverage.push_back(prepass);
        m_static_shadow_ranges.push_back(std::move(ranges));
        m_static_shadow_coverage.push_back(coverage);
        m_shadow_geometry.emplace_back();
    }

    m_pvs_models.resize(m_models.size());

    m_known =
        {level.models.size(),
         level.vertices.size(),
         level.indices.size(),
         level.materials.size(),
         level.images.size()};

    return true;
}

// ---- Instance groups ----

// ---- World drawing ----

void LevelScene::draw_mobys(
    const std::vector<Instance>& instances,
    const renderer::FrameInput& input,
    renderer::RenderState& state
) {
    auto& groups = m_groups[static_cast<std::size_t>(Layer::Mobys)];
    auto& idle = m_idle[static_cast<std::size_t>(Layer::Mobys)];
    std::vector<Group> own;

    own.swap(groups);
    std::vector<Instance> with_depth;

    build_groups(Layer::Mobys, with_fade_depth(instances, with_depth), true);
    draw_layer(Layer::Mobys, input, state, "menu mobys", false);
    idle.insert(
        idle.end(), std::make_move_iterator(groups.begin()), std::make_move_iterator(groups.end())
    );
    groups.swap(own);
}

void LevelScene::release_textures(renderer::TexturePool& textures) {
    // An image that failed to load shares m_white, and remove() ignores a handle freed already.
    for (const renderer::TextureHandle texture : m_textures) {
        textures.remove(texture);
    }

    textures.remove(m_white);
    m_textures.clear();
    m_variants.clear();
    m_white = 0;
}

void LevelScene::release() {
    m_point_emitters.clear();
    m_culling_lines.reset();
    m_culling_lines_failed = false;
#if defined(OPENRAC_VULKAN)
    // The registered static instances go with the level (once the frames reading them retire).
    vkgl::gpu_release_instances();
#endif
    m_motion_records.release();
    m_motion_records_ready = false;
    m_motion_words.data().clear();
    m_motion_batches.clear();
    m_motion_groups.clear();

    for (auto& map : m_sun_maps) {
        release_target(map);
    }

    m_sun_enabled = m_sun_ready = false;
    m_drawn_cascades = {};
    m_kept_cascades = 0;
    glDeleteVertexArrays(1, &m_shadow_compact.vao);
    glDeleteBuffers(1, &m_shadow_compact.instances);
    m_shadow_compact = {};

    for (Group& compact : m_chunk_shadow_compact) {
        glDeleteVertexArrays(1, &compact.vao);
        glDeleteBuffers(1, &compact.instances);
    }

    m_chunk_shadow_compact.clear();
    m_shadow_survivors.clear();
    m_sun_culling = {};
    release_target(m_hero_map);
    m_hero_depth.release();
    m_shadow_solid.release();
    m_atlas_depth.release();
    m_atlas_solid.release();

    for (auto* shaders : {&m_dry_shadow, &m_dry_atlas}) {
        for (auto& shader : *shaders) {
            shader.release();
        }
    }

    release_target(m_shadow_atlas);
    m_shadow_atlas_active = false;
    release_target(m_static_shadow);
    m_static_keys = {};
    release_scrolling_shadows();
    m_moby_layout.valid = false;

    for (auto& bucket : m_shadow_draws) {
        bucket.clear();
    }

    m_shadow_solid_primitives.clear();
    m_static_shadow_ranges.clear();
    m_static_shadow_coverage.clear();
    m_prepass_coverage.clear();
    m_shadow_geometry.clear();
    m_hero_enabled = m_hero_ready = false;
    m_hero_logged_airborne.reset();
    m_hero_transition = {};
    m_hero_centre.reset();
    m_wetness_hero.reset();

    // Only registered lighting has GL objects to free.
    if (m_lighting) {
        m_lighting->release();
    }

    release_rigid_depth_programs();
    m_surface_depth.release();
    m_surface_depth_solid.release();
    m_early_capable = false;

    if (m_palette != 0) {
        glDeleteTextures(1, &m_palette);
        m_palette = 0;
    }

    m_palette_rows = 0;

    for (auto* all : {&m_groups, &m_idle}) {
        for (auto& groups : *all) {
            for (Group& g : groups) {
                glDeleteVertexArrays(1, &g.vao);
                glDeleteBuffers(1, &g.instances);
                glDeleteVertexArrays(1, &g.camera_vao);
                glDeleteBuffers(1, &g.camera_instances);
                glDeleteVertexArrays(1, &g.pvs_vao);
                glDeleteBuffers(1, &g.pvs_instances);
            }

            groups.clear();
        }
    }

    if (m_vertices != 0) {
        glDeleteBuffers(1, &m_vertices);
        m_vertices = 0;
    }

    if (m_positions != 0) {
        glDeleteBuffers(1, &m_positions);
        m_positions = 0;
        m_position_stream = false;
    }

    if (m_indices != 0) {
        glDeleteBuffers(1, &m_indices);
        m_indices = 0;
    }

    for (const MeshBuffers& chunk : m_chunks) {
        glDeleteBuffers(1, &chunk.vertices);
        glDeleteBuffers(1, &chunk.positions);
        glDeleteBuffers(1, &chunk.indices);
    }

    m_chunks.clear();
    m_model_chunk.clear();
    m_known = {};

    if (m_lights != 0) {
        glDeleteTextures(1, &m_lights);
        m_lights = 0;
    }

    m_light_texels.clear();
    m_light_dirty.clear();
    m_mesh.release();
    m_probe_fallback.release();
    m_probe_fallback_solid.release();
    m_static_translucent.release();
    m_static_translucent_full.release();
    m_static_translucent_early.release();
    m_colour_opaque.release();
    m_early_colour_opaque.release();

    for (auto& shader : m_colour_specialised) {
        shader.release();
    }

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
    m_camera_survivors.clear();
    m_camera_culling = {};
    m_pvs = {};
    m_camera_visibility = {};

    for (auto& model : m_pvs_models) {
        glDeleteBuffers(1, &model.indices);
    }

    m_pvs_models.clear();
    m_terrain_far.clear();
    m_terrain_chunk = -1;
    m_cpu_indices.clear();

    for (auto& repair : m_repaired_winding) {
        glDeleteBuffers(1, &repair.buffer);
    }

    m_repaired_winding.clear();
    // Nothing to choose from until the next level (choose_scenery).
    m_scenery = {};
    m_moved = {};
    m_moved_count = 0;
    m_shrub_draws.clear();
    m_shrub_billboards.clear();
    m_shrub_colours.clear();
    m_animated_base.clear();
    m_spins.clear();
    m_sky.release();
}

void LevelScene::set_fog(
    const std::array<float, 3>& colour, float near_depth, float far_depth, float near_f, float far_f
) {
    // UpdateViewContext's terms, clamped as the programs clamp them (renderer/world/fog.h). Equal
    // depths or a fog that fogs nothing (far F 255) leave it off.
    const auto params = renderer::world::scene_fog_params(near_depth, far_depth, near_f, far_f);

    if (!params) {
        m_fog_colour = {colour[0], colour[1], colour[2], 0.0f};
        return;
    }

    m_fog_colour = {colour[0], colour[1], colour[2], 1.0f};
    m_fog_params = *params;
}

bool LevelScene::batches_opaque_colour() const {
#if defined(OPENRAC_VULKAN)
    static const bool& off = stats::probe(
        "OPENRAC_OPAQUE_COLOUR_BATCH_OFF", "Reference: opaque colour in per-layer order"
    );
    return !off && m_colour_opaque.id() && gpu_driven() && vkgl::gpu_materials_active();
#else
    return false;
#endif
}

bool LevelScene::colour_blend_barrier(Layer layer) const {
    // Mobys may have glow, effects or metal passes. Static cutout materials
    // also draw their translucent texels after their opaque texels.
    if (layer == Layer::Mobys) {
        return true;
    }

    for (const auto& group : m_groups[static_cast<std::size_t>(layer)]) {
        if (!group.count) {
            continue;
        }

        for (const auto& primitive : m_models[group.model].primitives) {
            const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];

            if (material.cutout || material.metal || group.blend
                || (m_lighting && m_lighting->material_glass(group.model, primitive.material))) {
                return true;
            }
        }
    }

    return false;
}

std::vector<Instance> LevelScene::animated_instances(double seconds) const {
    std::vector<Instance> result = m_animated_base;

    if (!std::isfinite(seconds)) {
        return result;
    }

    constexpr double tau = 6.2831853071795864769;

    for (const SpinAnimation& spin : m_spins) {
        if (spin.instance >= result.size()) {
            continue;
        }

        const double angle = std::remainder(
            static_cast<double>(spin.radians_per_second) * seconds + spin.phase, tau
        );
        const float c = std::cos(static_cast<float>(angle));
        const float s = std::sin(static_cast<float>(angle));
        const float t = 1.0f - c;
        const float x = spin.axis[0], y = spin.axis[1], z = spin.axis[2];
        Mat4 rotation = renderer::identity();

        rotation[0] = c + x * x * t;
        rotation[4] = x * y * t - z * s;
        rotation[8] = x * z * t + y * s;
        rotation[1] = y * x * t + z * s;
        rotation[5] = c + y * y * t;
        rotation[9] = y * z * t - x * s;
        rotation[2] = z * x * t - y * s;
        rotation[6] = z * y * t + x * s;
        rotation[10] = c + z * z * t;
        const Mat4& base = m_animated_base[spin.instance].matrix;
        // The editor-authored axis is in world coordinates. Rotate the basis around the
        // instance's origin while leaving its translation intact.
        Mat4 spun = renderer::multiply(rotation, base);

        spun[12] = base[12];
        spun[13] = base[13];
        spun[14] = base[14];

        if (spin.move_distance != 0.0f) {
            const double move_angle = std::remainder(
                static_cast<double>(spin.move_radians_per_second) * seconds + spin.move_phase, tau
            );
            const float offset = spin.move_distance * std::sin(static_cast<float>(move_angle));

            for (std::size_t axis = 0; axis < 3; ++axis) {
                spun[12 + axis] += spin.move_axis[axis] * offset;
            }
        }

        result[spin.instance].matrix = spun;
    }

    return result;
}

bool LevelScene::terrain_primitive_visible(
    const Primitive& primitive, const Pvs::Mask& mask
) const {
    if (primitive.terrain_fragment >= 0 && m_terrain_chunk >= 0
        && primitive.terrain_chunk != m_terrain_chunk) {
        return false;
    }

    const auto fragment = static_cast<std::size_t>(primitive.terrain_fragment);

    return (fragment >= m_terrain_far.size() || !m_terrain_far[fragment])
           && Pvs::visible(mask, primitive.occlusion);
}

// Builds a compact stream only when the terrain visibility mask changes.
const LevelScene::PvsModel& LevelScene::prepare_terrain_indices(
    std::uint32_t model, const Pvs::Mask& mask
) {
    auto& cached = m_pvs_models[model];

    if (!cached.valid || cached.mask != mask) {
        cached.primitives.clear();
        cached.rejected = 0;
        cached.index_bytes = 0;
        std::vector<std::uint32_t> visible_indices;

        for (const auto& primitive : m_models[model].primitives) {
            if (!terrain_primitive_visible(primitive, mask)) {
                ++cached.rejected;
                continue;
            }

            auto kept = primitive;

            kept.first_index = static_cast<std::uint32_t>(visible_indices.size());
            visible_indices.insert(
                visible_indices.end(),
                m_cpu_indices.begin() + primitive.first_index,
                m_cpu_indices.begin() + primitive.first_index + primitive.index_count
            );
            cached.primitives.push_back(kept);
        }

        if (cached.rejected && !visible_indices.empty()) {
            if (!cached.indices) {
                glGenBuffers(1, &cached.indices);
            }

            cached.index_bytes = visible_indices.size() * sizeof(std::uint32_t);
            glBindBuffer(GL_ARRAY_BUFFER, cached.indices);
            glBufferData(
                GL_ARRAY_BUFFER,
                static_cast<GLsizeiptr>(cached.index_bytes),
                visible_indices.data(),
                GL_DYNAMIC_DRAW
            );
            glBindBuffer(GL_ARRAY_BUFFER, 0);
        }

        cached.mask = mask;
        cached.valid = true;
    }

    return cached;
}

// Prepares sources available to a layer's existing material and visibility passes.
renderer::RasterInputs LevelScene::classic_colour_inputs(
    Layer layer, renderer::RenderState& state, const renderer::GpuCullView& view, bool inspection
) {
    const auto index = static_cast<std::size_t>(layer);
    const bool mobys = layer == Layer::Mobys;

    const bool authored =
        !state.depth_prepass && m_lighting && m_lighting->enhanced_materials_enabled();
    m_classic_geometry.clear();
    m_classic_textures.clear();
    m_classic_material_images.clear();
    const auto buffer = [&](unsigned name, std::size_t bytes, bool instanced = false) {
        if (name && bytes) {
            m_classic_geometry.push_back({name, bytes, instanced});
        }
    };
    buffer(m_vertices, m_vertex_count * sizeof(Vertex));

    // Both position layouts share the same mesh data, but only an enabled stream is bound.
    if (m_position_stream) {
        buffer(m_positions, m_vertex_count * 3 * sizeof(float));
    }

    buffer(m_indices, m_cpu_indices.size() * sizeof(std::uint32_t));

    for (std::size_t i = 0; i < m_groups[index].size(); ++i) {
        const auto& group = m_groups[index][i];

        if (!group.count || !m_colour_visible[index][i]) {
            continue;
        }

        const auto& materials = m_classic_materials[group.model];

        if (!state.depth_prepass && group.model < m_repaired_winding.size()) {
            const auto& repair = m_repaired_winding[group.model];

            buffer(repair.buffer, repair.bytes);
        }

        // Vulkan's GPU-driven draws bind the output of the culler in the backend.
        // CPU draws select the same prepared stream as the VAO in draw_visible_layer.
        if (!group.gpu_camera) {
            const int camera_count = view.plane_count ? group.camera_count : 0;

            // Only the late cutout and metal draws use the wider visibility when culling.
            const bool draws_broad =
                mobys ? !m_sweep_moby_blended_off && (materials.metal || authored)
                      : !m_sweep_translucent_off && (materials.cutout || authored);
            const int pvs_count =
                !view.plane_count || (!state.depth_prepass && !inspection && draws_broad)
                    ? group.pvs_count
                    : 0;

            if (!camera_count && !pvs_count) {
                continue;
            }

            buffer(
                camera_count == group.count ? group.instances : group.camera_instances,
                static_cast<std::size_t>(camera_count) * sizeof(InstanceData),
                true
            );
            buffer(
                pvs_count == group.count ? group.instances : group.pvs_instances,
                static_cast<std::size_t>(pvs_count) * sizeof(InstanceData),
                true
            );
        }

        // The opaque model has reordered indices but uses the same set of materials.
        if (layer == Layer::Terrain && view.use_pvs) {
            const auto& original = prepare_terrain_indices(group.model, view.pvs);

            buffer(original.indices, original.index_bytes);

            if (group.model < m_opaque.size() && m_opaque[group.model] != group.model) {
                const auto& sorted = prepare_terrain_indices(m_opaque[group.model], view.pvs);

                buffer(sorted.indices, sorted.index_bytes);
            }
        }

        for (int slot : materials.slots) {
            const auto& original = m_materials[static_cast<std::size_t>(slot)];

            if (state.depth_prepass && (original.metal || (!mobys && !original.cutout))) {
                continue;
            }

            const auto& material = m_lighting && !state.depth_prepass
                                       ? m_lighting->resolve_material(group.model, slot, original)
                                       : original;
            m_classic_material_images.push_back(
                material.image >= 0 ? m_textures[static_cast<std::size_t>(material.image)] : m_white
            );
        }
    }

    std::ranges::sort(m_classic_geometry, {}, &renderer::RasterBuffer::name);
    const auto distinct_buffers =
        std::ranges::unique(m_classic_geometry, {}, &renderer::RasterBuffer::name);
    m_classic_geometry.erase(distinct_buffers.begin(), distinct_buffers.end());
    std::ranges::sort(m_classic_material_images);
    const auto unique = std::ranges::unique(m_classic_material_images);

    m_classic_material_images.erase(unique.begin(), unique.end());

    for (auto image : m_classic_material_images) {
        const auto [name, mips] = state.textures.prepare_draw_texture(image);
        m_classic_textures.push_back({name, mips});
    }

    m_classic_textures.push_back({m_lights});

    if (layer == Layer::Mobys) {
        m_classic_textures.push_back({m_palette});
    }

    if (!state.depth_prepass) {
        m_classic_textures.push_back({state.surface_lighting.ambient_visibility});
    }

    return {m_classic_geometry, m_classic_textures, renderer::ColourAttachments::ColourDepth};
}

bool LevelScene::colour_material_visible(
    const Primitive& primitive, const Material& material, std::uint32_t model, bool authored
) const {
    const bool original =
        authored && m_lighting->material_original(model, primitive.appearance_slot());
    return material_pass_visible(primitive, material, authored, original);
}

LevelScene::PreparedLayerColour LevelScene::prepare_layer_colour(
    Layer layer,
    const renderer::FrameInput& input,
    renderer::RenderState& state,
    const renderer::GpuCullView& view,
    bool inspection,
    bool colour_batch
) {
    const auto index = static_cast<std::size_t>(layer);

    m_classic_geometry.clear();
    m_classic_textures.clear();
    m_moby_effect_geometry.clear();
    m_moby_effect_textures.clear();
    m_moby_overlay_geometry.clear();
    m_moby_overlay_textures.clear();
    m_prepared_materials.clear();
    m_prepared_draw_groups.clear();
    PreparedLayerColour prepared{};
    const bool mobys = layer == Layer::Mobys;
    const bool profile = profiles_moby_colour(layer);

    using Clock = std::chrono::steady_clock;
    Clock::duration material_time{};
    const bool solid = mobys || !colour_batch || state.opaque_colour_phase == 0;
    const bool cutout = !mobys && (!colour_batch || state.opaque_colour_phase == 1);

    const bool translucent =
        !mobys && (!colour_batch || state.opaque_colour_phase < 0) && !m_sweep_translucent_off;
    const bool authored = m_lighting && m_lighting->enhanced_materials_enabled();
    const bool enhanced = enhanced_rendering_available();
    const bool terrain_pvs = layer == Layer::Terrain && view.use_pvs;
    const auto moby_steps = moby_colour_steps(input.opaque_effects);

    const bool skip_non_glow =
        renderer::render_opt::enabled(renderer::render_opt::Opt::MobyGlowSkip);
    unsigned moby_passes = 0, opaque_glow_passes = 0, glow_only_passes = 0;
    unsigned moby_translucent_pass = 0;
    unsigned moby_overlay_pass = 0;

    unsigned effect_passes = 0, additive_passes = 0, billboard_passes = 0,
             effect_winding_passes = 0;

    if (mobys) {
        for (std::size_t i = 0; i < moby_steps.size(); ++i) {
            const auto& step = moby_steps[i];
            const bool glow = step.pass == kMobyGlow;
            const bool effects = step.pass == kMobyEffects;
            const bool blended = step.pass == kMobyTranslucent;
            const bool opaque = step.pass == kMobySolid || step.opacity_split > 0;

            if ((blended ? m_sweep_translucent_off : !opaque && m_sweep_moby_blended_off)
                || !runs_colour_step(colour_batch, state.opaque_colour_phase, opaque, false)) {
                continue;
            }

            const unsigned bit = 1u << i;

            if (step.pass == kMobyMetal) {
                moby_overlay_pass = bit;
                continue;
            }

            if (effects) {
                effect_passes |= bit;

                if (runs_moby_effect_step(step, 2)) {
                    additive_passes |= bit;
                }

                if (runs_moby_effect_step(step, 5)) {
                    billboard_passes |= bit;
                }

                if (sorts_moby_effect_faces(step, 1)) {
                    effect_winding_passes |= bit;
                }

                continue;
            }

            moby_passes |= bit;

            if (blended) {
                moby_translucent_pass = bit;
            }

            if (glow && step.opacity_split > 0) {
                opaque_glow_passes |= bit;
            }

            if (glow && (skip_non_glow || step.opacity_split > 0)) {
                glow_only_passes |= bit;
            }
        }
    }

    for (std::size_t i = 0; i < m_groups[index].size(); ++i) {
        auto& draw_group = m_prepared_draw_groups.emplace_back(m_prepared_materials.size());
        auto& group = m_groups[index][i];

        if (!m_colour_visible[index][i] || (!mobys && group.blend != 0)) {
            continue;
        }

        const int opaque_count = view.plane_count ? group.camera_count : group.pvs_count;

        const int translucent_count =
            view.plane_count && inspection ? group.camera_count : group.pvs_count;
        unsigned opaque_passes =
            opaque_count ? (solid ? kSolidPass : 0u) | (cutout ? kCutoutPass : 0u) : 0u;

        if (mobys && opaque_count) {
            switch (group.blend) {
                case 0:
                    opaque_passes = moby_passes;
                    break;
                case 2:
                    opaque_passes = additive_passes;
                    break;
                case 5:
                    opaque_passes = billboard_passes;
                    break;
                default:
                    opaque_passes = effect_passes;
                    break;
            }

            if ((opaque_passes & opaque_glow_passes) && !group.cpu_instances.empty()
                && std::ranges::none_of(group.cpu_instances, [](const InstanceData& instance) {
                       return instance.moby_ambient[3] > .5f;
                   })) {
                opaque_passes &= ~opaque_glow_passes;
            }
        }

        const unsigned blended_pass = translucent && translucent_count ? kBlendedPass : 0u;
        // Chrome and glass use the broader PVS population unless inspecting the camera frustum.
        const unsigned overlay_pass = translucent_count ? moby_overlay_pass : 0u;

        if (!(opaque_passes | blended_pass | overlay_pass)) {
            continue;
        }

        // Ordinary moby passes and the effects passes use disjoint blend groups.
        const bool effect_group = group.blend != 0;
        auto& geometry = effect_group ? m_moby_effect_geometry : m_classic_geometry;
        auto& textures = effect_group ? m_moby_effect_textures : m_classic_textures;

        m_prepared_material_slots.clear();
        const auto gather_slots = [&](std::span<const Primitive> primitives,
                                      unsigned passes,
                                      bool filter_terrain) {
            for (const auto& primitive : primitives) {
                if (filter_terrain && !terrain_primitive_visible(primitive, view.pvs)) {
                    ++prepared.rejected_primitives;
                    continue;
                }

                const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];

                if (primitive.index_count == 0
                    || !colour_material_visible(primitive, material, group.model, authored)) {
                    continue;
                }

                const bool glass =
                    authored && m_lighting->material_glass(group.model, primitive.material);
                unsigned active = passes;

                if (mobys) {
                    if (glass || material.metal) {
                        active &= moby_overlay_pass;
                    } else {
                        active &= ~moby_overlay_pass;

                        if (!primitive.glow_vertices) {
                            active &= ~glow_only_passes;
                        }

                        if (!material.cutout) {
                            active &= ~moby_translucent_pass;
                        }
                    }
                } else {
                    active &= glass             ? kBlendedPass
                              : material.metal  ? 0u
                              : material.cutout ? kCutoutPass | kBlendedPass
                                                : kSolidPass;
                }

                draw_group.passes |= active;

                if (active
                    && (m_prepared_material_slots.empty()
                        || m_prepared_material_slots.back() != primitive.material)) {
                    m_prepared_material_slots.push_back(primitive.material);
                }
            }
        };
        const bool sort_effect_faces =
            (opaque_passes & effect_winding_passes) && (group.blend == 1 || group.blend == 3);
        const bool sort_faces =
            blended_pass || (opaque_passes & moby_translucent_pass) || sort_effect_faces;
        const auto* repair = (sort_faces || overlay_pass) && input.transparent_back_faces_first
                                     && group.model < m_repaired_winding.size()
                                     && m_repaired_winding[group.model].buffer
                                 ? &m_repaired_winding[group.model]
                                 : nullptr;

        if (terrain_pvs) {
            const auto gather_compact = [&](std::uint32_t model, unsigned passes) {
                const auto& cached = prepare_terrain_indices(model, view.pvs);
                prepared.rejected_primitives +=
                    static_cast<std::uint64_t>(cached.rejected) * std::popcount(passes);

                if (cached.index_bytes) {
                    geometry.push_back({cached.indices, cached.index_bytes});
                }

                gather_slots(cached.primitives, passes, false);
            };

            // The solid and cutout rounds use material-sorted indices. The translucent
            // round keeps the original order, or filters repaired winding in place.
            if (opaque_passes) {
                gather_compact(
                    group.model < m_opaque.size() ? m_opaque[group.model] : group.model,
                    opaque_passes
                );
            }

            if (blended_pass) {
                if (repair) {
                    gather_slots(m_models[group.model].primitives, blended_pass, true);
                } else {
                    gather_compact(group.model, blended_pass);
                }
            }
        } else {
            gather_slots(
                m_models[group.model].primitives, opaque_passes | blended_pass | overlay_pass, false
            );
        }

        if (m_prepared_material_slots.empty()) {
            continue;
        }

        prepared.passes |= draw_group.passes;
        std::ranges::sort(m_prepared_material_slots);
        const auto unique = std::ranges::unique(m_prepared_material_slots);

        m_prepared_material_slots.erase(unique.begin(), unique.end());

        const auto buffers = buffers_of(group.model);

        const auto gather_geometry = [&](auto& inputs, bool camera, bool broad, bool winding) {
            inputs.push_back({buffers.vertices, buffers.vertex_count * sizeof(Vertex)});
            inputs.push_back({buffers.indices, buffers.index_count * sizeof(std::uint32_t)});

            if (m_position_stream && buffers.positions) {
                inputs.push_back({buffers.positions, buffers.vertex_count * 3 * sizeof(float)});
            }

            if (repair && winding) {
                inputs.push_back({repair->buffer, repair->bytes});
            }

            if (group.gpu_camera) {
                // The indirect backend owns the GPU streams and their compute-to-draw barriers.
                if (broad && !group.gpu_pvs) {
                    auto broad_view = view;

                    broad_view.plane_count = 0;
                    group.gpu_pvs = gpu_batch(group, broad_view);
                }

                return;
            }

            if (camera) {
                inputs.push_back(
                    {group.camera_count == group.count ? group.instances : group.camera_instances,
                     static_cast<std::size_t>(group.camera_count) * sizeof(InstanceData),
                     true}
                );
            }

            if (broad) {
                inputs.push_back(
                    {group.pvs_count == group.count ? group.instances : group.pvs_instances,
                     static_cast<std::size_t>(group.pvs_count) * sizeof(InstanceData),
                     true}
                );
            }
        };

        if (draw_group.passes & ~moby_overlay_pass) {
            const bool camera =
                view.plane_count && ((draw_group.passes & opaque_passes) || inspection);
            const bool broad =
                !view.plane_count || ((draw_group.passes & blended_pass) && !inspection);
            gather_geometry(geometry, camera, broad, sort_faces);
        }

        if (draw_group.passes & moby_overlay_pass) {
            const bool camera = view.plane_count && inspection;

            gather_geometry(m_moby_overlay_geometry, camera, !camera, true);
        }

        const auto material_start = profile ? Clock::now() : Clock::time_point{};

        for (const int slot : m_prepared_material_slots) {
            const auto& original = m_materials[static_cast<std::size_t>(slot)];
            const bool glass = mobys && authored && m_lighting->material_glass(group.model, slot);

            auto& material_textures =
                mobys && (glass || original.metal) ? m_moby_overlay_textures : textures;
            const auto& material =
                m_lighting ? m_lighting->resolve_material(group.model, slot, original) : original;
            const auto texture = material.image >= 0 ? m_textures[material.image] : m_white;

            const auto colours = state.textures.prepare_texture_colours(
                texture, input.texture_filter, !material.clamp_s, !material.clamp_t
            );
            unsigned emission = 0;

            if (enhanced) {
                const auto image =
                    material.emission_image >= 0 ? m_textures[material.emission_image] : m_white;
                emission = state.textures.gl_texture(image);
                material_textures.push_back({emission, 1, "material emission"});
            }

            material_textures.push_back({colours.source, 1, "material colour"});

            if (colours.upscaled) {
                material_textures.push_back({colours.upscaled, 1, "upscaled material colour"});
            }

            m_prepared_materials.push_back(
                {slot,
                 &material,
                 m_lighting ? m_lighting->material_variant(group.model, slot) : 0,
                 colours,
                 emission,
                 glass}
            );
        }

        if (profile) {
            material_time += Clock::now() - material_start;
        }
    }

    m_prepared_draw_groups.emplace_back(m_prepared_materials.size());
    const auto finish_inputs = [&](auto& geometry, auto& textures) -> renderer::RasterInputs {
        std::ranges::sort(geometry, {}, &renderer::RasterBuffer::name);
        const auto buffers = std::ranges::unique(geometry, {}, &renderer::RasterBuffer::name);
        geometry.erase(buffers.begin(), buffers.end());
        textures.push_back({m_lights, 1, "light sets"});
        textures.push_back({state.surface_lighting.ambient_visibility, 1, "ambient visibility"});

        if (mobys && m_palette) {
            textures.push_back({m_palette, 1, "moby joint palette"});
        }

        std::ranges::sort(textures, {}, &renderer::RasterTexture::name);
        const auto images = std::ranges::unique(textures, {}, &renderer::RasterTexture::name);
        textures.erase(images.begin(), images.end());
        return {geometry, textures, renderer::ColourAttachments::ColourDepth};
    };
    prepared.inputs = finish_inputs(m_classic_geometry, m_classic_textures);

    if (prepared.passes & effect_passes) {
        prepared.effect_inputs = finish_inputs(m_moby_effect_geometry, m_moby_effect_textures);
    }

    if (prepared.passes & moby_overlay_pass) {
        prepared.overlay_inputs = finish_inputs(m_moby_overlay_geometry, m_moby_overlay_textures);
    }

    if (profile) {
        // One sample per colour round, independent of the number of visible groups.
        static constexpr const char* names[] = {
            "mobys material setup phase 0 ms",
            "mobys material setup phase 1 ms",
            "mobys material setup late ms",
        };
        const int phase = state.opaque_colour_phase;

        stats::add_gauge(
            names[phase < 0 ? 2 : phase],
            std::chrono::duration<double, std::milli>(material_time).count()
        );
    }

    return prepared;
}

// Draws a layer, sharing camera visibility between passes only while its inputs remain current.
void LevelScene::draw_layer(
    Layer layer,
    const renderer::FrameInput& input,
    renderer::RenderState& state,
    std::string_view pass_name,
    bool world_view
) {
    sync_position_stream();

    if (m_lighting) {
        m_lighting->prepare_deformation(input, *this);
    }

    if (layer == Layer::Mobys && m_lighting) {
        m_lighting->prepare_wetness(input, m_palette, m_wetness_hero);
    }

    // Sky owns one scoped shadow/atmosphere/colour plan; levels without sky prepare transport at terrain.
    if (layer == Layer::Sky) {
        render_sky(input, state);
        return;
    }

    // A missing sky bucket must still prepare the same transport before world colour.
    if (layer == Layer::Terrain && !state.depth_prepass && !state.atmosphere_prepared) {
        prepare_atmosphere(input, state);
    }

    if (layer == Layer::Terrain && !state.depth_prepass && !state.world_shadows_prepared) {
        prepare_shadows(input, state);
        state.world_shadows_prepared = true;
    }

    const bool colour_batch = !state.depth_prepass && batches_opaque_colour()
                              && (state.opaque_colour_phase >= 0 || state.opaque_colour_batched);
    const bool own_colour_pass =
        !state.depth_prepass && (!pass_name.empty() || !enhanced_rendering_available());
    bool reuse_camera = colour_batch && state.opaque_colour_phase != 0;

    const stats::Scope colour(
        layer_name(layer),
        state.depth_prepass || colour_batch || (own_colour_pass && gl::is_vulkan())
                || layer == Layer::Mobys || layer == Layer::Ties
            ? 0
            : stats::kGpu
    );
    auto& groups = m_groups[static_cast<std::size_t>(layer)];
    auto& camera_counts = m_camera_culling[static_cast<std::size_t>(layer)];

    if (groups.empty()) {
        camera_counts = {};
        return;
    }

    std::optional<stats::Scope> visibility_scope(std::in_place, "camera visibility");
    const auto& cull_camera = input.culling_camera ? *input.culling_camera : input.camera;
    const auto preview = inspection_clip(input);

    const renderer::Mat4 view_projection =
        preview.value_or(renderer::multiply(cull_camera.projection, cull_camera.view));
    const bool inspection = preview.has_value();
    const bool shadow_inspection = inspection && *input.culling_inspection != 0;
    // The static groups the camera does not see are left out: a level's ties and shrubs are
    // hundreds of draws, most of them behind or beside the camera.
    const auto sides = frustum_sides(view_projection);
    std::array<std::array<float, 4>, 6> camera_planes;

    std::copy(sides.begin(), sides.end(), camera_planes.begin());

    for (unsigned k = 0; k < 4; ++k) {
        camera_planes[4][k] = view_projection[k * 4 + 3] + view_projection[k * 4 + 2];
        camera_planes[5][k] = view_projection[k * 4 + 3] - view_projection[k * 4 + 2];
    }

    static const bool& camera_culling_disabled = stats::probe(
        "OPENRAC_CAMERA_INSTANCE_CULL_OFF", "Profiling reference: aggregate-group camera culling"
    );
    // Inspection must show frustum rejection even if a profiling override disables normal culling.
    const bool camera_culling_off = camera_culling_disabled && !inspection;
    auto& visible = m_colour_visible[static_cast<std::size_t>(layer)];

    static const bool& pvs_off =
        stats::probe("OPENRAC_PVS_OFF", "Profiling reference: disable baked camera visibility");
    // Shadow casters can lie outside the gameplay camera's baked visibility set.
    // A camera the game did not make (input.pvs_bypass) sees what the zone mask would cull, so the
    // mask is not applied: ties, shrubs, mobys and terrain, on the CPU and the GPU path alike.
    const bool skip_pvs = pvs_off || shadow_inspection || input.pvs_bypass;
    // A game that gives its own frame mask needs no baked grid (Going Commando's, whose levels
    // have none exported): Pvs::follow takes the game's there.
    const bool use_pvs = !skip_pvs && (!m_pvs.grid.empty() || m_pvs.game.has_value());
    auto pvs_mask = Pvs::all_visible();

    if (use_pvs) {
        pvs_mask = input.keep_pvs_history ? m_pvs.follow(cull_camera.position)
                                          : m_pvs.select(cull_camera.position);
    }

    const bool gpu = gpu_driven();

    const bool cache_visibility =
        gpu && (state.depth_prepass || state.reuse_prepass_depth)
        && renderer::render_opt::enabled(renderer::render_opt::Opt::CameraVisibilityReuse);
    std::uint64_t recording = 0;
#if defined(OPENRAC_VULKAN)
    // Recording identity prevents cached batches surviving a frame or readback flush.
    if (cache_visibility) {
        recording = vkgl::gpu_instance_recording();
    }
#endif
    auto& prepared = m_camera_visibility[static_cast<std::size_t>(layer)];

    // Even a colour round must rebuild if a readback started another recording.
    if (cache_visibility) {
        reuse_camera = recording != 0 && prepared.recording == recording
                       && prepared.clip == view_projection && prepared.mask == pvs_mask
                       && prepared.culling_off == camera_culling_off;
    }

    if (!reuse_camera) {
        camera_counts = {};
        visible.assign(groups.size(), true);
    }

    renderer::GpuCullView gpu_view;

    gpu_view.planes = camera_planes;
    stats::gauge("gpu driven mesh", gpu ? 1 : 0);
    gpu_view.plane_count = camera_culling_off ? 0u : 6u;
    gpu_view.pvs = pvs_mask;
    gpu_view.use_pvs = use_pvs;
    std::uint64_t pvs_rejected = 0;

    if (!reuse_camera) {
        for (std::size_t i = 0; i < groups.size(); ++i) {
            visible[i] = !groups[i].bounded
                         || !(
                             inspection ? outside(camera_planes, groups[i].low, groups[i].high)
                                        : outside(sides, groups[i].low, groups[i].high)
                         );
            auto& group = groups[i];

            group.gpu_camera = group.gpu_pvs = {};

            if (gpu && !visible[i]) {
                camera_counts.candidates += group.count;
                camera_counts.rejected += group.count;
                group.pvs_count = group.count;
                group.camera_count = 0;
                continue;
            }

            if (gpu && visible[i]) {
                group.gpu_camera = gpu_batch(group, gpu_view);
                group.pvs_count = group.camera_count = group.count;
                camera_counts.candidates += group.count;
                camera_counts.submitted +=
                    group.count;  // candidate upper bound; GPU counts are asynchronous
                group.camera_valid = group.pvs_valid = false;
                continue;
            }

            if (!use_pvs) {
                if (!group.pvs_valid || group.pvs_mask != pvs_mask) {
                    group.camera_valid = false;
                }

                group.pvs_count = group.count;
                group.pvs_mask = pvs_mask;
                group.pvs_valid = true;
            } else if (!group.pvs_valid || group.pvs_mask != pvs_mask) {
                m_pvs_survivors.clear();

                for (std::size_t n = 0; n < group.cpu_instances.size(); ++n) {
                    if (group.cpu_instances[n].moby_light[3] > 1.5f
                        || Pvs::visible(pvs_mask, group.occlusion[n])) {
                        m_pvs_survivors.push_back(group.cpu_instances[n]);
                    }
                }

                group.pvs_count = static_cast<int>(m_pvs_survivors.size());

                if (group.pvs_count && group.pvs_count != group.count) {
                    Group compact;

                    if (!group.pvs_vao) {
                        compact = make_group(group.model);
                        group.pvs_vao = compact.vao;
                        group.pvs_instances = compact.instances;
                    } else {
                        compact.vao = group.pvs_vao;
                        compact.instances = group.pvs_instances;
                    }

                    fill_group(compact, m_pvs_survivors, GL_STREAM_DRAW);
                }

                group.pvs_mask = pvs_mask;
                group.pvs_valid = true;
                group.camera_valid = false;
            }

            pvs_rejected += group.count - group.pvs_count;
            camera_counts.candidates += group.count;

            if (!visible[i]) {
                camera_counts.rejected += group.count;
                continue;
            }

            if (camera_culling_off) {
                camera_counts.submitted += group.pvs_count;
                camera_counts.rejected += group.count - group.pvs_count;
                continue;
            }

            if (!group.camera_valid || group.camera_clip != view_projection) {
                m_camera_survivors.clear();

                for (std::size_t n = 0; n < group.cpu_instances.size(); ++n) {
                    const auto& bounds = group.caster_bounds[n];
                    const bool ui = group.cpu_instances[n].moby_light[3] > 1.5f;

                    if (use_pvs && !ui && !Pvs::visible(pvs_mask, group.occlusion[n])) {
                        continue;
                    }

                    if (bounds.valid && !ui && outside(camera_planes, bounds.low, bounds.high)) {
                        continue;
                    }

                    m_camera_survivors.push_back(group.cpu_instances[n]);
                }

                group.camera_count = static_cast<int>(m_camera_survivors.size());

                if (group.camera_count && group.camera_count != group.count) {
                    Group compact;

                    if (!group.camera_vao) {
                        compact = make_group(group.model);
                        group.camera_vao = compact.vao;
                        group.camera_instances = compact.instances;
                    } else {
                        compact.vao = group.camera_vao;
                        compact.instances = group.camera_instances;
                    }

                    fill_group(compact, m_camera_survivors, GL_STREAM_DRAW);
                }

                group.camera_clip = view_projection;
                group.camera_valid = true;
            }

            camera_counts.submitted += group.camera_count;
            camera_counts.rejected += group.count - group.camera_count;

            for (const auto& bounds : group.caster_bounds) {
                camera_counts.unbounded += !bounds.valid;
            }
        }
    }

    // Only a freshly prepared GPU batch may seed reuse in later passes.
    if (cache_visibility && !reuse_camera) {
        prepared = {view_projection, pvs_mask, recording, camera_culling_off};
    }

    visibility_scope.reset();

    if (stats::enabled()) {
        const auto& names = layer_gauge_names(layer);

        stats::gauge(names.camera_submitted, static_cast<double>(camera_counts.submitted));
        stats::gauge(names.camera_culled, static_cast<double>(camera_counts.rejected));
    }

    const bool prepared_colour =
        !state.depth_prepass
        && (prepares_scenery_colour(layer)
            || (world_view && !own_colour_pass && prepares_moby_colour(layer)));
    const auto layer_colour = [&] {
        if (!prepared_colour) {
            return PreparedLayerColour{};
        }

        std::optional<stats::Scope> timing;

        if (layer == Layer::Mobys) {
            timing.emplace("mobys prepare colour");
        }

        return prepare_layer_colour(layer, input, state, gpu_view, inspection, colour_batch);
    }();
    const auto draw = [&] {
        std::optional<stats::Scope> timing;

        // Time raster work inside its own Vulkan pass.
        if (own_colour_pass && gl::is_vulkan()) {
            timing.emplace(layer_name(layer), stats::kGpu);
        }

        draw_visible_layer(
            layer,
            input,
            state,
            gpu_view,
            inspection,
            colour_batch,
            !pvs_off && (!m_pvs.grid.empty() || m_pvs.game),
            pvs_rejected,
            world_view,
            prepared_colour ? &layer_colour : nullptr
        );
    };

    // The enclosing prepass owns the attachments. Declare reads after culling chooses the streams.
    if (state.depth_prepass && gl::is_vulkan()) {
        const auto reads = renderer::raster_reads(
            "depth prepass mesh inputs", classic_colour_inputs(layer, state, gpu_view, inspection)
        );

        if (!reads) {
            throw std::runtime_error(reads.error().message);
        }
    }

    // Enhanced world buckets and the depth prepass already have an enclosing pass.
    if (!own_colour_pass || prepared_colour) {
        draw();
        return;
    }

    const auto inputs = classic_colour_inputs(layer, state, gpu_view, inspection);

    // Standalone layer draws preserve the original blend and material order.
    renderer::raster_pass(
        pass_name.empty() ? layer_name(layer) : pass_name, state.target, inputs, std::cref(draw)
    );
}

void LevelScene::draw_visible_layer(
    Layer layer,
    const renderer::FrameInput& input,
    renderer::RenderState& state,
    const renderer::GpuCullView& gpu_view,
    bool inspection,
    bool colour_batch,
    bool pvs_enabled,
    std::uint64_t pvs_rejected,
    bool world_view,
    const PreparedLayerColour* prepared_colour
) {
    const auto index = static_cast<std::size_t>(layer);
    auto& groups = m_groups[index];
    const auto& visible = m_colour_visible[index];
    const bool enhanced_materials = m_lighting && m_lighting->enhanced_materials_enabled();

    std::uint64_t pvs_primitives_rejected =
        prepared_colour ? prepared_colour->rejected_primitives : 0;
    // On a target wider than the game's picture, the 2D layer's mobys are cut at the picture's sides
    // (mesh.vert).
    // An ES driver without GL_EXT_clip_cull_distance has no clip planes (renderer/gl/shader.h,
    // es_source), nor has Vulkan on Mali (renderer/vulkan/pipelines/shader_compiler.cpp,
    // vertex_clip_distance).
    const bool cut = layer == Layer::Mobys && state.target.picture_scale_x < 1.0f
                     && (!gl::is_es() || gl::has_extension("GL_EXT_clip_cull_distance"));

    if (cut) {
        glEnable(GL_CLIP_DISTANCE0);
        glEnable(GL_CLIP_DISTANCE1);
    }

    // Precise depth (renderer/gl/precise_depth.h): the world's draws send clip-space z to the window as
    // it is, with the camera's projection in that form, so the same depth lands there with 32-bit
    // float precision; everything else keeps GL's form.
    const bool precise = renderer::precise_depth();

    if (precise) {
        glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    }

    const auto drawn_clip = renderer::multiply(
        precise ? renderer::zero_to_one(input.camera.projection) : input.camera.projection,
        input.camera.view
    );
    // The joint palettes (live mobys): unit 1; the textures go on unit 0.
    const bool palettes = layer == Layer::Mobys && m_palette != 0;

    // The frame's uniforms, on the program the next passes draw with: the solid one for the static
    // layers' opaque materials without a cutout (mesh.frag, OPENRAC_SOLID), the general one else.
    const auto use = [&](const renderer::Shader& shader, bool depth_matched, bool prepared) {
        shader.use();
        glUniformMatrix4fv(shader.uniform("view_projection"), 1, GL_FALSE, drawn_clip.data());
        glUniform1i(shader.uniform("clip_zero_to_one"), precise ? 1 : 0);
        glUniform1f(shader.uniform("picture_scale"), state.target.picture_scale_x);

        if (state.depth_prepass) {
            glUniformMatrix4fv(shader.uniform("view"), 1, GL_FALSE, input.camera.view.data());
            glUniform1i(shader.uniform("skinning"), palettes ? 1 : 0);
            glUniform1i(shader.uniform("palette_texture"), static_cast<GLint>(kPaletteUnit));
            glUniform1i(shader.uniform("light_texture"), static_cast<GLint>(kLightUnit));
            glUniform1i(shader.uniform("tex_T0"), 0);
            return;
        }

        glUniform1i(
            shader.uniform("gtao_enabled"), state.surface_lighting.ambient_visibility != 0 ? 1 : 0
        );
        glUniform1i(shader.uniform("gtao_visibility"), 11);

        if (state.surface_lighting.ambient_visibility != 0) {
            glActiveTexture(GL_TEXTURE0 + 11);
            glBindTexture(GL_TEXTURE_2D, state.surface_lighting.ambient_visibility);
            glActiveTexture(GL_TEXTURE0);
        }

        // The terrain's vertex colours are the game's own lighting (the extractor lights it as
        // LightTfrags does): it gets no viewer sun.
        glUniform1i(shader.uniform("lighting"), lighting && layer != Layer::Terrain ? 1 : 0);
        glUniform1i(shader.uniform("skinning"), palettes ? 1 : 0);
        glUniform1i(shader.uniform("palette_texture"), static_cast<GLint>(kPaletteUnit));
        glUniform1i(shader.uniform("light_texture"), static_cast<GLint>(kLightUnit));
        bind_light_sets(shader);
        std::array<float, 32> point_positions{}, point_colours{};

        for (std::size_t i = 0; i < 8; ++i) {
            std::copy_n(m_point_lights.data() + i * 8, 4, point_colours.data() + i * 4);
            std::copy_n(m_point_lights.data() + i * 8 + 4, 4, point_positions.data() + i * 4);
        }

        glUniform4fv(shader.uniform("probe_point_position"), 8, point_positions.data());
        glUniform4fv(shader.uniform("probe_point_colour"), 8, point_colours.data());
        glUniform1i(
            shader.uniform("terrain_point_lit"),
            m_terrain_point_lights && layer == Layer::Terrain ? 1 : 0
        );

        if (m_terrain_point_lights && layer == Layer::Terrain) {
            glUniform4fv(shader.uniform("terrain_point_lights"), 16, m_point_lights.data());
        }

        if (!m_moby_point_lights.empty()) {
            glUniform4fv(
                shader.uniform("moby_point_lights"),
                static_cast<GLsizei>(m_moby_point_lights.size() * 2),
                m_moby_point_lights.front().data()
            );
        }

        // The registered lighting's uniforms; without it the shader keeps the game's lighting.
        if (m_lighting) {
            m_lighting->bind(
                shader, layer, m_hero_enabled || m_sun_enabled, &input.camera, depth_matched
            );
        }

        if (m_lighting) {
            m_lighting->bind_wetness(shader);
        }

        bind_sun_shadow(shader, input.camera, input.shadow_filter);
        bind_cloud_shadows(shader, input, world_view);

        // The early lighting's result, where registered lighting drew one.
        if (m_lighting) {
            m_lighting->bind_early(shader, input, state);
        }

        bind_hero_shadow(shader);
        glUniform4f(
            shader.uniform("fog_colour"),
            m_fog_colour[0],
            m_fog_colour[1],
            m_fog_colour[2],
            m_fog_colour[3]
        );
        glUniform4f(
            shader.uniform("fog_params"),
            m_fog_params[0],
            m_fog_params[1],
            m_fog_params[2],
            m_fog_params[3]
        );
        glUniformMatrix4fv(shader.uniform("view"), 1, GL_FALSE, input.camera.view.data());
        glUniform1i(shader.uniform("effect_pass"), 0);
        glUniform1i(shader.uniform("metal_pass"), 0);

        // Bind deformation descriptors before capture; every group restores its own enable flag
        // before drawing.
        if (m_lighting && renderer::colour_graph_enabled()) {
            m_lighting->bind_deformation(shader, false);
        }

        if (!prepared) {
            const auto reads = renderer::graphics_shader_reads("world colour inputs");

            if (!reads) {
                throw std::runtime_error(reads.error().message);
            }
        }
    };
    glActiveTexture(GL_TEXTURE0 + kLightUnit);
    glBindTexture(GL_TEXTURE_2D, m_lights);

    if (palettes || colour_batch) {
        glActiveTexture(GL_TEXTURE0 + kPaletteUnit);
        glBindTexture(GL_TEXTURE_2D, m_palette);
    }

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);  // reversed depth
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);  // the editor's materials are double-sided
    glActiveTexture(GL_TEXTURE0);
    // Mobys in two passes: their solid faces, then their glow faces blended over them as the GS
    // blends them (ALPHA 0x44: (Cs - Cd) As + Cd), without writing depth.
    // Then the translucent texels of cutout materials, blended the same way, without depth.
    // Mobys: a fourth pass for those MobyProc blends (Instance::blend), then a fifth for the metal
    // packets (the shine pass), after everything else.
    // The static layers: their opaque materials without a cutout (solid), then the opaque texels
    // of the cutout ones, then those cutouts' translucent texels.
    const bool mobys = layer == Layer::Mobys;
    const bool profile = !state.depth_prepass && profiles_moby_colour(layer);
    MobyRecordingProfile breakdown;
    const int passes = mobys ? 5 : 3;

    static constexpr const char* moby_pass_names[] =
        {"mobys opaque", "mobys glow", "mobys translucent", "mobys effects", "mobys metal"};
    // The material state the program holds now (flush): none yet.
    int set_material = -1;
    std::uint64_t set_variant = 0;
    renderer::TextureHandle set_texture = 0;  // bound on unit 0 (and its colours) for `program`
    int set_wrap = -1;                        // and its clamp: bit 0 across, bit 1 down
    unsigned set_emission_texture = 0;
    int set_cutout = -1;

    decltype(Material::colour) set_colour{};
    bool colour_set = false;
    const renderer::Shader* program = nullptr;
    bool program_depth_matched = false;
    bool program_prepared = false;
    std::uint64_t rigid_prepass_draws = 0, empty_prepass_groups = 0;
    // The mobys' glow pass runs twice (scene/moby_passes.h): its texels at or above the GS's alpha
    // reference first, writing depth, then the rest without.
    const auto moby_steps = moby_colour_steps(input.opaque_effects);
    const int steps = mobys ? static_cast<int>(moby_steps.size()) : passes;

    // Depth-only copies (blend 6) switch the colour writes per group; others leave the mask alone.
    const bool depth_copies =
        mobys && std::ranges::any_of(groups, [](const Group& g) { return g.blend == 6; });

    for (int step = 0; step < steps; ++step) {
        const MobyPassStep moby_step =
            mobys ? moby_steps[static_cast<std::size_t>(step)] : MobyPassStep{};
        const int pass = mobys ? moby_step.pass : step;
        const bool effects = mobys && pass == kMobyEffects;
        const auto* prepared = prepared_colour;
        const unsigned pass_bit = 1u << step;

        if (prepared && !(prepared->passes & pass_bit)) {
            continue;
        }

        const int glow_split = moby_step.glow_split;
        const bool opaque_fragment = moby_step.opacity_split > 0;
        const bool opaque = mobys ? pass == 0 || opaque_fragment : pass <= 1;

        if (state.depth_prepass && !opaque) {
            break;
        }

        if (!runs_colour_step(
                colour_batch, state.opaque_colour_phase, opaque, !mobys && pass == 0
            )) {
            continue;
        }

        const bool solid = !mobys && pass == 0;
        const bool sweep_translucent = !state.depth_prepass && pass == 2;

        if (sweep_translucent && m_sweep_translucent_off) {
            continue;
        }

        // The sweep's other experiment: the mobys' late glow, blended and metal draws.
        if (m_sweep_moby_blended_off && mobys && !state.depth_prepass && !opaque
            && pass != kMobyTranslucent) {
            continue;
        }

        const bool reused =
            state.reuse_prepass_depth && !state.depth_prepass && (mobys ? pass == 0 : pass <= 1);
        std::optional<stats::Scope> layer_pass;

        if ((layer == Layer::Terrain || layer == Layer::Ties || layer == Layer::Shrubs)
            && !state.depth_prepass && state.opaque_colour_phase < 0) {
            static constexpr const char* names[][3] = {
                {"terrain solid", "terrain cutout", "terrain translucent"},
                {"ties solid", "ties cutout", "ties translucent"},
                {"shrubs solid", "shrubs cutout", "shrubs translucent"},
            };
            const int row = layer == Layer::Terrain ? 0 : layer == Layer::Ties ? 1 : 2;

            layer_pass.emplace(names[row][pass], stats::kGpu, std::source_location::current());
        }

        const char* moby_pass_name = mobys ? moby_pass_names[pass] : "";

        if (mobys && pass == kMobyGlow) {
            moby_pass_name = moby_step.depth_write ? "mobys glow depth" : "mobys glow blend";
        } else if (effects) {
            moby_pass_name = moby_step.depth_write ? "mobys effects depth" : "mobys effects blend";
        }

        if (mobys && !state.depth_prepass
            && (state.opaque_colour_phase < 0 || pass == kMobyGlow || effects)) {
            layer_pass.emplace(moby_pass_name, stats::kGpu, std::source_location::current());
        }

        // Chrome overlays reuse the same cached GI so they preserve gameplay edge reflections.
        const bool early = !state.depth_prepass
                           && (mobys ? pass == kMobySolid || pass == kMobyMetal : pass <= 1)
                           && m_lighting && m_lighting->early_matches(input, state);
        const bool batch_shader =
            colour_batch && state.opaque_colour_phase >= 0 && !opaque_fragment;
        static const bool& specialisation_off = stats::probe(
            "OPENRAC_OPAQUE_SPECIALISE_OFF", "Reference: unspecialised mesh colour shaders"
        );
        const unsigned variant = solid ? 0 : mobys ? 2 : 1;
        const auto& specialised = early ? m_early_colour_specialised : m_colour_specialised;

        static const bool& fast_off = stats::probe(
            "OPENRAC_PROBE_FAST_OFF", "Reference: full probe light on blended static passes"
        );
        // The cheaper probe light is selected within the static blended variants.
        const bool fast_blended =
            !fast_off && !m_sweep_translucent_full
            && renderer::render_opt::enabled(renderer::render_opt::Opt::ProbeFastBlended);
        const bool static_translucent = !state.depth_prepass && !mobys && pass == 2
                                        && m_static_translucent.id() && !specialisation_off;
        const bool early_blended =
            static_translucent && !m_sweep_translucent_full && m_static_translucent_early.id()
            && renderer::render_opt::enabled(renderer::render_opt::Opt::BlendedEarlyLight)
            && m_lighting && m_lighting->early_matches(input, state);
        const bool force_probe_fallback = sweep_translucent && m_sweep_translucent_unlit;

        const bool baked_probe_fallback =
            !state.depth_prepass && m_probe_fallback.id() && m_lighting
            && (force_probe_fallback
                || m_lighting->probe_mode_for_layer(layer, m_hero_enabled || m_sun_enabled) == 0);
        const renderer::Shader* selected = &m_mesh;

        // Both depth variants retain identical positions and alpha coverage.
        if (state.depth_prepass) {
            // Early lighting and AO request smooth normals alongside depth.
            if (state.target.normal_texture != 0) {
                selected = solid ? &m_surface_depth_solid : &m_surface_depth;
            } else {
                selected = solid ? &m_depth_solid : &m_depth;
            }
        } else if (m_lighting && m_lighting->coverage_view() && m_coverage.id()) {
            // The coverage view: the same alpha handling, with the coverage colours.
            if (baked_probe_fallback) {
                selected = solid ? &m_solid : &m_mesh;
            } else {
                selected = solid ? &m_coverage_solid : &m_coverage;
            }
        } else if (mobys && fast_blended && m_mesh_fast.id()
                   && (pass == kMobyGlow || pass == kMobyTranslucent || pass == kMobyEffects)) {
            // The mobys' blended passes read the cheaper probe light too (Enhanced, lossy).
            selected = &m_mesh_fast;
        } else if (static_translucent && early_blended) {
            // Low effects detail: the fringes read the early lighting of the surfaces they lie on.
            selected = &m_static_translucent_early;
        } else if (static_translucent) {
            // Static blended packets omit moby-only vertex work.
            selected = fast_blended ? &m_static_translucent : &m_static_translucent_full;
        } else if (!specialisation_off && specialised[variant].id()
                   && (batch_shader || (mobys ? pass == 0 : pass <= 1))) {
            // Opaque variants specialise alpha handling for each geometry kind.
            selected = &specialised[variant];
        } else if (batch_shader && solid) {
            // The reference batch draws solid static geometry with the solid shader, which has no
            // discard. A shader that can discard is depth tested after it runs, and on MoltenVK
            // its solid draws over the reused EQUAL depth came out unlike the solid shader's.
            selected = early ? &m_early_solid : &m_solid;
        } else if (batch_shader) {
            // The reference batch keeps dynamic alpha handling.
            selected = early ? &m_early_colour_opaque : &m_colour_opaque;
        } else if (early) {
            // Opaque colour consumes the cached compute lighting.
            selected = solid ? &m_early_solid : &m_early_mesh;
        } else {
            // Blended surfaces and unsupported early passes retain fragment lighting.
            selected = solid ? &m_solid : &m_mesh;
        }

        if (baked_probe_fallback) {
            if (selected == &m_mesh) {
                selected = &m_probe_fallback;
            } else if (selected == &m_solid) {
                selected = &m_probe_fallback_solid;
            }
        }

        const renderer::Shader* depth_reference = selected;

        const auto& rigid =
            state.target.normal_texture ? m_rigid_surface_depth[solid] : m_rigid_depth[solid];
        const bool rigid_prepass =
            state.depth_prepass && enhanced_rendering_available() && !mobys && rigid.id()
            && renderer::render_opt::enabled(renderer::render_opt::Opt::PrepassRigid);

        if (rigid_prepass && !groups.empty() && !groups.front().floats_on_water) {
            selected = &rigid;
        }

        CpuInterval shader_setup(profile ? &breakdown.shader : nullptr);
        const renderer::Shader& wanted = *selected;
        const bool depth_matched = mobys ? pass == 0 : pass <= 1;

        if (program != &wanted || program_depth_matched != depth_matched
            || program_prepared != (prepared != nullptr)) {
            use(wanted, depth_matched, prepared != nullptr);

            if (profile) {
                ++breakdown.shader_binds;
            }

            program = &wanted;
            program_depth_matched = depth_matched;
            program_prepared = prepared != nullptr;
            set_material = -1;
            set_texture = 0;
            set_wrap = -1;
            set_cutout = -1;
            colour_set = false;
        }

        if (force_probe_fallback) {
            glUniform1i(program->uniform("probe_mode"), 0);
            glUniform1i(program->uniform("sun_shadow_enabled"), 0);
            glUniform1i(program->uniform("hero_shadow_enabled"), 0);
        }

        int cutout = program->uniform("cutout");
        int colour = program->uniform("material_colour");
        // The cutout materials' opaque texels (static layers).
        const bool cutouts = !mobys && pass == 1;
        // The blended mobys' pass: their whole models, all texels, at their alpha (blend 1, and 3
        // fading at the draw distance: ALPHA 0x44, (Cs - Cd) As + Cd) or added (blend 2: 0x48,
        // Cs As + Cd), depth tested, as ReRAC draws MobyProc's translucent, fading and additive
        // groups: the texels at or above the moby's alpha reference write depth, the rest not.
        // The metal packets: blended over the moby with ALPHA 0x44, depth tested and not written,
        // pulled a little toward the camera (MobyProc adds 1000 to their GS Z; mesh.vert).
        const bool metal = mobys && pass == 4;
        const bool translucent = pass == 2;

        // Over the reused prepass depth, GEQUAL passes exactly the fragments EQUAL does: every
        // surface drawn here is in the prepass, so none is nearer than the depth it left. Adreno
        // turns its low-resolution Z (LRZ) off for EQUAL, and keeps it for GEQUAL without writes.
        const GLenum reused_func =
            renderer::render_opt::enabled(renderer::render_opt::Opt::OpaqueDepthGequal) ? GL_GEQUAL
                                                                                        : GL_EQUAL;
        glDepthFunc(reused ? reused_func : GL_GEQUAL);
        glDepthMask(reused ? GL_FALSE : GL_TRUE);
        glUniform1i(program->uniform("metal_pass"), metal ? 1 : 0);
        glUniform1i(program->uniform("glow_pass"), mobys && pass == 1 ? 1 : 0);
        glUniform1i(program->uniform("translucent_pass"), translucent ? 1 : 0);
        glUniform1i(program->uniform("effect_pass"), effects ? 1 : 0);

        if (mobys ? pass >= 1 : pass >= 2) {
            glEnable(GL_BLEND);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
            glDepthMask(mobys && moby_step.depth_write ? GL_TRUE : GL_FALSE);
        }

        bool premultiplied = false;

        glUniform2f(
            program->uniform("gameplay_rim_lift"), m_gameplay_rim_lift[0], m_gameplay_rim_lift[1]
        );
        glUniform1i(program->uniform("glow_split"), glow_split);
        glUniform1i(program->uniform("opacity_split"), moby_step.opacity_split);

        if (opaque_fragment) {
            // Preserve destination alpha like the original moby blend, while replacing RGB.
            glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);
        }

        glUniform2f(
            program->uniform("gameplay_rim_parameters"), m_gameplay_rim[0], m_gameplay_rim[1]
        );
        shader_setup.stop();
        const auto draw_groups = [&] {
            CpuInterval recording(profile ? &breakdown.recording : nullptr);
#if defined(OPENRAC_VULKAN)
            std::optional<vkgl::ScopedDrawSubmissionProfile> native_profile;

            if (profile && gl::is_vulkan()) {
                native_profile.emplace(pass == kMobySolid ? breakdown.opaque : breakdown.blended);
            }
#endif
            if (profile) {
                breakdown.groups_seen += groups.size();
            }

            for (std::size_t gi = 0; gi < groups.size(); ++gi) {
                Group& g = groups[gi];

                if (!visible[gi] || (!metal && (g.blend != 0) != effects)) {
                    continue;
                }

                if (prepared && !(m_prepared_draw_groups[gi].passes & pass_bit)) {
                    continue;
                }

                if (!prepared && opaque_fragment && pass == kMobyGlow && !g.cpu_instances.empty()
                    && std::ranges::none_of(g.cpu_instances, [](const InstanceData& instance) {
                           return instance.moby_ambient[3] > .5f;
                       })) {
                    continue;
                }

                // An added moby writes no depth: all of it is drawn in the second half.
                if (effects && !runs_moby_effect_step(moby_step, g.blend)) {
                    continue;
                }

                // Inspection includes blended and chrome geometry in the selected frustum filter.
                const bool culled =
                    gpu_view.plane_count && (inspection || (mobys ? !metal : pass <= 1));
                const int instances = culled ? g.camera_count : g.pvs_count;

                if (!instances) {
                    continue;
                }

                if (rigid_prepass) {
                    const auto model = g.model < m_opaque.size() ? m_opaque[g.model] : g.model;

                    if (model < m_prepass_coverage.size()
                        && !(m_prepass_coverage[model] & (solid ? 1u : 2u))) {
                        ++empty_prepass_groups;
                        continue;
                    }
                }

                const bool group_rigid = rigid_prepass && !g.floats_on_water;

                if (profile) {
                    ++breakdown.groups_admitted;
                }

                CpuInterval group_bindings(profile ? &breakdown.groups : nullptr);

                if (rigid_prepass) {
                    const auto* depth_program = group_rigid ? &rigid : depth_reference;

                    if (program != depth_program) {
                        use(*depth_program, depth_matched, false);
                        program = depth_program;
                        set_material = -1;
                        set_texture = 0;
                        set_wrap = -1;
                        set_cutout = -1;
                        colour_set = false;
                        cutout = program->uniform("cutout");
                        colour = program->uniform("material_colour");
                    }
                }

                if (m_lighting) {
                    m_lighting->bind_deformation(*program, g.floats_on_water);

                    if (mobys) {
                        m_lighting->bind_moby_model(*program, g.model);
                    }
                }

                if (depth_copies) {
                    // A depth-only copy (blend 6) writes no colour.
                    const GLboolean writes = g.blend == 6 ? GL_FALSE : GL_TRUE;

                    glColorMask(writes, writes, writes, writes);
                }

                if (effects && !opaque_fragment) {
                    // Additive: the shader writes Cs * As (mesh.frag, effect_additive).
                    glBlendFuncSeparate(
                        g.blend == 2 ? GL_ONE : GL_SRC_ALPHA,
                        g.blend == 2 ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA,
                        GL_ZERO,
                        GL_ONE
                    );
                }

                glUniform1i(program->uniform("effect_additive"), effects && g.blend == 2 ? 1 : 0);
                // The blended moby's TEST_1 reference (mesh.frag's split): AREF 0x08 while it fades at
                // its draw distance (blend 3), a fading shrub's 0x0C (4), none for a billboard's
                // second pass (5: ATST NEVER, colour only), else the world's 0x60.
                const int reference = g.blend == 3   ? renderer::world::kArefMobyFading
                                      : g.blend == 4 ? renderer::world::kArefShrubFading
                                      : g.blend == 5 ? 0x100
                                                     : renderer::world::kArefWorld;
                glUniform1f(
                    program->uniform("effect_reference"), static_cast<float>(reference) / 128.0f
                );
                glUniform1i(program->uniform("probe_effect"), g.blend == 2 ? 1 : 0);
                glUniform1i(program->uniform("hero_shadow_receiver"), g.hero_shadow_caster ? 1 : 0);
                glUniform1i(
                    program->uniform("gameplay_rim_enabled"),
                    mobys && g.gameplay_essential && m_gameplay_rim[0] > 0 ? 1 : 0
                );
                glBindVertexArray(instances == g.count ? g.vao : culled ? g.camera_vao : g.pvs_vao);
                auto batch = g.gpu_camera;

                if (batch && !culled) {
                    if (!g.gpu_pvs) {
                        auto broad = gpu_view;

                        broad.plane_count = 0;
                        g.gpu_pvs = gpu_batch(g, broad);
                    }

                    batch = g.gpu_pvs;
                }

                group_bindings.stop();
                const auto submit = [&](std::uint32_t first, std::uint32_t count) {
                    if (profile) {
                        ++(batch ? breakdown.indirect_draws : breakdown.direct_draws);
                    }

                    CpuInterval submission(profile ? &breakdown.submission : nullptr);
                    submit_instances(batch, first, count, instances);
                };
                // Primitives that follow one another in the index buffer with one material are one
                // draw: the same triangles in the same order, in one call instead of several.
                std::uint32_t run_first = 0;
                std::uint32_t run_count = 0;
                int run_material = -1;
#if defined(OPENRAC_VULKAN)
                int previous_bulk_material = -1;
#endif
                const auto* repair = input.transparent_back_faces_first
                                             && g.model < m_repaired_winding.size()
                                             && m_repaired_winding[g.model].buffer
                                         ? &m_repaired_winding[g.model]
                                         : nullptr;
                const bool filter_repaired_terrain =
                    repair && translucent && gpu_view.use_pvs && layer == Layer::Terrain;
                const auto flush = [&] {
                    if (run_count == 0) {
                        return;
                    }

                    CpuInterval material_bindings(profile ? &breakdown.materials : nullptr);
                    const auto& original = m_materials[static_cast<std::size_t>(run_material)];
                    const bool enhanced_material = m_lighting && !state.depth_prepass;
                    const PreparedMaterialDraw* scenery_material = nullptr;

                    if (prepared) {
                        const auto first = m_prepared_draw_groups[gi].first_material;

                        const auto materials =
                            std::span(m_prepared_materials)
                                .subspan(
                                    first, m_prepared_draw_groups[gi + 1].first_material - first
                                );
                        const auto at = std::ranges::lower_bound(
                            materials, run_material, {}, &PreparedMaterialDraw::slot
                        );

                        if (at == materials.end() || at->slot != run_material) {
                            throw std::runtime_error(
                                std::format(
                                    "{} draw is missing prepared material bindings",
                                    layer_name(layer)
                                )
                            );
                        }

                        scenery_material = &*at;
                    }

                    const std::uint64_t variant =
                        scenery_material    ? scenery_material->variant
                        : enhanced_material ? m_lighting->material_variant(g.model, run_material)
                                            : 0;

                    // Legacy reflection families can differ by model even without an authored catalog.
                    if (enhanced_material && metal) {
                        m_lighting->bind_material(*program, g.model, run_material, original);
                    }

                    // Different object types may share an original material while selecting different authored properties.
                    if (!(state.depth_prepass && solid)
                        && (run_material != set_material || variant != set_variant)) {
                        if (profile) {
                            ++breakdown.material_changes;
                        }

                        const Material& m =
                            scenery_material ? *scenery_material->material
                            : enhanced_material
                                ? m_lighting->resolve_material(g.model, run_material, original)
                                : original;

                        if (enhanced_rendering_available()) {
                            if (enhanced_material && !metal) {
                                m_lighting->bind_material(*program, g.model, run_material, m);
                            }

                            glUniform3f(
                                program->uniform("material_emission"),
                                m.emission[0],
                                m.emission[1],
                                m.emission[2]
                            );
                            glUniform1i(
                                program->uniform("emission_vertex_colour"),
                                m.emission_vertex_colour ? 1 : 0
                            );
                            glUniform1f(
                                program->uniform("material_diffuse_scale"), m.diffuse_scale
                            );
                            glUniform1f(
                                program->uniform("material_emission_contrast"), m.emission_contrast
                            );
                            glUniform1i(program->uniform("emission_texture"), 12);
                            const unsigned gl_emission =
                                scenery_material
                                    ? scenery_material->emission
                                    : state.textures.gl_texture(
                                          m.emission_image >= 0 ? m_textures[m.emission_image]
                                                                : m_white
                                      );

                            if (gl_emission != set_emission_texture) {
                                glActiveTexture(GL_TEXTURE0 + 12);
                                glBindTexture(GL_TEXTURE_2D, gl_emission);
                                glActiveTexture(GL_TEXTURE0);
                                set_emission_texture = gl_emission;
                            }
                        }

                        const renderer::TextureHandle texture =
                            m.image >= 0 ? m_textures[static_cast<std::size_t>(m.image)] : m_white;
                        // Materials share textures: rebinding one the program already samples costs
                        // driver calls for nothing. A texture's clamp is its material's.
                        const int wrap = (m.clamp_s ? 1 : 0) | (m.clamp_t ? 2 : 0);

                        if (texture != set_texture || wrap != set_wrap) {
                            if (profile) {
                                ++breakdown.texture_changes;
                            }

                            if (scenery_material) {
                                state.textures
                                    .bind_texture_colours(scenery_material->colours, *program);
                            } else {
                                state.textures.bind_upscaled_texture_colours(
                                    texture, *program, input.texture_filter, !m.clamp_s, !m.clamp_t
                                );
                            }

                            set_texture = texture;
                            set_wrap = wrap;
                        }

                        if (static_cast<int>(m.cutout) != set_cutout) {
                            glUniform1i(cutout, m.cutout ? 1 : 0);
                            set_cutout = static_cast<int>(m.cutout);
                        }

                        if (!colour_set || m.colour != set_colour) {
                            glUniform4f(colour, m.colour[0], m.colour[1], m.colour[2], m.colour[3]);
                            set_colour = m.colour;
                            colour_set = true;
                        }

                        set_material = run_material;
                        set_variant = variant;
                    }

                    const bool glass =
                        metal
                        && (scenery_material
                                ? scenery_material->glass
                                : enhanced_material
                                      && m_lighting->material_glass(g.model, run_material));

                    if (metal && enhanced_material) {
                        if (glass != premultiplied) {
                            glBlendFuncSeparate(
                                glass ? GL_ONE : GL_SRC_ALPHA,
                                GL_ONE_MINUS_SRC_ALPHA,
                                GL_ZERO,
                                GL_ONE
                            );
                            premultiplied = glass;
                        }
                    }

                    material_bindings.stop();
                    // Keep the depth-writing alpha passes intact. A depth-tested transparent shell
                    // can draw its back faces before its front faces with the same blend state.
                    const bool back_faces_first =
                        input.transparent_back_faces_first && !state.depth_prepass
                        && (translucent || glass
                            || (effects && sorts_moby_effect_faces(moby_step, g.blend)));
                    const bool repaired = back_faces_first && repair;
                    const auto first_index = repaired ? run_first - repair->first_index : run_first;

                    if (repaired) {
                        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, repair->buffer);
                    }

                    if (back_faces_first) {
                        glEnable(GL_CULL_FACE);
                        glCullFace(GL_FRONT);
                        submit(first_index, run_count);
                        glCullFace(GL_BACK);
                    }

                    submit(first_index, run_count);

                    if (back_faces_first) {
                        glDisable(GL_CULL_FACE);
                    }

                    if (repaired) {
                        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers_of(g.model).indices);
                    }

                    rigid_prepass_draws += group_rigid ? 1u : 0u;
                    const unsigned draws = back_faces_first ? 2 : 1;
                    state.stats.draw_calls += draws;
                    state.stats.triangles += static_cast<std::uint64_t>(run_count / 3)
                                             * static_cast<std::uint64_t>(instances) * draws;
                    // Extra surfaces own their displaced depth; they cannot reuse the body's equal test.
                    const int layers =
                        mobys && pass == 0 && !state.depth_prepass && m_lighting
                            ? m_lighting->surface_layers(g.model, run_first, run_count)
                            : 0;
#if defined(OPENRAC_VULKAN)
                    if (profile && pass == kMobySolid && batch) {
                        breakdown.opaque_same_group_neighbors +=
                            layers == 0 && previous_bulk_material == run_material;
                        previous_bulk_material = layers == 0 ? run_material : -1;
                    }
#endif
                    if (layers > 0) {
                        glDepthFunc(GL_GEQUAL);
                        glDepthMask(GL_TRUE);

                        for (int layer_index = 1; layer_index <= layers; ++layer_index) {
                            m_lighting->bind_surface_layer(*program, layer_index);
                            submit(run_first, run_count);
                            ++state.stats.draw_calls;
                            state.stats.triangles += static_cast<std::uint64_t>(run_count / 3)
                                                     * static_cast<std::uint64_t>(instances);
                        }

                        m_lighting->bind_surface_layer(*program, 0);
                        glDepthFunc(reused ? reused_func : GL_GEQUAL);
                        glDepthMask(reused ? GL_FALSE : GL_TRUE);
                    }

                    run_count = 0;
                };
                // The opaque pass of a static layer in material order (m_opaque).
                const std::uint32_t model =
                    pass <= 1 && !mobys && g.model < m_opaque.size() ? m_opaque[g.model] : g.model;
                const auto* primitives = &m_models[model].primitives;
                bool compact_indices = false;

                if (gpu_view.use_pvs && layer == Layer::Terrain && !filter_repaired_terrain) {
                    const auto& cached = prepared ? m_pvs_models[model]
                                                  : prepare_terrain_indices(model, gpu_view.pvs);

                    if (!prepared) {
                        pvs_primitives_rejected += cached.rejected;
                    }

                    if (cached.rejected) {
                        primitives = &cached.primitives;
                        compact_indices = !primitives->empty();

                        if (compact_indices) {
                            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, cached.indices);
                        }
                    }
                }

                if (profile) {
                    breakdown.primitives_seen += primitives->size();
                }

                for (const Primitive& p : *primitives) {
                    if (filter_repaired_terrain && !terrain_primitive_visible(p, gpu_view.pvs)) {
                        pvs_primitives_rejected += !prepared;
                        continue;
                    }

                    const auto& material = m_materials[static_cast<std::size_t>(p.material)];

                    const bool glass =
                        enhanced_materials && m_lighting->material_glass(g.model, p.material);

                    if (glass ? (state.depth_prepass || (mobys ? pass != kMobyMetal : pass != 2))
                              : material.metal != metal) {
                        continue;
                    }

                    if (!colour_material_visible(p, material, g.model, enhanced_materials)) {
                        continue;
                    }

                    // The glow pass draws a glow packet's faces only: the rest would be discarded.
                    if (mobys && pass == kMobyGlow && !p.glow_vertices
                        && (opaque_fragment
                            || renderer::render_opt::enabled(
                                renderer::render_opt::Opt::MobyGlowSkip
                            ))) {
                        continue;
                    }

                    const bool is_cutout = m_materials[static_cast<std::size_t>(p.material)].cutout;

                    if (!glass && (translucent || cutouts) && !is_cutout) {
                        continue;
                    }

                    if (solid && is_cutout) {
                        continue;
                    }

                    // Only its glowing triangles there, from the level's own index buffer (a
                    // PVS-compacted one holds the whole primitives alone).
                    std::uint32_t first = p.first_index;
                    std::uint32_t count = p.index_count;

                    if (mobys && pass == kMobyGlow && p.glow_count != 0 && !compact_indices
                        && (opaque_fragment
                            || renderer::render_opt::enabled(
                                renderer::render_opt::Opt::MobyGlowSkip
                            ))) {
                        first = p.glow_first;
                        count = p.glow_count;
                    }

                    if (run_count != 0
                        && (p.material == run_material || (state.depth_prepass && solid))
                        && first == run_first + run_count) {
                        run_count += count;
                        continue;
                    }

                    flush();
                    run_first = first;
                    run_count = count;
                    run_material = p.material;
                }

                flush();

                if (compact_indices) {
                    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_indices);
                }
            }
        };

        if (prepared) {
            const auto& inputs = metal     ? prepared->overlay_inputs
                                 : effects ? prepared->effect_inputs
                                           : prepared->inputs;
            const auto timed_record = [&] {
                const stats::Scope timing("mobys colour recording");
                draw_groups();
            };
            std::function<void()> record = std::cref(draw_groups);
            std::optional<stats::Scope> timing;

            if (profile) {
                record = std::cref(timed_record);
                timing.emplace("mobys colour graph and recording");
            }

            const auto recorded = renderer::colour_pass(
                layer == Layer::Terrain  ? "terrain colour"
                : layer == Layer::Ties   ? "tie colour"
                : layer == Layer::Shrubs ? "shrub colour"
                                         : moby_pass_name,
                state.target,
                record,
                // Authored moby surface layers can write their own displaced depth.
                renderer::colour_with_depth(
                    true,
                    mobys ? pass == kMobySolid || moby_step.depth_write : !reused && !translucent
                ),
                {.geometry = inputs.geometry,
                 .raster_textures = inputs.textures,
                 .bound_shader_reads = true}
            );

            if (!recorded) {
                throw std::runtime_error(recorded.error().message);
            }
        } else {
            draw_groups();
        }
    }

    if (profile) {
        breakdown.publish(state.opaque_colour_phase);
    }

    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);

    // The colour writes the copies turned off come back on.
    if (depth_copies) {
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }

    glDepthFunc(GL_GEQUAL);
    glBindVertexArray(0);

    if (stats::enabled()) {
        const auto& names = layer_gauge_names(layer);

        if (state.depth_prepass) {
            stats::gauge(names.rigid_draws, double(rigid_prepass_draws));
            stats::gauge(names.empty_groups, double(empty_prepass_groups));
        }

        stats::gauge(names.pvs_instances, static_cast<double>(pvs_rejected));
        stats::gauge(names.pvs_primitives, static_cast<double>(pvs_primitives_rejected));
        stats::gauge("pvs enabled", pvs_enabled ? 1 : 0);
    }

    if (cut) {
        glDisable(GL_CLIP_DISTANCE0);
        glDisable(GL_CLIP_DISTANCE1);
    }

    if (precise) {
        glClipControl(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE);
    }

    if (palettes && !colour_batch) {
        glActiveTexture(GL_TEXTURE0 + kPaletteUnit);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0);
    }
}

LayerRenderer::LayerRenderer(LevelScene& scene, Layer layer)
    : BucketRenderer(layer_name(layer), bucket_of(layer)),
      m_scene(scene),
      m_layer(layer) {}

bool LayerRenderer::prepares_colour_chain() const {
    return m_layer != Layer::Sky && enhanced_rendering_available();
}

bool LayerRenderer::prepares_own_opaque_colour() const {
    return prepares_scenery_colour(m_layer) || prepares_moby_colour(m_layer);
}

Result<void> LayerRenderer::record_colour(
    const renderer::FrameInput& input, renderer::RenderState& state
) {
    if (prepares_own_opaque_colour()) {
        return renderer::run_surface_setup([&] { render(input, state); });
    }

    // Sky and classic layers declare their own prepared reads. Other enhanced layers keep the outer scope.
    if (m_layer != Layer::Sky && enhanced_rendering_available()) {
        return BucketRenderer::record_colour(input, state);
    }

    try {
        render(input, state);
        return {};
    } catch (const std::exception& failure) {
        return unexpected(Error{failure.what()});
    }
}

void LayerRenderer::render(const renderer::FrameInput& input, renderer::RenderState& state) {
    if (m_layer == Layer::Animated) {
        m_scene.set_instances(m_layer, m_scene.animated_instances(input.seconds));
    }

    m_scene.draw_layer(m_layer, input, state);

    if (m_layer == Layer::Mobys) {
        m_scene.draw_probe_spheres(input, state);
        m_scene.draw_culling_debug(input, state);
    }
}

void LayerRenderer::render_depth(const renderer::FrameInput& input, renderer::RenderState& state) {
    if (m_layer != Layer::Sky) {
        if (m_layer == Layer::Animated) {
            m_scene.set_instances(m_layer, m_scene.animated_instances(input.seconds));
        }

        m_scene.draw_layer(m_layer, input, state);
    }
}

}  // namespace openrac::scene
