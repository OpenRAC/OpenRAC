// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The level renderer's uploads and layer drawing (level_renderer.h): LevelScene's upload of a
// level and of the models loaded after it, its release, the camera and PVS culling of a layer's
// groups, the preparation of its colour passes, and the draws of each pass; and LayerRenderer,
// which draws one layer as a bucket.
//
// The passes follow the game's order and GS blends, as the comments at each one say. Instance
// groups, poses, the sky, shadows and lighting are in the other level_*, sky_* and shadow_* files.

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
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_map>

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
#include "scene/terrain_morph_shader.h"
#include "scene_shaders.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::scene {

void LevelScene::floating_anchors(
    std::vector<std::pair<renderer::Vec3, std::uint64_t>>& anchors
) const {
    anchors.clear();

    // Floating anchors come from the groups of every layer.
    for (const auto& layer : m_groups) {
        // Each group is one class's instances; only some of them float.
        for (const auto& group : layer) {
            // A group that does not float on water gives no anchors.
            if (group.floats_on_water) {
                add_floating_anchors(group, anchors);
            }
        }
    }
}

void LevelScene::add_floating_anchors(
    const Group& group, std::vector<std::pair<renderer::Vec3, std::uint64_t>>& anchors
) {
    // An instance's anchor is the translation part of its matrix, with the group's floating id.
    for (std::size_t i = 0; i < group.cpu_instances.size(); ++i) {
        const auto& instance = group.cpu_instances[i];
        const renderer::Vec3 anchor{instance.matrix[12], instance.matrix[13], instance.matrix[14]};

        // A matrix with a non-finite translation has no place to float, so it is left out.
        if (std::isfinite(anchor[0]) && std::isfinite(anchor[1]) && std::isfinite(anchor[2])) {
            anchors.emplace_back(anchor, group.floating_ids[i]);
        }
    }
}

using namespace openrac::gl;
using renderer::Bucket;
using namespace render_detail;

namespace {

// The draw passes a layer's materials take, as bits of a mask: opaque solid, alpha-tested cutout
// and blended.
constexpr unsigned kSolidPass = 1u << 0;
constexpr unsigned kCutoutPass = 1u << 1;
constexpr unsigned kBlendedPass = 1u << 2;

// The names of one layer's gauges in the stats overlay, built once.
struct LayerGaugeNames {
    // Instances the camera test drew and culled.
    std::string camera_submitted, camera_culled;
    // Rigid prepass draws, and groups left with nothing to draw.
    std::string rigid_draws, empty_groups;
    // Instances and primitive passes the PVS culled.
    std::string pvs_instances, pvs_primitives;
};

// Returns the stats gauge names of `layer`, made for every layer the first time any is asked for.
const LayerGaugeNames& layer_gauge_names(Layer layer) {
    static const auto names = [] {
        std::array<LayerGaugeNames, kLayerCount> labels;

        // One set of names for each layer, by its index.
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

// True when `layer` is scenery (terrain, ties or shrubs) and the colour graph prepares its colour.
bool prepares_scenery_colour(Layer layer) {
    return (layer == Layer::Terrain || layer == Layer::Ties || layer == Layer::Shrubs)
           && renderer::colour_graph_enabled();
}

// True when `layer` is the mobys and the colour graph prepares their colour, which needs enhanced
// rendering.
bool prepares_moby_colour(Layer layer) {
    return layer == Layer::Mobys && renderer::colour_graph_enabled()
           && enhanced_rendering_available();
}

// True when the moby colour passes' CPU time is broken down in the stats (the
// OPENRAC_PROFILE_MOBY_COLOUR probe, with stats on).
bool profiles_moby_colour(Layer layer) {
    static const bool& enabled =
        stats::probe("OPENRAC_PROFILE_MOBY_COLOUR", "Break down CPU time for moby colour passes");
    return layer == Layer::Mobys && enabled && stats::enabled();
}

using ProfileClock = std::chrono::steady_clock;

// Accumulate timings in the colour round and publish once, even with hundreds of draws.
class CpuInterval {
public:
    // Starts timing into `total`; a null `total` times nothing.
    explicit CpuInterval(ProfileClock::duration* total)
        : m_total(total),
          m_start(total ? ProfileClock::now() : ProfileClock::time_point{}) {}

    // Adds the time to the total if `stop` has not.
    ~CpuInterval() { stop(); }

    CpuInterval(const CpuInterval&) = delete;
    CpuInterval& operator=(const CpuInterval&) = delete;
    CpuInterval(CpuInterval&&) = delete;
    CpuInterval& operator=(CpuInterval&&) = delete;

    // Adds the time since the start to the total once; later calls do nothing.
    void stop() {
        // A null total means nothing is timed, or the time was already added.
        if (m_total) {
            *m_total += ProfileClock::now() - m_start;
            m_total = nullptr;
        }
    }

private:
    // The total the time is added to; null once added, or when nothing is timed.
    ProfileClock::duration* m_total;
    // When the timing began.
    ProfileClock::time_point m_start;
};

// The CPU time and counts of one round of moby colour recording, published as stats gauges.
struct MobyRecordingProfile {
    // Time spent in all of the recording, and in its shader, group, material and submission parts.
    ProfileClock::duration recording{}, shader{}, groups{}, materials{}, submission{};
    // Groups seen and let through, and primitives seen.
    std::uint64_t groups_seen = 0, groups_admitted = 0, primitives_seen = 0;
    // Shader binds, and material and texture changes.
    std::uint64_t shader_binds = 0, material_changes = 0, texture_changes = 0;
    // Draws made one by one, and draws made indirect.
    std::uint64_t direct_draws = 0, indirect_draws = 0;
#if defined(OPENRAC_VULKAN)
    // Vulkan's breakdown of the opaque and blended submissions.
    vkgl::DrawSubmissionProfile opaque, blended;
    // Opaque draws whose neighbour was of the same group and material.
    std::uint64_t opaque_same_group_neighbors = 0;
#endif

    // Publishes the counts as gauges named for `phase`: negative for the late round, else phase 0
    // or 1.
    void publish(int phase) const {
        const auto gauge = [phase](std::string_view name, double value) {
            recording_gauge(phase, name, value);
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
        publish_vulkan(phase);
#endif
    }

#if defined(OPENRAC_VULKAN)
    // Publishes Vulkan's breakdown of the submissions as gauges named for `phase`.
    void publish_vulkan(int phase) const {
        const auto gauge = [phase](std::string_view name, double value) {
            recording_gauge(phase, name, value);
        };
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
    }
#endif

    // Returns `time` in milliseconds.
    static double ms(ProfileClock::duration time) {
        return std::chrono::duration<double, std::milli>(time).count();
    }

    // Sets the recording gauge `name` of `phase` (negative: the late round) to `value`.
    static void recording_gauge(int phase, std::string_view name, double value) {
        std::string_view round = "phase 1";

        // The late round, or the first phase.
        if (phase < 0) {
            round = "late";
        } else if (phase == 0) {
            round = "phase 0";
        }

        std::array<char, 64> label;

        const auto formatted =
            std::format_to_n(label.data(), label.size(), "mobys recording {} {}", name, round);
        stats::add_gauge(
            {label.data(), static_cast<std::size_t>(formatted.out - label.data())}, value
        );
    }
};

// Returns the moby colour steps: the list with the opaque effects split out when `opaque_effects`.
std::span<const MobyPassStep> moby_colour_steps(bool opaque_effects) {
    return opaque_effects ? std::span<const MobyPassStep>(kMobyOpaqueSplitSteps)
                          : std::span<const MobyPassStep>(kMobyPassSteps);
}

// True when a colour step runs in this round. Without `batch` every step runs; else the late round
// (negative `phase`) takes the steps that are not opaque, phase 0 the static solid opaque ones and
// phase 1 the other opaque ones.
bool runs_colour_step(bool batch, int phase, bool opaque, bool static_solid) {
    return !batch || (phase < 0 ? !opaque : opaque && ((phase == 0) == static_solid));
}

// True when the effect step `step` runs for a material of blend mode `blend`.
bool runs_moby_effect_step(const MobyPassStep& step, int blend) {
    // A depth-only copy (blend 6) draws with the depth writes, before the blended rest.
    if (blend == 6) {
        return step.depth_write;
    }

    // Additive effects and the billboard's colour-only packet never enter the opaque split.
    return step.glow_split != 1 || (blend != 2 && (blend != 5 || step.opacity_split <= 0));
}

// True when an effect step's faces are sorted before drawing: a step with no depth writes in blend
// mode 1 or 3.
bool sorts_moby_effect_faces(const MobyPassStep& step, int blend) {
    return !step.depth_write && (blend == 1 || blend == 3);
}

// Returns the renderer bucket a layer draws in; animated instances draw with the mobys.
Bucket bucket_of(Layer layer) {
    // Each layer has its own bucket, but animated instances go in the mobys'.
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
        case Layer::Mobys:
        case Layer::Count:
            return Bucket::Mobys;
    }

    return Bucket::Mobys;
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

// Makes the GL textures of `handles` that have none yet (TexturePool::prepare). On Vulkan their
// texels go through one staging buffer, waited on each time it fills: through the frame's ring,
// a level's pack pictures would all be staged at once (gigabytes for a big pack).
renderer::PreparedTextures prepare_textures(
    renderer::TexturePool& textures, const std::vector<renderer::TextureHandle>& handles
) {
#if defined(OPENRAC_VULKAN)
    vkgl::BulkTextureUpload staging(textures.prepare_bytes(handles));
#endif
    const renderer::PreparedTextures made = textures.prepare(handles);
#if defined(OPENRAC_VULKAN)
    staging.finish();
#endif

    return made;
}

// Adds buffer `name` of `bytes` to `buffers`, for a pass to read; `instanced` for a per-instance
// stream.
void add_raster_buffer(
    std::vector<renderer::RasterBuffer>& buffers,
    unsigned name,
    std::size_t bytes,
    bool instanced = false
) {
    // An empty or missing buffer gives the pass nothing to read.
    if (name && bytes) {
        buffers.push_back({name, bytes, instanced});
    }
}

// Whether vertex `absolute` of `level` is a glow vertex, drawn by the mobys' glow pass.
bool glow_vertex(const LevelData& level, std::size_t absolute) {
    return is_glow_slot(level.vertices[absolute].light_slot);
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

// The six culling planes of clip matrix `m`: its four `sides`, then the near and far planes from
// its third and fourth rows.
std::array<std::array<float, 4>, 6> camera_planes(
    const renderer::Mat4& m, const std::array<std::array<float, 4>, 4>& sides
) {
    std::array<std::array<float, 4>, 6> planes{};

    std::copy(sides.begin(), sides.end(), planes.begin());

    // The near and far planes come from the third and fourth rows of the clip matrix.
    for (unsigned k = 0; k < 4; ++k) {
        planes[4][k] = m[k * 4 + 3] + m[k * 4 + 2];
        planes[5][k] = m[k * 4 + 3] - m[k * 4 + 2];
    }

    return planes;
}

// The passes a static layer's primitive draws by its material: authored glass the blended one,
// metal none, a cutout material the cutout and blended ones, the rest the solid one.
unsigned static_material_passes(bool glass, const Material& material) {
    // Authored glass draws blended.
    if (glass) {
        return kBlendedPass;
    }

    // Metal draws in the shine pass, not here.
    if (material.metal) {
        return 0u;
    }

    return material.cutout ? kCutoutPass | kBlendedPass : kSolidPass;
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

// The row of a static layer (terrain, ties, shrubs) in the tables of its pass names.
int static_layer_row(Layer layer) {
    // Terrain first.
    if (layer == Layer::Terrain) {
        return 0;
    }

    return layer == Layer::Ties ? 1 : 2;
}

// The specialised colour shader for a step: 0 for the static layers' solid pass, 2 for mobys, 1
// else.
unsigned colour_variant(bool solid, bool mobys) {
    // The solid pass has its own variant.
    if (solid) {
        return 0;
    }

    return mobys ? 2 : 1;
}

// The colour graph's name for a step of `layer`: the static layer's own, else the moby step's.
const char* colour_pass_name(Layer layer, const char* moby_pass_name) {
    // Terrain's passes are named for it.
    if (layer == Layer::Terrain) {
        return "terrain colour";
    }

    // The ties' passes are named for them.
    if (layer == Layer::Ties) {
        return "tie colour";
    }

    return layer == Layer::Shrubs ? "shrub colour" : moby_pass_name;
}

// The blended moby's TEST_1 reference (mesh.frag's split): AREF 0x08 while it fades at its draw
// distance (blend 3), a fading shrub's 0x0C (4), none for a billboard's second pass (5: ATST NEVER,
// colour only), else the world's 0x60.
int effect_reference(int blend) {
    // Each fading or billboard blend has its own reference; the rest the world's.
    switch (blend) {
        case 3:
            return renderer::world::kArefMobyFading;
        case 4:
            return renderer::world::kArefShrubFading;
        case 5:
            return 0x100;
        default:
            return renderer::world::kArefWorld;
    }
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

// Publishes one colour round's material setup time, `time`, as a gauge named for `phase`:
// negative for the late round, else phase 0 or 1.
void publish_material_setup(int phase, std::chrono::steady_clock::duration time) {
    // One sample per colour round, independent of the number of visible groups.
    static constexpr const char* kNames[] = {
        "mobys material setup phase 0 ms",
        "mobys material setup phase 1 ms",
        "mobys material setup late ms",
    };

    stats::add_gauge(
        kNames[phase < 0 ? 2 : phase], std::chrono::duration<double, std::milli>(time).count()
    );
}

}  // namespace

std::string LevelScene::deformation_vertex(std::string source) const {
    if (gl::is_vulkan() && gl::enhanced_rendering_available()
        && source.find("OPENRAC_TERRAIN_MORPH") != std::string::npos) {
        source = terrain_morph_vertex(std::move(source));
    }
    return m_lighting ? m_lighting->mesh_vertex(std::move(source)) : source;
}

std::string LevelScene::motion_fragment(std::string source) const {
    return m_lighting ? m_lighting->motion_fragment(std::move(source)) : source;
}

bool LevelScene::deformation_active() const {
    return m_lighting && m_lighting->deformation_active();
}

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

    if (gl::enhanced_rendering_available()) {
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
    recipe_input.enhanced = gl::enhanced_rendering_available();
    recipe_input.bake_probe_modes =
        gl::is_vulkan() && recipe_input.enhanced && recipe_input.lighting;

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
#if defined(OPENRAC_VULKAN)
    recipe_input.materials = vkgl::gpu_materials_active();
#endif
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
                return destinations[slot]->build(name, vertex, fragment, why);
            },
            error
        )) {
        return false;
    }

    // The rigid prepass programs need enhanced rendering.
    if (gl::enhanced_rendering_available()) {
        std::string rigid_error;

        // Without the rigid programs the level still loads; only a warning is logged.
        if (!make_rigid_depth_programs(rigid_error)) {
            log::warn("Rigid prepass variants unavailable: {}", rigid_error);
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
    if (gl::enhanced_rendering_available() && position_only) {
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

namespace {
// Opposing terrain normals can interpolate through the tangent plane and flip the lighting
// across a flat wall. Rebuild those corners from the area-weighted faces at upload.
std::unordered_map<std::uint32_t, Vec3> terrain_normal_repairs(const LevelData& level) {
    std::unordered_map<std::uint32_t, Vec3> repairs;
    for (const auto& instance : level.instances[static_cast<std::size_t>(Layer::Terrain)]) {
        for (const auto& primitive : level.models[instance.model].primitives) {
            const auto indices =
                std::span(level.indices).subspan(primitive.first_index, primitive.index_count);
            for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
                const auto& a = level.vertices[indices[i]];
                const auto& b = level.vertices[indices[i + 1]];
                const auto& c = level.vertices[indices[i + 2]];
                const auto na = std::to_array(a.normal);
                const auto nb = std::to_array(b.normal);
                const auto nc = std::to_array(c.normal);
                if (std::min({renderer::dot(na, nb), renderer::dot(nb, nc), renderer::dot(nc, na)})
                    >= 0) {
                    continue;
                }
                const auto edge = [&](const Vertex& v) -> Vec3 {
                    return {
                        v.position[0] - a.position[0],
                        v.position[1] - a.position[1],
                        v.position[2] - a.position[2]
                    };
                };
                const auto face = renderer::cross(edge(b), edge(c));
                const auto plane = renderer::normalize(face);
                const auto [low, high] = std::minmax(
                    {renderer::dot(plane, na), renderer::dot(plane, nb), renderer::dot(plane, nc)}
                );
                // Match orient_shading_normal's tolerance for nearly tangent normals.
                if (low >= 0.1f || high <= -0.1f || renderer::dot(face, face) == 0) {
                    continue;
                }
                for (auto index : indices.subspan(i, 3)) {
                    auto& sum = repairs[index];
                    const float sign = renderer::dot(sum, face) < 0 ? -1.f : 1.f;
                    for (int axis = 0; axis < 3; ++axis) {
                        sum[axis] += sign * face[axis];
                    }
                }
            }
        }
    }
    return repairs;
}
}  // namespace

// Same GPU allocation size and indices as Vertex, with the packed surface stream followed by
// the skin stream. All attributes retain their original precision and representation.
void LevelScene::upload_split_vertices(std::span<const Vertex> vertices, const LevelData* level) {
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
    if (level && gl::enhanced_rendering_available()) {
        for (const auto& [index, sum] : terrain_normal_repairs(*level)) {
            const auto normal = renderer::normalize(sum);
            auto* surface = packed.data() + index * sizeof(SurfaceVertex);
            std::memcpy(surface + offsetof(SurfaceVertex, normal), normal.data(), sizeof(normal));
        }
    }
    glBufferData(
        GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(packed.size()), packed.data(), GL_STATIC_DRAW
    );
}

// Writes the level's vertex, position and index buffers.
void LevelScene::upload_level_buffers(
    const LevelData& level, const std::vector<std::uint32_t>& indices
) {
    m_vertex_count = level.vertices.size();
    glGenBuffers(1, &m_vertices);
    glBindBuffer(GL_ARRAY_BUFFER, m_vertices);
    upload_split_vertices(level.vertices, &level);
    // The same positions again, tightly packed (vertex-position-stream).
    std::vector<float> positions;

    positions.reserve(level.vertices.size() * 3);

    // Pack each vertex's three position floats.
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
    std::vector<std::uint16_t> packed;
    constexpr auto max_short_index = std::numeric_limits<std::uint32_t>::max();
    if (gl::is_vulkan() && gl::enhanced_rendering_available()
        && indices.size() <= max_short_index / 2) {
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
    glGenBuffers(1, &m_indices);
    glBindBuffer(GL_ARRAY_BUFFER, m_indices);
    glBufferData(
        GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(upload.size_bytes()), upload.data(), GL_STATIC_DRAW
    );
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
    if (m_vertices == 0 || m_materials.size() != m_known.materials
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

    MeshBuffers buffers;

    buffers.first_vertex = first_vertex;
    buffers.vertex_count = vertex_count;
    buffers.index_count = indices.size();
    glGenBuffers(1, &buffers.vertices);
    glBindBuffer(GL_ARRAY_BUFFER, buffers.vertices);
    upload_split_vertices(std::span(level.vertices).subspan(first_vertex));
    const std::vector<float> positions = packed_positions(level, first_vertex);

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
#if defined(OPENRAC_VULKAN)
    // The registered static instances go with the level (once the frames reading them retire).
    vkgl::gpu_release_instances();
#endif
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
    glDeleteVertexArrays(1, &m_shadow_compact.vao);
    glDeleteBuffers(1, &m_shadow_compact.instances);
    m_shadow_compact = {};

    // Free each chunk's compacted shadow instances.
    for (const Group& compact : m_chunk_shadow_compact) {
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
    // Only registered lighting has GL objects to free.
    if (m_lighting) {
        m_lighting->release();
    }

    release_rigid_depth_programs();
    m_surface_depth.release();
    m_surface_depth_solid.release();
    m_early_capable = false;

    // The palette texture exists only once animated mobys have been drawn.
    if (m_palette != 0) {
        glDeleteTextures(1, &m_palette);
        m_palette = 0;
    }

    m_palette_rows = 0;

    // Free the GL objects of every group, drawn or idle, in every layer.
    for (auto* all : {&m_groups, &m_idle}) {
        // Each layer's list of groups.
        for (auto& groups : *all) {
            // A group owns its instance buffers and vertex arrays for the full, camera-culled and
            // PVS-culled draws.
            for (const Group& g : groups) {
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
}

// Frees the level's vertex, index and model chunk buffers and its light colours.
void LevelScene::release_level_buffers() {
    m_terrain_morph_records.release();
    m_terrain_morph_count = 0;
    m_tie_morph_records.release();
    m_tie_morph_count = 0;
    // Free the level's vertex buffer, if one was made.
    if (m_vertices != 0) {
        glDeleteBuffers(1, &m_vertices);
        m_vertices = 0;
    }

    // Free the packed positions, which turns the position stream off.
    if (m_positions != 0) {
        glDeleteBuffers(1, &m_positions);
        m_positions = 0;
        m_position_stream = false;
    }

    // Free the level's index buffer, if one was made.
    if (m_indices != 0) {
        glDeleteBuffers(1, &m_indices);
        m_indices = 0;
    }

    m_index_buffer_words = 0;

    // Free the buffers of each chunk of models loaded after the level.
    for (const MeshBuffers& chunk : m_chunks) {
        glDeleteBuffers(1, &chunk.vertices);
        glDeleteBuffers(1, &chunk.positions);
        glDeleteBuffers(1, &chunk.indices);
    }

    m_chunks.clear();
    m_model_chunk.clear();
    m_known = {};

    // Free the light colour texture, made only when the level has light colours.
    if (m_lights != 0) {
        glDeleteTextures(1, &m_lights);
        m_lights = 0;
    }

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
        glDeleteBuffers(1, &model.indices);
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
        glDeleteBuffers(1, &repair.buffer);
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

void LevelScene::set_fog(
    const std::array<float, 3>& colour, float near_depth, float far_depth, float near_f, float far_f
) {
    // UpdateViewContext's terms, clamped as the programs clamp them (renderer/world/fog.h). Equal
    // depths or a fog that fogs nothing (far F 255) leave it off.
    const auto params = renderer::world::scene_fog_params(near_depth, far_depth, near_f, far_f);

    // A fog that is off keeps its colour, with 0 in alpha to say so.
    if (!params) {
        m_fog_colour = {colour[0], colour[1], colour[2], 0.0f};
        return;
    }

    m_fog_colour = {colour[0], colour[1], colour[2], 1.0f};
    m_fog_params = *params;
}

void LevelScene::set_review_fog(std::optional<renderer::world::WorldFog> fog) {
    m_review_fog.reset();
    if (fog) {
        const auto line = renderer::world::scene_fog_params(
            fog->near_dist, fog->far_dist, fog->near_intensity, fog->far_intensity
        );
        m_review_fog = FogUniforms{
            {fog->colour[0] / 255.f,
             fog->colour[1] / 255.f,
             fog->colour[2] / 255.f,
             line ? 1.f : 0.f},
            line.value_or(std::array{0.f, 255.f, 255.f, 255.f})
        };
    }
}

LevelScene::FogUniforms LevelScene::visible_fog() const {
    return m_review_fog.value_or(FogUniforms{m_fog_colour, m_fog_params});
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

    // A static group needs the barrier when it draws a cutout, metal, blended or glass material.
    for (const auto& group : m_groups[static_cast<std::size_t>(layer)]) {
        // A group with no instances draws nothing.
        if (!group.count) {
            continue;
        }

        // Check each primitive's material.
        for (const auto& primitive : m_models[group.model].primitives) {
            const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];

            // Cutout, metal, blended and glass materials draw again after the opaque texels.
            if (material.cutout || material.metal || group.blend
                || (m_lighting
                    && m_lighting
                           ->material_glass(material_model(group.model), primitive.material))) {
                return true;
            }
        }
    }

    return false;
}

namespace {

// Returns the rotation by `angle` radians about the unit axis (`x`, `y`, `z`).
Mat4 axis_rotation(float x, float y, float z, float angle) {
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    const float t = 1.0f - c;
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

    return rotation;
}

}  // namespace

std::vector<Instance> LevelScene::animated_instances(double seconds) const {
    std::vector<Instance> result = m_animated_base;

    // A time that is not finite leaves every instance where it was loaded.
    if (!std::isfinite(seconds)) {
        return result;
    }

    constexpr double kTau = 6.2831853071795864769;

    // Each spin turns its instance about its axis, and may move it back and forth too.
    for (const SpinAnimation& spin : m_spins) {
        // A spin whose instance is out of range is skipped.
        if (spin.instance >= result.size()) {
            continue;
        }

        const double angle = std::remainder(
            static_cast<double>(spin.radians_per_second) * seconds + spin.phase, kTau
        );
        const Mat4 rotation =
            axis_rotation(spin.axis[0], spin.axis[1], spin.axis[2], static_cast<float>(angle));
        const Mat4& base = m_animated_base[spin.instance].matrix;
        // The editor-authored axis is in world coordinates. Rotate the basis around the
        // instance's origin while leaving its translation intact.
        Mat4 spun = renderer::multiply(rotation, base);

        spun[12] = base[12];
        spun[13] = base[13];
        spun[14] = base[14];

        // A spin with a move distance also slides the instance along its move axis, as a sine of
        // time.
        if (spin.move_distance != 0.0f) {
            const double move_angle = std::remainder(
                static_cast<double>(spin.move_radians_per_second) * seconds + spin.move_phase, kTau
            );
            const float offset = spin.move_distance * std::sin(static_cast<float>(move_angle));

            // Add the offset to the translation, axis by axis.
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
    // A terrain fragment of another chunk than the one drawn is hidden.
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
    std::uint32_t model, const Pvs::Mask& mask, bool filter
) {
    auto& cached = m_pvs_models[model];

    // The compact stream is rebuilt only when the mask changed or was never built.
    if (!cached.valid || cached.mask != mask || cached.filter != filter) {
        cached.primitives.clear();
        cached.rejected = 0;
        cached.index_bytes = 0;
        std::vector<std::uint32_t> visible_indices;

        // Keep the visible primitives, their indices copied one after another.
        for (const auto& primitive : m_models[model].primitives) {
            // A primitive the mask hides is counted as rejected.
            if (filter && !terrain_primitive_visible(primitive, mask)) {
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

        // LOD indices also need packing to preserve contiguous material and depth draw ranges.
        if ((cached.rejected || m_terrain_lod_active) && !visible_indices.empty()) {
            // The buffer is made the first time and reused after.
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
        cached.filter = filter;
        cached.valid = true;
    }

    return cached;
}

// Prepares sources available to a layer's existing material and visibility passes.
renderer::RasterInputs LevelScene::classic_colour_inputs(
    Layer layer, renderer::RenderState& state, const renderer::GpuCullView& view, bool inspection
) {
    const auto index = static_cast<std::size_t>(layer);

    const bool authored =
        !state.depth_prepass && m_lighting && m_lighting->enhanced_materials_enabled();
    const ClassicInputsPass pass{layer, state, view, inspection, authored};

    m_classic_geometry.clear();
    m_classic_textures.clear();
    m_classic_material_images.clear();
    add_raster_buffer(m_classic_geometry, m_vertices, m_vertex_count * sizeof(Vertex));

    // Both position layouts share the same mesh data, but only an enabled stream is bound.
    if (m_position_stream) {
        add_raster_buffer(m_classic_geometry, m_positions, m_vertex_count * 3 * sizeof(float));
    }

    add_raster_buffer(m_classic_geometry, m_indices, m_index_buffer_words * sizeof(std::uint32_t));

    // Each group the colour pass draws gives its buffers and material images.
    for (std::size_t i = 0; i < m_groups[index].size(); ++i) {
        const auto& group = m_groups[index][i];

        // A group with no instances, or hidden from the colour pass, gives nothing.
        if (group.count && m_colour_visible[index][i]) {
            add_classic_group_inputs(pass, group);
        }
    }

    finish_classic_inputs(layer, state);

    return {m_classic_geometry, m_classic_textures, renderer::ColourAttachments::ColourDepth};
}

// Adds what one group of the pass's layer reads to the classic lists.
void LevelScene::add_classic_group_inputs(const ClassicInputsPass& pass, const Group& group) {
    const auto& materials = m_classic_materials[group.model];

    // The colour pass reads the model's repaired winding copy too, when it has one.
    if (!pass.state.depth_prepass && group.model < m_repaired_winding.size()) {
        const auto& repair = m_repaired_winding[group.model];

        add_raster_buffer(m_classic_geometry, repair.buffer, repair.bytes);
    }

    // Vulkan's GPU-driven draws bind the output of the culler in the backend; a CPU-culled group
    // that neither visible list reaches draws nothing.
    if (!group.gpu_camera && !add_classic_instance_buffers(pass, group, materials)) {
        return;
    }

    // The opaque model has reordered indices but uses the same set of materials.
    if (pass.layer == Layer::Terrain && (pass.view.use_pvs || m_terrain_lod_active)) {
        const auto& original =
            prepare_terrain_indices(group.model, pass.view.pvs, pass.view.use_pvs);

        add_raster_buffer(m_classic_geometry, original.indices, original.index_bytes);

        // The terrain's sorted opaque copy gets its own compact stream.
        if (group.model < m_opaque.size() && m_opaque[group.model] != group.model) {
            const auto& sorted =
                prepare_terrain_indices(m_opaque[group.model], pass.view.pvs, pass.view.use_pvs);

            add_raster_buffer(m_classic_geometry, sorted.indices, sorted.index_bytes);
        }
    }

    add_classic_material_images(pass, group, materials);
}

// Adds a CPU-culled group's visible instance streams; false when it draws nothing.
bool LevelScene::add_classic_instance_buffers(
    const ClassicInputsPass& pass, const Group& group, const ClassicMaterials& materials
) {
    const bool mobys = pass.layer == Layer::Mobys;
    // CPU draws select the same prepared stream as the VAO in draw_visible_layer.
    const int camera_count = pass.view.plane_count ? group.camera_count : 0;

    // Only the late cutout and metal draws use the wider visibility when culling.
    const bool draws_broad = mobys
                                 ? !m_sweep_moby_blended_off && (materials.metal || pass.authored)
                                 : !m_sweep_translucent_off && (materials.cutout || pass.authored);
    const int pvs_count =
        !pass.view.plane_count || (!pass.state.depth_prepass && !pass.inspection && draws_broad)
            ? group.pvs_count
            : 0;

    // A group that neither visible list reaches draws nothing.
    if (!camera_count && !pvs_count) {
        return false;
    }

    add_raster_buffer(
        m_classic_geometry,
        camera_count == group.count ? group.instances : group.camera_instances,
        static_cast<std::size_t>(camera_count) * sizeof(InstanceData),
        true
    );
    add_raster_buffer(
        m_classic_geometry,
        pvs_count == group.count ? group.instances : group.pvs_instances,
        static_cast<std::size_t>(pvs_count) * sizeof(InstanceData),
        true
    );

    return true;
}

// Adds the images the group's materials sample.
void LevelScene::add_classic_material_images(
    const ClassicInputsPass& pass, const Group& group, const ClassicMaterials& materials
) {
    const bool mobys = pass.layer == Layer::Mobys;
    const bool depth_prepass = pass.state.depth_prepass;

    // Each material slot of the group adds its image.
    for (const int slot : materials.slots) {
        const auto& original = m_materials[static_cast<std::size_t>(slot)];

        // The depth prepass reads no metal material's image, and in static layers only the
        // cutout ones'.
        if (depth_prepass && (original.metal || (!mobys && !original.cutout))) {
            continue;
        }

        const auto& material =
            m_lighting && !depth_prepass
                ? m_lighting->resolve_material(material_model(group.model), slot, original)
                : original;
        m_classic_material_images.push_back(
            material.image >= 0 ? m_textures[static_cast<std::size_t>(material.image)] : m_white
        );
    }
}

// Keeps each classic buffer and image once and adds the layer's own textures.
void LevelScene::finish_classic_inputs(Layer layer, renderer::RenderState& state) {
    std::ranges::sort(m_classic_geometry, {}, &renderer::RasterBuffer::name);
    const auto distinct_buffers =
        std::ranges::unique(m_classic_geometry, {}, &renderer::RasterBuffer::name);
    m_classic_geometry.erase(distinct_buffers.begin(), distinct_buffers.end());
    std::ranges::sort(m_classic_material_images);
    const auto unique = std::ranges::unique(m_classic_material_images);

    m_classic_material_images.erase(unique.begin(), unique.end());

    // Each distinct image becomes a texture the pass can sample, with its mip levels.
    for (auto image : m_classic_material_images) {
        const auto [name, mips] = state.textures.prepare_draw_texture(image);
        m_classic_textures.push_back({name, mips});
    }

    m_classic_textures.push_back({m_lights});

    // Mobys also read the joint palette.
    if (layer == Layer::Mobys) {
        m_classic_textures.push_back({m_palette});
    }

    // The colour pass reads the ambient visibility too; the prepass does not.
    if (!state.depth_prepass) {
        m_classic_textures.push_back({state.surface_lighting.ambient_visibility});
    }
}

bool LevelScene::colour_material_visible(
    const Primitive& primitive, const Material& material, std::uint32_t model, bool authored
) const {
    const bool original =
        authored
        && m_lighting->material_original(material_model(model), primitive.appearance_slot());
    return material_pass_visible(primitive, material, authored, original);
}

// Empties the colour inputs and prepared bindings of the last round.
void LevelScene::clear_colour_inputs() {
    m_classic_geometry.clear();
    m_classic_textures.clear();
    m_moby_effect_geometry.clear();
    m_moby_effect_textures.clear();
    m_moby_overlay_geometry.clear();
    m_moby_overlay_textures.clear();
    m_prepared_materials.clear();
    m_prepared_draw_groups.clear();
}

LevelScene::PreparedLayerColour LevelScene::prepare_layer_colour(const LayerColourDraw& draw) {
    const Layer layer = draw.layer;
    const renderer::RenderState& state = draw.state;
    const bool colour_batch = draw.colour_batch;
    const auto index = static_cast<std::size_t>(layer);

    clear_colour_inputs();
    PreparedLayerColour prepared{};
    const bool mobys = layer == Layer::Mobys;

    ColourRound round{
        draw,
        prepared,
        mobys,
        profiles_moby_colour(layer),
        mobys || !colour_batch || state.opaque_colour_phase == 0,
        !mobys && (!colour_batch || state.opaque_colour_phase == 1),
        !mobys && (!colour_batch || state.opaque_colour_phase < 0) && !m_sweep_translucent_off,
        m_lighting && m_lighting->enhanced_materials_enabled(),
        enhanced_rendering_available(),
        layer == Layer::Terrain && (draw.view.use_pvs || m_terrain_lod_active),
        {},
        {}
    };

    // Mobys sort their pass steps into masks of which steps each kind of group draws.
    if (mobys) {
        round.masks = moby_pass_masks(draw);
    }

    // Each group records the material passes it draws, in order.
    for (std::size_t i = 0; i < m_groups[index].size(); ++i) {
        prepare_group_colour(round, i);
    }

    m_prepared_draw_groups.emplace_back(m_prepared_materials.size());
    prepared.inputs = finish_colour_inputs(m_classic_geometry, m_classic_textures, mobys, state);

    // The effect groups get their own inputs when any effect step draws.
    if (prepared.passes & round.masks.effects) {
        prepared.effect_inputs =
            finish_colour_inputs(m_moby_effect_geometry, m_moby_effect_textures, mobys, state);
    }

    // The overlay groups get their own inputs when the overlay pass draws.
    if (prepared.passes & round.masks.overlay) {
        prepared.overlay_inputs =
            finish_colour_inputs(m_moby_overlay_geometry, m_moby_overlay_textures, mobys, state);
    }

    // The material setup time goes to the stats only when moby colour is profiled.
    if (round.profile) {
        publish_material_setup(state.opaque_colour_phase, round.material_time);
    }

    return prepared;
}

// The masks of the moby steps this colour round draws.
LevelScene::MobyPassMasks LevelScene::moby_pass_masks(const LayerColourDraw& draw) const {
    const auto moby_steps = moby_colour_steps(draw.input.opaque_effects);

    const bool skip_non_glow =
        renderer::render_opt::enabled(renderer::render_opt::Opt::MobyGlowSkip);
    MobyPassMasks masks;

    // Each step is one bit, by its index.
    for (std::size_t i = 0; i < moby_steps.size(); ++i) {
        const auto& step = moby_steps[i];
        const bool blended = step.pass == kMobyTranslucent;
        const bool opaque = step.pass == kMobySolid || step.opacity_split > 0;

        // A step turned off by a sweep switch, or not in this round, takes no bit.
        if ((blended ? m_sweep_translucent_off : !opaque && m_sweep_moby_blended_off)
            || !runs_colour_step(
                draw.colour_batch, draw.state.opaque_colour_phase, opaque, false
            )) {
            continue;
        }

        add_moby_step(masks, step, 1u << i, skip_non_glow);
    }

    return masks;
}

// Adds moby step `step`, bit `bit`, to `masks`.
void LevelScene::add_moby_step(
    MobyPassMasks& masks, const MobyPassStep& step, unsigned bit, bool skip_non_glow
) {
    const bool glow = step.pass == kMobyGlow;

    // The metal step draws the overlay pass, apart from the others.
    if (step.pass == kMobyMetal) {
        masks.overlay = bit;
        return;
    }

    // Effect steps go to the effect masks by the blend modes they take.
    if (step.pass == kMobyEffects) {
        masks.effects |= bit;

        // The step runs for additive (blend 2) effects.
        if (runs_moby_effect_step(step, 2)) {
            masks.additive |= bit;
        }

        // The step runs for billboard (blend 5) effects.
        if (runs_moby_effect_step(step, 5)) {
            masks.billboard |= bit;
        }

        // The step sorts the faces of blend 1 effects.
        if (sorts_moby_effect_faces(step, 1)) {
            masks.effect_winding |= bit;
        }

        return;
    }

    masks.passes |= bit;

    // The translucent steps are kept on their own.
    if (step.pass == kMobyTranslucent) {
        masks.translucent |= bit;
    }

    // A glow step with an opacity split draws in the opaque pass.
    if (glow && step.opacity_split > 0) {
        masks.opaque_glow |= bit;
    }

    // A glow step draws only the glow when non-glow drawing is skipped or the step is split.
    if (glow && (skip_non_glow || step.opacity_split > 0)) {
        masks.glow_only |= bit;
    }
}

// The steps a visible moby group draws by its blend mode; the opaque glow steps are dropped when
// no instance of it has an ambient alpha above one half.
unsigned LevelScene::moby_group_passes(const MobyPassMasks& masks, const Group& group) {
    unsigned passes = masks.effects;

    // Each blend mode takes its own set of steps.
    switch (group.blend) {
        case 0:
            passes = masks.passes;
            break;
        case 2:
            passes = masks.additive;
            break;
        case 5:
            passes = masks.billboard;
            break;
        default:
            break;
    }

    // The opaque glow steps are dropped when no instance of the group has an ambient alpha above
    // one half.
    if ((passes & masks.opaque_glow) && !group.cpu_instances.empty()
        && std::ranges::none_of(group.cpu_instances, [](const InstanceData& instance) {
               return instance.moby_ambient[3] > .5f;
           })) {
        passes &= ~masks.opaque_glow;
    }

    return passes;
}

// Gathers group `i`'s material passes, streams and images for the colour round.
void LevelScene::prepare_group_colour(ColourRound& round, std::size_t i) {
    const auto index = static_cast<std::size_t>(round.draw.layer);
    auto& draw_group = m_prepared_draw_groups.emplace_back(m_prepared_materials.size());
    auto& group = m_groups[index][i];

    // Hidden groups, and blended groups of static layers, draw nothing here.
    if (!m_colour_visible[index][i] || (!round.mobys && group.blend != 0)) {
        return;
    }

    const auto& view = round.draw.view;
    const int opaque_count = view.plane_count ? group.camera_count : group.pvs_count;

    const int translucent_count =
        view.plane_count && round.draw.inspection ? group.camera_count : group.pvs_count;
    unsigned opaque_passes =
        opaque_count ? (round.solid ? kSolidPass : 0u) | (round.cutout ? kCutoutPass : 0u) : 0u;

    // A visible moby draws the steps its blend mode takes.
    if (round.mobys && opaque_count) {
        opaque_passes = moby_group_passes(round.masks, group);
    }

    const unsigned blended_pass = round.translucent && translucent_count ? kBlendedPass : 0u;
    // Chrome and glass use the broader PVS population unless inspecting the camera frustum.
    const unsigned overlay_pass = translucent_count ? round.masks.overlay : 0u;

    // A group with no pass left draws nothing.
    if (!(opaque_passes | blended_pass | overlay_pass)) {
        return;
    }

    // Ordinary moby passes and the effects passes use disjoint blend groups.
    const bool effect_group = group.blend != 0;

    GroupColour colour{
        group,
        draw_group,
        view,
        opaque_passes,
        blended_pass,
        overlay_pass,
        group_sorts_faces(round, group, opaque_passes, blended_pass),
        nullptr,
        effect_group ? m_moby_effect_geometry : m_classic_geometry,
        effect_group ? m_moby_effect_textures : m_classic_textures,
        {}
    };

    finish_group_colour(round, colour);
}

// Whether `group` draws sorted faces this round: its blended pass, the moby translucent step, or
// an effect step that sorts blend 1 or 3 faces.
bool LevelScene::group_sorts_faces(
    const ColourRound& round, const Group& group, unsigned opaque_passes, unsigned blended_pass
) {
    const bool sort_effect_faces =
        (opaque_passes & round.masks.effect_winding) && (group.blend == 1 || group.blend == 3);

    return blended_pass || (opaque_passes & round.masks.translucent) || sort_effect_faces;
}

// Gathers a group's material slots, then its streams and its materials' images.
void LevelScene::finish_group_colour(ColourRound& round, GroupColour& colour) {
    const Group& group = colour.group;

    colour.repair =
        (colour.sort_faces || colour.overlay_pass) && round.draw.input.transparent_back_faces_first
                && group.model < m_repaired_winding.size() && m_repaired_winding[group.model].buffer
            ? &m_repaired_winding[group.model]
            : nullptr;
    m_prepared_material_slots.clear();
    gather_group_slots(round, colour);

    // A group with no visible material draws nothing.
    if (m_prepared_material_slots.empty()) {
        return;
    }

    round.prepared.passes |= colour.draw_group.passes;
    std::ranges::sort(m_prepared_material_slots);
    const auto unique = std::ranges::unique(m_prepared_material_slots);

    m_prepared_material_slots.erase(unique.begin(), unique.end());
    colour.buffers = buffers_of(group.model);
    gather_group_streams(round, colour);
    using Clock = std::chrono::steady_clock;
    const auto material_start = round.profile ? Clock::now() : Clock::time_point{};

    prepare_group_materials(round, colour);

    // The material setup time is added up only when moby colour is profiled.
    if (round.profile) {
        round.material_time += Clock::now() - material_start;
    }
}

// Gathers the material slots of a group's primitives that draw this round: PVS-culled terrain
// reads compact index streams; other layers read their models whole.
void LevelScene::gather_group_slots(ColourRound& round, GroupColour& colour) {
    const auto model = colour.group.model;

    // Other layers than PVS-culled terrain read their models whole.
    if (!round.terrain_pvs) {
        gather_material_slots(
            round,
            colour,
            m_models[model].primitives,
            colour.opaque_passes | colour.blended_pass | colour.overlay_pass
        );
        return;
    }

    // The solid and cutout rounds use material-sorted indices. The translucent
    // round keeps the original order, or filters repaired winding in place.
    // Opaque passes read the sorted copy of the model, when it has one.
    if (colour.opaque_passes) {
        gather_compact_slots(
            round, colour, model < m_opaque.size() ? m_opaque[model] : model, colour.opaque_passes
        );
    }

    // The translucent pass keeps the stored order: with a winding repair, the full model is
    // filtered in place; else the compact stream serves.
    if (colour.blended_pass && colour.repair) {
        gather_material_slots(
            round, colour, m_models[model].primitives, colour.blended_pass, round.draw.view.use_pvs
        );
    } else if (colour.blended_pass) {
        // The compact stream serves.
        gather_compact_slots(round, colour, model, colour.blended_pass);
    }
}

// Gathers the slots of terrain model `model`'s compact stream for `passes`, and the stream.
void LevelScene::gather_compact_slots(
    ColourRound& round, GroupColour& colour, std::uint32_t model, unsigned passes
) {
    const auto& cached =
        prepare_terrain_indices(model, round.draw.view.pvs, round.draw.view.use_pvs);

    round.prepared.rejected_primitives +=
        static_cast<std::uint64_t>(cached.rejected) * std::popcount(passes);

    // A model with every primitive hidden has no compact buffer.
    if (cached.index_bytes) {
        colour.geometry.push_back({cached.indices, cached.index_bytes});
    }

    gather_material_slots(round, colour, cached.primitives, passes);
}

// Adds the passes each of `primitives` draws of `passes` to the group, and its material slot once
// per run of primitives that draw it; with `filter_terrain` the terrain primitives the PVS hides
// are counted and skipped.
void LevelScene::gather_material_slots(
    ColourRound& round,
    GroupColour& colour,
    std::span<const Primitive> primitives,
    unsigned passes,
    bool filter_terrain
) {
    // Each primitive with a visible material adds the passes it draws, and its material slot.
    for (const auto& primitive : primitives) {
        // Terrain primitives the PVS hides are counted and skipped.
        if (filter_terrain && !terrain_primitive_visible(primitive, round.draw.view.pvs)) {
            ++round.prepared.rejected_primitives;
            continue;
        }

        const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];

        // Empty primitives, and ones whose material the colour pass hides, add nothing.
        if (primitive.index_count == 0
            || !colour_material_visible(primitive, material, colour.group.model, round.authored)) {
            continue;
        }

        const unsigned active = primitive_passes(round, colour.group, primitive, passes);

        colour.draw_group.passes |= active;

        // A material adds its slot once per run of primitives that draw it.
        if (active
            && (m_prepared_material_slots.empty()
                || m_prepared_material_slots.back() != primitive.material)) {
            m_prepared_material_slots.push_back(primitive.material);
        }
    }
}

// The passes of `passes` that `primitive` of `group` draws: mobys draw glass and metal only in
// the overlay pass, and the rest by what each step needs; static layers by its material.
unsigned LevelScene::primitive_passes(
    const ColourRound& round, const Group& group, const Primitive& primitive, unsigned passes
) const {
    const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];

    const bool glass =
        round.authored
        && m_lighting->material_glass(material_model(group.model), primitive.material);
    const auto& masks = round.masks;

    // Static layers draw by the material's kind.
    if (!round.mobys) {
        return passes & static_material_passes(glass, material);
    }

    // Glass and metal keep only the overlay pass; other materials lose it.
    if (glass || material.metal) {
        return passes & masks.overlay;
    }

    unsigned active = passes & ~masks.overlay;

    // The glow-only steps need a glow vertex.
    if (!primitive.glow_vertices) {
        active &= ~masks.glow_only;
    }

    // The translucent step draws only cutout materials.
    if (!material.cutout) {
        active &= ~masks.translucent;
    }

    return active;
}

// Adds the vertex, index and instance streams a group's passes read: the non-overlay passes read
// the camera list for opaque draws or inspection and the PVS list for blended ones; the overlay
// pass the camera list when inspecting, else the PVS list.
void LevelScene::gather_group_streams(const ColourRound& round, GroupColour& colour) {
    const auto& view = round.draw.view;
    const unsigned passes = colour.draw_group.passes;
    const bool inspection = round.draw.inspection;

    // The non-overlay passes read the camera list for opaque draws or inspection, and the PVS
    // list for blended ones.
    if (passes & ~round.masks.overlay) {
        const bool camera = view.plane_count && ((passes & colour.opaque_passes) || inspection);
        const bool broad = !view.plane_count || ((passes & colour.blended_pass) && !inspection);

        gather_group_geometry(colour, colour.geometry, camera, broad, colour.sort_faces);
    }

    // The overlay pass reads the camera list when inspecting, else the PVS list.
    if (passes & round.masks.overlay) {
        const bool camera = view.plane_count && inspection;

        gather_group_geometry(colour, m_moby_overlay_geometry, camera, !camera, true);
    }
}

// Adds a group's mesh streams to `inputs`, its repaired winding when `winding`, and its camera
// (`camera`) and PVS (`broad`) instance lists; a GPU-culled group reads its instances from the
// culler.
void LevelScene::gather_group_geometry(
    GroupColour& colour,
    std::vector<renderer::RasterBuffer>& inputs,
    bool camera,
    bool broad,
    bool winding
) {
    const auto& buffers = colour.buffers;
    auto& group = colour.group;

    inputs.push_back({buffers.vertices, buffers.vertex_count * sizeof(Vertex)});
    inputs.push_back({buffers.indices, buffers.index_count * sizeof(std::uint32_t)});

    // The packed positions are read only when the position stream is on and the chunk has them.
    if (m_position_stream && buffers.positions) {
        inputs.push_back({buffers.positions, buffers.vertex_count * 3 * sizeof(float)});
    }

    // Sorted faces read the repaired winding copy.
    if (colour.repair && winding) {
        inputs.push_back({colour.repair->buffer, colour.repair->bytes});
    }

    // GPU-culled groups read their instances from the culler, so they add no instance buffers.
    // The indirect backend owns the GPU streams and their compute-to-draw barriers. The broad
    // list is culled on the GPU too, once, without the camera planes.
    if (group.gpu_camera && broad && !group.gpu_pvs) {
        auto broad_view = colour.view;

        broad_view.plane_count = 0;
        group.gpu_pvs = gpu_batch(group, broad_view);
    }

    // A GPU-culled group adds no instance buffers.
    if (group.gpu_camera) {
        return;
    }

    // The camera-culled instances, when the pass reads them.
    if (camera) {
        inputs.push_back(
            {group.camera_count == group.count ? group.instances : group.camera_instances,
             static_cast<std::size_t>(group.camera_count) * sizeof(InstanceData),
             true}
        );
    }

    // The PVS-culled instances, when the pass reads them.
    if (broad) {
        inputs.push_back(
            {group.pvs_count == group.count ? group.instances : group.pvs_instances,
             static_cast<std::size_t>(group.pvs_count) * sizeof(InstanceData),
             true}
        );
    }
}

// Prepares the colour, emission and upscaled images of each of a group's material slots.
void LevelScene::prepare_group_materials(const ColourRound& round, const GroupColour& colour) {
    const auto& input = round.draw.input;
    auto& state = round.draw.state;
    const auto model = colour.group.model;

    // Each material slot adds its colour, emission and upscaled images.
    for (const int slot : m_prepared_material_slots) {
        const auto& original = m_materials[static_cast<std::size_t>(slot)];
        const bool glass = round.mobys && round.authored
                           && m_lighting->material_glass(material_model(model), slot);

        auto& material_textures =
            round.mobys && (glass || original.metal) ? m_moby_overlay_textures : colour.textures;
        const auto& material =
            m_lighting ? m_lighting->resolve_material(material_model(model), slot, original)
                       : original;
        const auto texture = material.image >= 0 ? m_textures[material.image] : m_white;

        const auto colours = state.textures.prepare_texture_colours(
            texture, input.texture_filter, !material.clamp_s, !material.clamp_t
        );
        unsigned emission = 0;

        // With enhanced rendering, the emission image is read too, white when there is none.
        if (round.enhanced) {
            const auto image =
                material.emission_image >= 0 ? m_textures[material.emission_image] : m_white;
            emission = state.textures.gl_texture(image);
            material_textures.push_back({emission, 1, "material emission"});
        }

        material_textures.push_back({colours.source, 1, "material colour"});

        // An upscaled copy of the colour image is read too, when one exists.
        if (colours.upscaled) {
            material_textures.push_back({colours.upscaled, 1, "upscaled material colour"});
        }

        m_prepared_materials.push_back(
            {slot,
             &material,
             m_lighting ? m_lighting->material_variant(material_model(model), slot) : 0,
             colours,
             emission,
             glass}
        );
    }
}

// Sorts `geometry` and `textures` each once, with the light sets, the ambient visibility and, for
// `mobys`, the joint palette added: the inputs of a colour pass.
renderer::RasterInputs LevelScene::finish_colour_inputs(
    std::vector<renderer::RasterBuffer>& geometry,
    std::vector<renderer::RasterTexture>& textures,
    bool mobys,
    const renderer::RenderState& state
) const {
    std::ranges::sort(geometry, {}, &renderer::RasterBuffer::name);
    const auto buffers = std::ranges::unique(geometry, {}, &renderer::RasterBuffer::name);

    geometry.erase(buffers.begin(), buffers.end());
    textures.push_back({m_lights, 1, "light sets"});
    textures.push_back({state.surface_lighting.ambient_visibility, 1, "ambient visibility"});

    // Mobys read the joint palette, once it exists.
    if (mobys && m_palette) {
        textures.push_back({m_palette, 1, "moby joint palette"});
    }

    std::ranges::sort(textures, {}, &renderer::RasterTexture::name);
    const auto images = std::ranges::unique(textures, {}, &renderer::RasterTexture::name);

    textures.erase(images.begin(), images.end());

    return {geometry, textures, renderer::ColourAttachments::ColourDepth};
}

// Draws a layer, sharing camera visibility between passes only while its inputs remain current.
void LevelScene::draw_layer(
    Layer layer,
    const renderer::FrameInput& input,
    renderer::RenderState& state,
    std::string_view pass_name,
    bool world_view
) {
    // The sky draws in its own plan; no other layer draws there.
    if (!prepare_layer_frame(layer, input, state)) {
        return;
    }

    const bool colour_batch = !state.depth_prepass && batches_opaque_colour()
                              && (state.opaque_colour_phase >= 0 || state.opaque_colour_batched);
    const bool own_colour_pass =
        !state.depth_prepass && (!pass_name.empty() || !enhanced_rendering_available());
    const stats::Scope colour(
        layer_name(layer),
        state.depth_prepass || colour_batch || (own_colour_pass && gl::is_vulkan())
                || layer == Layer::Mobys || layer == Layer::Ties
            ? 0
            : stats::kGpu
    );
    auto& camera_counts = m_camera_culling[static_cast<std::size_t>(layer)];

    // An empty layer has nothing to cull or draw, so its camera counts are cleared.
    if (m_groups[static_cast<std::size_t>(layer)].empty()) {
        camera_counts = {};
        return;
    }

    std::optional<stats::Scope> visibility_scope(std::in_place, "camera visibility");
    LayerCulling cull = layer_culling(layer, input);

    prepare_camera_visibility(cull, state, colour_batch && state.opaque_colour_phase != 0);

    // Fresh visibility tests each group's bounds against the camera; reused visibility keeps the
    // last.
    if (!cull.reuse_camera) {
        // Each group with bounds is tested against the camera planes.
        for (std::size_t i = 0; i < m_groups[static_cast<std::size_t>(layer)].size(); ++i) {
            cull_group(cull, i);
        }
    }

    // Only a freshly prepared GPU batch may seed reuse in later passes.
    if (cull.cache_visibility && !cull.reuse_camera) {
        m_camera_visibility[static_cast<std::size_t>(layer)] =
            {cull.view_projection, cull.pvs_mask, cull.recording, cull.camera_culling_off};
    }

    visibility_scope.reset();

    // The camera counts go to the stats overlay when it is on.
    if (stats::enabled()) {
        const auto& names = layer_gauge_names(layer);

        stats::gauge(names.camera_submitted, static_cast<double>(camera_counts.submitted));
        stats::gauge(names.camera_culled, static_cast<double>(camera_counts.rejected));
    }

    draw_culled_layer(
        {layer, input, state, pass_name, world_view, colour_batch, own_colour_pass}, cull
    );
}

// Readies the frame for a layer's draw; false for the sky, drawn here in its own plan.
bool LevelScene::prepare_layer_frame(
    Layer layer, const renderer::FrameInput& input, renderer::RenderState& state
) {
    // Sky owns one scoped shadow/atmosphere/colour plan; levels without sky prepare transport at terrain.
    if (layer == Layer::Sky) {
        draw_sky(input, state, SkyShells::All);
        return false;
    }

    sync_position_stream();

    // The lighting's deformation is updated before any layer draws.
    if (m_lighting) {
        m_lighting->prepare_deformation(input, *this);
    }

    // The mobys' wetness is updated with the joint palette before they draw.
    if (layer == Layer::Mobys && m_lighting) {
        m_lighting->prepare_wetness(input, m_palette, m_wetness_hero);
    }

    // A missing sky bucket must still prepare the same transport before world colour.
    if (layer == Layer::Terrain && !state.depth_prepass && !state.atmosphere_prepared) {
        prepare_atmosphere(input, state);
    }

    // Terrain prepares the world's shadows once a frame, before the first colour pass.
    if (layer == Layer::Terrain && !state.depth_prepass && !state.world_shadows_prepared) {
        prepare_shadows(input, state);
        state.world_shadows_prepared = true;
    }

    return true;
}

// The camera, planes and PVS mask `layer` is culled with this pass.
LevelScene::LayerCulling LevelScene::layer_culling(Layer layer, const renderer::FrameInput& input) {
    LayerCulling cull;
    const auto& cull_camera = input.culling_camera ? *input.culling_camera : input.camera;
    const auto preview = inspection_clip(input);

    cull.layer = layer;
    cull.view_projection =
        preview.value_or(renderer::multiply(cull_camera.projection, cull_camera.view));
    cull.inspection = preview.has_value();
    const bool shadow_inspection = cull.inspection && input.culling_inspection.value_or(0) != 0;

    // The static groups the camera does not see are left out: a level's ties and shrubs are
    // hundreds of draws, most of them behind or beside the camera.
    cull.sides = frustum_sides(cull.view_projection);
    cull.planes = camera_planes(cull.view_projection, cull.sides);
    static const bool& camera_culling_disabled = stats::probe(
        "OPENRAC_CAMERA_INSTANCE_CULL_OFF", "Profiling reference: aggregate-group camera culling"
    );
    // Inspection must show frustum rejection even if a profiling override disables normal culling.
    cull.camera_culling_off = camera_culling_disabled && !cull.inspection;
    static const bool& pvs_off =
        stats::probe("OPENRAC_PVS_OFF", "Profiling reference: disable baked camera visibility");
    // Shadow casters can lie outside the gameplay camera's baked visibility set.
    // A camera the game did not make (input.pvs_bypass) sees what the zone mask would cull, so the
    // mask is not applied: ties, shrubs, mobys and terrain, on the CPU and the GPU path alike.
    const bool skip_pvs = pvs_off || shadow_inspection || input.pvs_bypass;

    cull.pvs_off = pvs_off;
    // A game that gives its own frame mask needs no baked grid (Going Commando's, whose levels
    // have none exported): Pvs::follow takes the game's there.
    cull.use_pvs = !skip_pvs && (!m_pvs.grid.empty() || m_pvs.game.has_value());
    cull.pvs_mask = Pvs::all_visible();

    // With the PVS on, the mask is the camera's cell, followed across frames when history is kept.
    if (cull.use_pvs) {
        cull.pvs_mask = input.keep_pvs_history ? m_pvs.follow(cull_camera.position)
                                               : m_pvs.select(cull_camera.position);
    }

    return cull;
}

// Decides whether `cull`'s layer reuses the last camera visibility (`reuse_camera` before the
// GPU cache is asked), starts fresh visibility otherwise, and sets up the GPU culling view.
void LevelScene::prepare_camera_visibility(
    LayerCulling& cull, const renderer::RenderState& state, bool reuse_camera
) {
    const auto index = static_cast<std::size_t>(cull.layer);

    cull.gpu = gpu_driven();
    cull.cache_visibility =
        cull.gpu && (state.depth_prepass || state.reuse_prepass_depth)
        && renderer::render_opt::enabled(renderer::render_opt::Opt::CameraVisibilityReuse);
#if defined(OPENRAC_VULKAN)
    // Recording identity prevents cached batches surviving a frame or readback flush.
    if (cull.cache_visibility) {
        cull.recording = vkgl::gpu_instance_recording();
    }
#endif
    const auto& prepared = m_camera_visibility[index];

    // Even a colour round must rebuild if a readback started another recording.
    if (cull.cache_visibility) {
        reuse_camera = cull.recording != 0 && prepared.recording == cull.recording
                       && prepared.clip == cull.view_projection && prepared.mask == cull.pvs_mask
                       && prepared.culling_off == cull.camera_culling_off;
    }

    // Fresh visibility starts with every group visible and no counts.
    if (!reuse_camera) {
        m_camera_culling[index] = {};
        m_colour_visible[index].assign(m_groups[index].size(), true);
    }

    cull.reuse_camera = reuse_camera;
    cull.gpu_view.planes = cull.planes;
    stats::gauge("gpu driven mesh", cull.gpu ? 1 : 0);
    cull.gpu_view.plane_count = cull.camera_culling_off ? 0u : 6u;
    cull.gpu_view.pvs = cull.pvs_mask;
    cull.gpu_view.use_pvs = cull.use_pvs;
}

// Tests group `i` of `cull`'s layer against the camera and the PVS and counts what survives.
void LevelScene::cull_group(LayerCulling& cull, std::size_t i) {
    const auto index = static_cast<std::size_t>(cull.layer);
    auto& group = m_groups[index][i];
    auto& camera_counts = m_camera_culling[index];
    const bool visible = !group.bounded || (cull.layer == Layer::Mobys && cull.camera_culling_off)
                         || !group_outside(cull, group);

    m_colour_visible[index][i] = visible;
    group.gpu_camera = group.gpu_pvs = {};

    // On the GPU path the group is culled per instance by the GPU, or sent nowhere.
    if (cull.gpu) {
        cull_group_on_gpu(cull, group, visible);
        return;
    }

    update_pvs_survivors(cull, group);
    cull.pvs_rejected += group.count - group.pvs_count;
    camera_counts.candidates += group.count;

    // A group outside the camera is counted as culled.
    if (!visible) {
        camera_counts.rejected += group.count;
        return;
    }

    // With camera culling off, the PVS survivors are what is drawn.
    if (cull.camera_culling_off) {
        camera_counts.submitted += group.pvs_count;
        camera_counts.rejected += group.count - group.pvs_count;
        return;
    }

    update_camera_survivors(cull, group);
    camera_counts.submitted += group.camera_count;
    camera_counts.rejected += group.count - group.camera_count;

    // Count the instances that have no bounds, which the camera test cannot cull.
    for (const auto& bounds : group.caster_bounds) {
        camera_counts.unbounded += !bounds.valid;
    }
}

// Whether `group`'s bounds lie wholly outside `cull`'s camera: all six planes in an inspection
// view, the four sides otherwise.
bool LevelScene::group_outside(const LayerCulling& cull, const Group& group) const {
    return cull.inspection ? outside(cull.planes, group.low, group.high)
                           : outside(cull.sides, group.low, group.high);
}

// Counts `group` on the GPU path: one outside the camera is culled and sent nowhere; a visible
// one is culled per instance by the GPU, its counts upper bounds.
void LevelScene::cull_group_on_gpu(LayerCulling& cull, Group& group, bool visible) {
    auto& camera_counts = m_camera_culling[static_cast<std::size_t>(cull.layer)];

    // On the GPU path, a group outside the camera is counted as culled and sent nowhere.
    if (!visible) {
        camera_counts.candidates += group.count;
        camera_counts.rejected += group.count;
        group.pvs_count = group.count;
        group.camera_count = 0;
        return;
    }

    group.gpu_camera = gpu_batch(group, cull.gpu_view);
    group.pvs_count = group.camera_count = group.count;
    camera_counts.candidates += group.count;
    camera_counts.submitted += group.count;  // candidate upper bound; GPU counts are asynchronous
    group.camera_valid = group.pvs_valid = false;
}

// On the CPU path, keeps `group`'s PVS survivors current: without the PVS every instance survives
// it; else the survivors are rebuilt when the mask changed.
void LevelScene::update_pvs_survivors(const LayerCulling& cull, Group& group) {
    const bool stale = !group.pvs_valid || group.pvs_mask != cull.pvs_mask;

    // Without the PVS, a new mask makes the camera list stale too.
    if (!cull.use_pvs) {
        // A new mask makes the camera list stale too.
        if (stale) {
            group.camera_valid = false;
        }

        group.pvs_count = group.count;
        group.pvs_mask = cull.pvs_mask;
        group.pvs_valid = true;
        return;
    }

    // A current list is kept.
    if (!stale) {
        return;
    }

    m_pvs_survivors.clear();

    // UI instances (moby_light alpha above 1.5) and the ones the mask shows survive.
    for (std::size_t n = 0; n < group.cpu_instances.size(); ++n) {
        // The PVS leaves a UI instance in, and keeps an instance whose zone the mask shows.
        if (group.cpu_instances[n].moby_light[3] > 1.5f
            || Pvs::visible(cull.pvs_mask, group.occlusion[n])) {
            m_pvs_survivors.push_back(group.cpu_instances[n]);
        }
    }

    group.pvs_count = static_cast<int>(m_pvs_survivors.size());
    fill_compact_group(
        group, group.pvs_count, {group.pvs_vao, group.pvs_instances}, m_pvs_survivors
    );
    group.pvs_mask = cull.pvs_mask;
    group.pvs_valid = true;
    group.camera_valid = false;
}

// Rebuilds `group`'s camera survivors when the clip matrix or the PVS list changed: each instance
// outside the PVS or the camera is dropped; UI instances always stay.
void LevelScene::update_camera_survivors(const LayerCulling& cull, Group& group) {
    // A current list is kept.
    if (group.camera_valid && group.camera_clip == cull.view_projection) {
        return;
    }

    m_camera_survivors.clear();

    // Each instance outside the PVS or the camera is dropped; UI instances always stay.
    for (std::size_t n = 0; n < group.cpu_instances.size(); ++n) {
        const auto& bounds = group.caster_bounds[n];
        const bool ui = group.cpu_instances[n].moby_light[3] > 1.5f;

        // An instance the PVS hides is dropped.
        if (cull.use_pvs && !ui && !Pvs::visible(cull.pvs_mask, group.occlusion[n])) {
            continue;
        }

        // An instance with bounds wholly outside the camera is dropped.
        if (bounds.valid && !ui && outside(cull.planes, bounds.low, bounds.high)) {
            continue;
        }

        m_camera_survivors.push_back(group.cpu_instances[n]);
    }

    group.camera_count = static_cast<int>(m_camera_survivors.size());
    fill_compact_group(
        group, group.camera_count, {group.camera_vao, group.camera_instances}, m_camera_survivors
    );
    group.camera_clip = cull.view_projection;
    group.camera_valid = true;
}

// Writes `survivors`, `count` of `group`'s instances, into its compact vertex array and buffer
// `compact`, made the first time and reused after; none is needed when all or none survive.
void LevelScene::fill_compact_group(
    const Group& group,
    int count,
    CompactBuffers compact,
    const std::vector<InstanceData>& survivors
) {
    // A compact buffer is needed only when some instances survive and some do not.
    if (!count || count == group.count) {
        return;
    }

    Group target;

    // The compact vertex array and buffer are made the first time and reused after.
    if (!compact.vao) {
        target = make_group(group.model);
        compact.vao = target.vao;
        compact.instances = target.instances;
    } else {
        target.vao = compact.vao;
        target.instances = compact.instances;
    }

    fill_group(target, survivors, GL_STREAM_DRAW);
}

// Prepares a culled layer's colour, declares its reads and draws it, in its own pass when it
// has one.
void LevelScene::draw_culled_layer(const LayerDrawPass& pass, const LayerCulling& cull) {
    const Layer layer = pass.layer;
    renderer::RenderState& state = pass.state;

    const bool prepared_colour =
        !state.depth_prepass
        && (prepares_scenery_colour(layer)
            || (pass.world_view && !pass.own_colour_pass && prepares_moby_colour(layer)));
    const LayerColourDraw colour{
        layer,
        pass.input,
        state,
        cull.gpu_view,
        cull.inspection,
        pass.colour_batch,
        !cull.pvs_off && (!m_pvs.grid.empty() || m_pvs.game),
        cull.pvs_rejected,
        pass.world_view
    };
    const auto layer_colour =
        prepared_colour ? prepare_colour_timed(colour) : PreparedLayerColour{};
    const auto draw = [&] {
        std::optional<stats::Scope> timing;

        // Time raster work inside its own Vulkan pass.
        if (pass.own_colour_pass && gl::is_vulkan()) {
            timing.emplace(layer_name(layer), stats::kGpu);
        }

        draw_visible_layer(colour, prepared_colour ? &layer_colour : nullptr);
    };

    // The enclosing prepass owns the attachments. Declare reads after culling chooses the streams.
    if (state.depth_prepass && gl::is_vulkan()) {
        const auto reads = renderer::raster_reads(
            "depth prepass mesh inputs",
            classic_colour_inputs(layer, state, cull.gpu_view, cull.inspection)
        );

        // A layer whose reads cannot be declared cannot draw in the prepass.
        if (!reads) {
            throw std::runtime_error(reads.error().message);
        }
    }

    // Enhanced world buckets and the depth prepass already have an enclosing pass.
    if (!pass.own_colour_pass || prepared_colour) {
        draw();
        return;
    }

    const auto inputs = classic_colour_inputs(layer, state, cull.gpu_view, cull.inspection);

    // Standalone layer draws preserve the original blend and material order.
    renderer::raster_pass(
        pass.pass_name.empty() ? layer_name(layer) : pass.pass_name,
        state.target,
        inputs,
        std::cref(draw)
    );
}

// Prepares a layer's colour, the mobys' timed on their own.
LevelScene::PreparedLayerColour LevelScene::prepare_colour_timed(const LayerColourDraw& draw) {
    std::optional<stats::Scope> timing;

    // The mobys' colour preparation is timed on its own.
    if (draw.layer == Layer::Mobys) {
        timing.emplace("mobys prepare colour");
    }

    return prepare_layer_colour(draw);
}

// The state one draw_visible_layer call shares between its steps.
struct LevelScene::VisibleLayer {
    const LayerColourDraw& draw;                    // The layer, frame and options drawn.
    const PreparedLayerColour* prepared = nullptr;  // The layer's prepared colour, if any.
    std::vector<Group>& groups;                     // The layer's groups.
    const std::vector<bool>& visible;               // Which groups the colour pass shows.
    bool enhanced_materials = false;                // Whether the lighting's materials are on.
    std::uint64_t pvs_primitives_rejected = 0;      // The primitives the PVS hid.
    bool cut = false;                               // The mobys are cut at the picture's sides.
    bool precise = false;                           // Precise depth is on.
    renderer::Mat4 drawn_clip{};                    // The camera's projection and view.
    bool palettes = false;                          // The joint palettes (live mobys) are bound.
    bool mobys = false;                             // The layer is the mobys'.
    bool profile = false;                           // The moby colour breakdown is profiled.
    bool depth_copies = false;                      // The layer has depth-only copies (blend 6).
    MobyRecordingProfile breakdown{};               // The moby colour breakdown.
    // The material state the program holds now (flush): none yet.
    int set_material = -1;
    std::uint64_t set_variant = 0;
    renderer::TextureHandle set_texture = 0;  // bound on unit 0 (and its colours) for `program`
    int set_wrap = -1;                        // and its clamp: bit 0 across, bit 1 down
    unsigned set_emission_texture = 0;
    int set_cutout = -1;
    decltype(Material::colour) set_colour{};
    bool colour_set = false;
    const renderer::Shader* program = nullptr;  // The program bound now.
    bool program_depth_matched = false;         // Whether it was set up for a depth-matched pass.
    bool program_prepared = false;              // Whether it was set up for a prepared pass.
    std::uint64_t rigid_prepass_draws = 0;      // The draws of the rigid prepass.
    std::uint64_t empty_prepass_groups = 0;     // The groups the rigid prepass skipped.

    // Forgets the material state the program held.
    void forget_material() {
        set_material = -1;
        set_texture = 0;
        set_wrap = -1;
        set_cutout = -1;
        colour_set = false;
    }
};

// One step of draw_visible_layer: a moby step, or a static layer's solid, cutout or blended pass.
struct LevelScene::VisibleStep {
    MobyPassStep moby_step{};           // The moby step; none for the static layers.
    int pass = 0;                       // The pass the step draws.
    unsigned pass_bit = 0;              // The step's bit in the prepared passes.
    bool effects = false;               // The mobys' effect step.
    bool opaque_fragment = false;       // An opaque fragment step.
    bool solid = false;                 // The static layers' solid pass.
    bool sweep_translucent = false;     // The static blended pass, outside the prepass.
    bool reused = false;                // Drawn over the reused prepass depth.
    bool force_probe_fallback = false;  // The sweep forces the probe fallback.
    bool rigid_prepass = false;         // The static groups' prepass draws with the rigid program.
    bool depth_matched = false;         // The step's colour matches the prepass depth.
    bool metal = false;                 // The mobys' metal step.
    bool translucent = false;           // The blended pass.
    bool cutouts = false;               // The static layers' cutout pass.
    const char* moby_pass_name = "";    // The moby step's name.
    const renderer::Shader* rigid = nullptr;            // The rigid depth program.
    const renderer::Shader* depth_reference = nullptr;  // The step's own depth program.
    int cutout = -1;                                    // The program's cutout uniform.
    int colour = -1;                                    // The program's material colour uniform.
    GLenum reused_func = GL_GEQUAL;          // The depth test over the reused prepass depth.
    bool premultiplied = false;              // The blend is premultiplied (glass).
    std::optional<stats::Scope> layer_pass;  // The step's GPU timing.
};

// One group drawn in a step: its instances and the run of primitives being joined.
struct LevelScene::VisibleGroup {
    Group& g;                                 // The group.
    std::size_t gi = 0;                       // Its index in the layer.
    bool culled = false;                      // It draws its camera-culled list.
    int instances = 0;                        // The instances it draws.
    bool group_rigid = false;                 // It draws with the rigid prepass program.
    renderer::GpuInstanceBatch batch{};       // Its GPU-culled batch.
    const RepairedWinding* repair = nullptr;  // Its model's repaired faces, if sorted.
    bool filter_repaired_terrain = false;     // Repaired terrain filtered by the PVS here.
    bool compact_indices = false;             // It draws from a compact stream.
    std::uint32_t run_first = 0;              // The run's first draw index.
    std::uint32_t run_source_first = 0;       // Original range for layer selection.
    int run_short_base = -1;                  // Negative for the original 32-bit index stream.
    std::uint32_t run_count = 0;              // The run's index count.
    int run_material = -1;                    // The run's material.
    int previous_bulk_material = -1;          // The last opaque run's material (Vulkan stats).
    bool uv_scrolled = false;                 // It set a class texture scroll on the program.
};

// The bindings that pick one run's material.
struct LevelScene::RunMaterial {
    const Material& original;              // The level's material.
    const PreparedMaterialDraw* prepared;  // The prepared bindings, if any.
    bool enhanced = false;                 // The lighting's authored materials apply.
    std::uint64_t variant = 0;             // The material's variant.
};

// The options that choose a colour step's shader.
struct LevelScene::ColourShaderFlags {
    bool early = false;                 // Opaque colour reads the cached early lighting.
    bool batch_shader = false;          // The batched colour round's shader.
    bool specialisation_off = false;    // The unspecialised reference.
    bool fast_blended = false;          // The cheaper probe light on blended passes.
    bool static_translucent = false;    // The static blended packets' own shader.
    bool early_blended = false;         // The fringes read the early lighting.
    bool baked_probe_fallback = false;  // The baked probe fallback replaces the general shaders.
};

// Draws one layer's visible groups in their colour steps, or its depth prepass.
void LevelScene::draw_visible_layer(
    const LayerColourDraw& draw, const PreparedLayerColour* prepared_colour
) {
    const auto index = static_cast<std::size_t>(draw.layer);

    VisibleLayer drawn{
        .draw = draw,
        .prepared = prepared_colour,
        .groups = m_groups[index],
        .visible = m_colour_visible[index],
        .enhanced_materials = m_lighting && m_lighting->enhanced_materials_enabled(),
        .pvs_primitives_rejected = prepared_colour ? prepared_colour->rejected_primitives : 0,
    };

    begin_visible_layer(drawn);
    // Mobys in two passes: their solid faces, then their glow faces blended over them as the GS
    // blends them (ALPHA 0x44: (Cs - Cd) As + Cd), without writing depth.
    // Then the translucent texels of cutout materials, blended the same way, without depth.
    // Mobys: a fourth pass for those MobyProc blends (Instance::blend), then a fifth for the metal
    // packets (the shine pass), after everything else.
    // The static layers: their opaque materials without a cutout (solid), then the opaque texels
    // of the cutout ones, then those cutouts' translucent texels.
    drawn.mobys = draw.layer == Layer::Mobys;
    drawn.profile = !draw.state.depth_prepass && profiles_moby_colour(draw.layer);
    // The mobys' glow pass runs twice (scene/moby_passes.h): its texels at or above the GS's alpha
    // reference first, writing depth, then the rest without.
    const auto moby_steps = moby_colour_steps(draw.input.opaque_effects);
    const int steps = drawn.mobys ? static_cast<int>(moby_steps.size()) : 3;

    // Depth-only copies (blend 6) switch the colour writes per group; others leave the mask alone.
    drawn.depth_copies = drawn.mobys && std::ranges::any_of(drawn.groups, [](const Group& g) {
                             return g.blend == 6;
                         });

    // Draw the layer's steps in order: the moby steps for mobys, else the solid, cutout and blended
    // passes.
    for (int step = 0; step < steps; ++step) {
        VisibleStep visible_step;

        visible_step.moby_step =
            drawn.mobys ? moby_steps[static_cast<std::size_t>(step)] : MobyPassStep{};
        visible_step.pass = drawn.mobys ? visible_step.moby_step.pass : step;
        visible_step.pass_bit = 1u << step;
        const StepStart start = start_visible_step(drawn, visible_step);

        // The depth prepass stops at its first step that is not opaque.
        if (start == StepStart::Stop) {
            break;
        }

        // A step this round leaves out is skipped.
        if (start == StepStart::Skip) {
            continue;
        }

        run_visible_step(drawn, visible_step);
    }

    finish_visible_layer(drawn);
}

// Turns on the layer's clip planes, depth range and textures, and the colour passes' GL state.
void LevelScene::begin_visible_layer(VisibleLayer& drawn) const {
    const Layer layer = drawn.draw.layer;
    const renderer::FrameInput& input = drawn.draw.input;
    const renderer::RenderState& state = drawn.draw.state;

    // On a target wider than the game's picture, the 2D layer's mobys are cut at the picture's sides
    // (mesh.vert).
    // An ES driver without GL_EXT_clip_cull_distance has no clip planes (renderer/gl/shader.h,
    // es_source), nor has Vulkan on Mali (renderer/vulkan/pipelines/shader_compiler.cpp,
    // vertex_clip_distance).
    drawn.cut = layer == Layer::Mobys && state.target.picture_scale_x < 1.0f
                && (!gl::is_es() || gl::has_extension("GL_EXT_clip_cull_distance"));

    // The two side clip planes are on only while the cut mobys draw.
    if (drawn.cut) {
        glEnable(GL_CLIP_DISTANCE0);
        glEnable(GL_CLIP_DISTANCE1);
    }

    // Precise depth (renderer/gl/precise_depth.h): the world's draws send clip-space z to the window as
    // it is, with the camera's projection in that form, so the same depth lands there with 32-bit
    // float precision; everything else keeps GL's form.
    drawn.precise = renderer::precise_depth();

    // Precise depth maps clip-space z from 0 to 1, as the projection expects.
    if (drawn.precise) {
        glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    }

    drawn.drawn_clip = renderer::multiply(
        drawn.precise ? renderer::zero_to_one(input.camera.projection) : input.camera.projection,
        input.camera.view
    );
    // The joint palettes (live mobys): unit 1; the textures go on unit 0.
    drawn.palettes = layer == Layer::Mobys && m_palette != 0;
    glActiveTexture(GL_TEXTURE0 + kLightUnit);
    glBindTexture(GL_TEXTURE_2D, m_lights);

    // The joint palette is bound for live mobys and for the batched colour round.
    if (drawn.palettes || drawn.draw.colour_batch) {
        glActiveTexture(GL_TEXTURE0 + kPaletteUnit);
        glBindTexture(GL_TEXTURE_2D, m_palette);
    }

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);  // reversed depth
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);  // the editor's materials are double-sided
    glActiveTexture(GL_TEXTURE0);
}

// The frame's uniforms, on the program the next passes draw with: the solid one for the static
// layers' opaque materials without a cutout (mesh.frag, OPENRAC_SOLID), the general one else.
void LevelScene::use_visible_shader(
    const VisibleLayer& drawn, const renderer::Shader& shader, bool depth_matched, bool prepared
) {
    const renderer::RenderState& state = drawn.draw.state;

    shader.use();
    glUniformMatrix4fv(shader.uniform("view_projection"), 1, GL_FALSE, drawn.drawn_clip.data());
    bind_terrain_morph(shader, drawn.draw.layer);
    glUniform1i(shader.uniform("clip_zero_to_one"), drawn.precise ? 1 : 0);
    glUniform1f(shader.uniform("picture_scale"), state.target.picture_scale_x);

    // The depth prepass needs only the transform, skinning and texture units; it shades nothing.
    if (state.depth_prepass) {
        bind_prepass_uniforms(drawn, shader);
        return;
    }

    bind_ambient_visibility(state, shader);
    bind_visible_lights(drawn, shader);
    bind_visible_lighting(drawn, shader, depth_matched);

    // An unprepared pass declares its shader reads here.
    if (!prepared) {
        const auto reads = renderer::graphics_shader_reads("world colour inputs");

        // A pass whose reads cannot be declared cannot draw.
        if (!reads) {
            throw std::runtime_error(reads.error().message);
        }
    }
}

// The depth prepass's uniforms: the view, skinning and texture units.
void LevelScene::bind_prepass_uniforms(const VisibleLayer& drawn, const renderer::Shader& shader) {
    glUniformMatrix4fv(shader.uniform("view"), 1, GL_FALSE, drawn.draw.input.camera.view.data());
    glUniform1i(shader.uniform("skinning"), drawn.palettes ? 1 : 0);
    glUniform1i(shader.uniform("palette_texture"), static_cast<GLint>(kPaletteUnit));
    glUniform1i(shader.uniform("light_texture"), static_cast<GLint>(kLightUnit));
    glUniform1i(shader.uniform("tex_T0"), 0);
}

// The ambient visibility (GTAO) uniforms, and its texture on unit 11 when there is one.
void LevelScene::bind_ambient_visibility(
    const renderer::RenderState& state, const renderer::Shader& shader
) {
    glUniform1i(
        shader.uniform("gtao_enabled"), state.surface_lighting.ambient_visibility != 0 ? 1 : 0
    );
    glUniform1i(shader.uniform("gtao_visibility"), 11);

    // The ambient visibility texture is bound on unit 11 when there is one.
    if (state.surface_lighting.ambient_visibility != 0) {
        glActiveTexture(GL_TEXTURE0 + 11);
        glBindTexture(GL_TEXTURE_2D, state.surface_lighting.ambient_visibility);
        glActiveTexture(GL_TEXTURE0);
    }
}

// The shader's point_lit mode for a layer (mesh.vert): the rules' own number for terrain; 3 for
// the ties and shrubs of a game whose LightTies and LightShrubs merge a third light from them
// (Going Commando's are lit again on the CPU instead, tie_relight.h); 0 for anything else.
int LevelScene::world_point_lit(Layer layer) const {
    // Terrain takes the lights by its game's rule.
    if (layer == Layer::Terrain) {
        return static_cast<int>(m_point_light_rules);
    }

    const bool scenery = layer == Layer::Ties || layer == Layer::Shrubs;

    return scenery && m_point_light_rules == PointLightRules::ByReach ? 3 : 0;
}

// The lighting switch, skinning, light sets and point lights' uniforms.
void LevelScene::bind_visible_lights(const VisibleLayer& drawn, const renderer::Shader& shader) {
    const Layer layer = drawn.draw.layer;

    // The terrain's vertex colours are the game's own lighting (the extractor lights it as
    // LightTfrags does): it gets no viewer sun.
    glUniform1i(shader.uniform("lighting"), lighting && layer != Layer::Terrain ? 1 : 0);
    glUniform1i(shader.uniform("skinning"), drawn.palettes ? 1 : 0);
    glUniform1i(shader.uniform("palette_texture"), static_cast<GLint>(kPaletteUnit));
    glUniform1i(shader.uniform("light_texture"), static_cast<GLint>(kLightUnit));
    bind_light_sets(shader);
    std::array<float, 32> point_positions{};
    std::array<float, 32> point_colours{};

    // Split the eight point lights, each a colour then a position, into the shader's two arrays.
    for (std::size_t i = 0; i < 8; ++i) {
        std::copy_n(m_point_lights.data() + i * 8, 4, point_colours.data() + i * 4);
        std::copy_n(m_point_lights.data() + i * 8 + 4, 4, point_positions.data() + i * 4);
    }

    glUniform4fv(shader.uniform("probe_point_position"), 8, point_positions.data());
    glUniform4fv(shader.uniform("probe_point_colour"), 8, point_colours.data());
    const int point_lit = world_point_lit(layer);

    glUniform1i(shader.uniform("point_lit"), point_lit);

    // A layer lit by point lights gets the lights' full table.
    if (point_lit != 0) {
        glUniform4fv(shader.uniform("world_point_lights"), 16, m_point_lights.data());
    }

    // Mobys get their point lights, two vectors each, when any are near.
    if (!m_moby_point_lights.empty()) {
        glUniform4fv(
            shader.uniform("moby_point_lights"),
            static_cast<GLsizei>(m_moby_point_lights.size() * 2),
            m_moby_point_lights.front().data()
        );
    }
}

// The registered lighting's, the shadows', the fog's and the passes' uniforms.
void LevelScene::bind_visible_lighting(
    const VisibleLayer& drawn, const renderer::Shader& shader, bool depth_matched
) {
    const renderer::FrameInput& input = drawn.draw.input;

    // The registered lighting's uniforms; without it the shader keeps the game's lighting.
    if (m_lighting) {
        m_lighting->bind(
            shader, drawn.draw.layer, m_hero_enabled || m_sun_enabled, &input.camera, depth_matched
        );
    }

    // The registered lighting's wetness too.
    if (m_lighting) {
        m_lighting->bind_wetness(shader);
    }

    bind_sun_shadow(shader, input.camera, input.shadow_filter);
    bind_cloud_shadows(shader, input, drawn.draw.world_view);

    // The early lighting's result, where registered lighting drew one.
    if (m_lighting) {
        m_lighting->bind_early(shader, input, drawn.draw.state);
    }

    bind_hero_shadow(shader);
    const auto fog = visible_fog();
    glUniform4fv(shader.uniform("fog_colour"), 1, fog.colour.data());
    glUniform4fv(shader.uniform("fog_params"), 1, fog.params.data());
    glUniformMatrix4fv(shader.uniform("view"), 1, GL_FALSE, input.camera.view.data());
    glUniform1i(shader.uniform("effect_pass"), 0);
    glUniform1i(shader.uniform("metal_pass"), 0);

    // Bind deformation descriptors before capture; every group restores its own enable flag before
    // drawing.
    if (m_lighting && renderer::colour_graph_enabled()) {
        m_lighting->bind_deformation(shader, false);
    }
}

// Sets up `step` from its pass: Skip when this round leaves it out, Stop when the depth prepass
// reaches a step that is not opaque.
LevelScene::StepStart LevelScene::start_visible_step(
    const VisibleLayer& drawn, VisibleStep& step
) const {
    const renderer::RenderState& state = drawn.draw.state;
    const bool mobys = drawn.mobys;
    const int pass = step.pass;

    step.effects = mobys && pass == kMobyEffects;

    // A prepared step that no group draws is skipped.
    if (drawn.prepared && !(drawn.prepared->passes & step.pass_bit)) {
        return StepStart::Skip;
    }

    step.opaque_fragment = step.moby_step.opacity_split > 0;
    const bool opaque = mobys ? pass == 0 || step.opaque_fragment : pass <= 1;

    // The depth prepass draws only opaque steps, which come first, so it stops at the first other.
    if (state.depth_prepass && !opaque) {
        return StepStart::Stop;
    }

    // A step outside this round of the batched colour is skipped.
    if (!runs_colour_step(
            drawn.draw.colour_batch, state.opaque_colour_phase, opaque, !mobys && pass == 0
        )) {
        return StepStart::Skip;
    }

    step.solid = !mobys && pass == 0;
    step.sweep_translucent = !state.depth_prepass && pass == 2;

    // The sweep's experiment that leaves the static blended pass out.
    if (step.sweep_translucent && m_sweep_translucent_off) {
        return StepStart::Skip;
    }

    // The sweep's other experiment: the mobys' late glow, blended and metal draws.
    if (m_sweep_moby_blended_off && mobys && !state.depth_prepass && !opaque
        && pass != kMobyTranslucent) {
        return StepStart::Skip;
    }

    return StepStart::Draw;
}

// Draws one step of the layer: its timing, program and state, then its groups, recorded through
// the colour graph when prepared.
void LevelScene::run_visible_step(VisibleLayer& drawn, VisibleStep& step) {
    time_visible_step(drawn, step);
    const renderer::Shader* selected = select_step_shader(drawn, step);
    CpuInterval shader_setup(drawn.profile ? &drawn.breakdown.shader : nullptr);

    bind_step_program(drawn, step, *selected);
    set_step_state(drawn, step);
    shader_setup.stop();

    // A prepared step records through the colour graph with its declared inputs; else it draws
    // now.
    if (drawn.prepared) {
        record_visible_step(drawn, step);
    } else {
        draw_step_groups(drawn, step);
    }
}

// Names and starts the step's GPU timing: each static layer's passes in the late round, the moby
// steps in the late round, and the mobys' glow and effect steps always.
void LevelScene::time_visible_step(const VisibleLayer& drawn, VisibleStep& step) {
    const Layer layer = drawn.draw.layer;
    const renderer::RenderState& state = drawn.draw.state;
    const bool mobys = drawn.mobys;
    const int pass = step.pass;

    step.reused =
        state.reuse_prepass_depth && !state.depth_prepass && (mobys ? pass == 0 : pass <= 1);

    // Each static layer's passes are timed on the GPU under their own names in the late round.
    if ((layer == Layer::Terrain || layer == Layer::Ties || layer == Layer::Shrubs)
        && !state.depth_prepass && state.opaque_colour_phase < 0) {
        static constexpr const char* kNames[][3] = {
            {"terrain solid", "terrain cutout", "terrain translucent"},
            {"ties solid", "ties cutout", "ties translucent"},
            {"shrubs solid", "shrubs cutout", "shrubs translucent"},
        };

        step.layer_pass.emplace(
            kNames[static_layer_row(layer)][pass], stats::kGpu, std::source_location::current()
        );
    }

    static constexpr const char* kMobyPassNames[] =
        {"mobys opaque", "mobys glow", "mobys translucent", "mobys effects", "mobys metal"};
    step.moby_pass_name = mobys ? kMobyPassNames[pass] : "";

    // The glow, effect and translucent steps are named for whether they write depth.
    if (mobys && pass == kMobyGlow) {
        step.moby_pass_name = step.moby_step.depth_write ? "mobys glow depth" : "mobys glow blend";
    } else if (step.effects) {
        step.moby_pass_name =
            step.moby_step.depth_write ? "mobys effects depth" : "mobys effects blend";
    } else if (mobys && pass == kMobyTranslucent) {
        step.moby_pass_name =
            step.moby_step.depth_write ? "mobys translucent depth" : "mobys translucent blend";
    }

    // Moby steps are timed on their own in the late round, and the glow and effect steps always.
    if (mobys && !state.depth_prepass
        && (state.opaque_colour_phase < 0 || pass == kMobyGlow || step.effects)) {
        step.layer_pass.emplace(step.moby_pass_name, stats::kGpu, std::source_location::current());
    }
}

// The program `step` draws with: the colour shader its pass and options choose, or the rigid
// depth program for the static groups' prepass.
const renderer::Shader* LevelScene::select_step_shader(
    const VisibleLayer& drawn, VisibleStep& step
) const {
    const renderer::RenderState& state = drawn.draw.state;
    const renderer::Shader* selected = choose_colour_shader(drawn, step);

    step.depth_reference = selected;
    step.rigid = state.target.normal_texture ? &m_rigid_surface_depth[step.solid]
                                             : &m_rigid_depth[step.solid];
    step.rigid_prepass = state.depth_prepass && enhanced_rendering_available() && !drawn.mobys
                         && step.rigid->id()
                         && renderer::render_opt::enabled(renderer::render_opt::Opt::PrepassRigid);

    // Static groups draw their prepass with the rigid program, unless they float on water.
    if (step.rigid_prepass && !drawn.groups.empty() && !drawn.groups.front().floats_on_water) {
        selected = step.rigid;
    }

    return selected;
}

// The colour shader `step` draws with, from the frame's options; the baked probe fallback
// replaces the general and solid shaders with its own.
const renderer::Shader* LevelScene::choose_colour_shader(
    const VisibleLayer& drawn, VisibleStep& step
) const {
    const renderer::FrameInput& input = drawn.draw.input;
    const renderer::RenderState& state = drawn.draw.state;
    const bool mobys = drawn.mobys;
    const int pass = step.pass;
    ColourShaderFlags flags;

    // Chrome overlays reuse the same cached GI so they preserve gameplay edge reflections.
    flags.early = !state.depth_prepass
                  && (mobys ? pass == kMobySolid || pass == kMobyMetal : pass <= 1) && m_lighting
                  && m_lighting->early_matches(input, state);
    flags.batch_shader =
        drawn.draw.colour_batch && state.opaque_colour_phase >= 0 && !step.opaque_fragment;
    static const bool& specialisation_off = stats::probe(
        "OPENRAC_OPAQUE_SPECIALISE_OFF", "Reference: unspecialised mesh colour shaders"
    );
    flags.specialisation_off = specialisation_off;
    static const bool& fast_off = stats::probe(
        "OPENRAC_PROBE_FAST_OFF", "Reference: full probe light on blended static passes"
    );
    // The cheaper probe light is selected within the static blended variants.
    flags.fast_blended =
        !fast_off && !m_sweep_translucent_full
        && renderer::render_opt::enabled(renderer::render_opt::Opt::ProbeFastBlended);
    flags.static_translucent = !state.depth_prepass && !mobys && pass == 2
                               && m_static_translucent.id() && !specialisation_off;
    flags.early_blended =
        flags.static_translucent && !m_sweep_translucent_full && m_static_translucent_early.id()
        && renderer::render_opt::enabled(renderer::render_opt::Opt::BlendedEarlyLight) && m_lighting
        && m_lighting->early_matches(input, state);
    step.force_probe_fallback = step.sweep_translucent && m_sweep_translucent_unlit;
    flags.baked_probe_fallback =
        !state.depth_prepass && m_probe_fallback.id() && m_lighting
        && (step.force_probe_fallback
            || m_lighting->probe_mode_for_layer(drawn.draw.layer, m_hero_enabled || m_sun_enabled)
                   == 0);
    const renderer::Shader* selected = pick_colour_shader(drawn, step, flags);

    // The baked probe fallback replaces the general and solid shaders with its own.
    if (flags.baked_probe_fallback) {
        // Each shader with a fallback is swapped for it.
        if (selected == &m_mesh) {
            selected = &m_probe_fallback;
        } else if (selected == &m_solid) {
            selected = &m_probe_fallback_solid;
        }
    }

    static const bool& game_light_off = stats::probe(
        "OPENRAC_GAME_LIGHT_SHADERS_OFF",
        "Reference: the full mesh shaders where only the game's own light is drawn"
    );

    // Only the game's own light in this frame: the forms without the code it never runs.
    if (flags.baked_probe_fallback && !step.force_probe_fallback && !game_light_off
        && m_lighting->game_light_only()) {
        selected = game_light_shader(selected);
    }

    return selected;
}

// The colour shader `flags` pick for `step`, before the baked probe fallback.
const renderer::Shader* LevelScene::pick_colour_shader(
    const VisibleLayer& drawn, const VisibleStep& step, const ColourShaderFlags& flags
) const {
    const renderer::RenderState& state = drawn.draw.state;
    const bool mobys = drawn.mobys;
    const bool solid = step.solid;
    const int pass = step.pass;
    const auto& specialised = flags.early ? m_early_colour_specialised : m_colour_specialised;
    const unsigned variant = colour_variant(solid, mobys);

    // Both depth variants retain identical positions and alpha coverage.
    if (state.depth_prepass) {
        return depth_shader(state, solid);
    }

    // The coverage view: the same alpha handling, with the coverage colours.
    if (m_lighting && m_lighting->coverage_view() && m_coverage.id()) {
        // The baked probe fallback keeps the general shaders, which it then replaces.
        if (flags.baked_probe_fallback) {
            return solid ? &m_solid : &m_mesh;
        }

        return solid ? &m_coverage_solid : &m_coverage;
    }

    // The mobys' blended passes read the cheaper probe light too (Enhanced, lossy).
    if (mobys && flags.fast_blended && m_mesh_fast.id()
        && (pass == kMobyGlow || pass == kMobyTranslucent || pass == kMobyEffects)) {
        return &m_mesh_fast;
    }

    // Low effects detail: the fringes read the early lighting of the surfaces they lie on.
    if (flags.static_translucent && flags.early_blended) {
        return &m_static_translucent_early;
    }

    // Static blended packets omit moby-only vertex work.
    if (flags.static_translucent) {
        return flags.fast_blended ? &m_static_translucent : &m_static_translucent_full;
    }

    // Opaque variants specialise alpha handling for each geometry kind.
    if (!flags.specialisation_off && specialised[variant].id()
        && (flags.batch_shader || (mobys ? pass == 0 : pass <= 1))) {
        return &specialised[variant];
    }

    // The reference batch draws solid static geometry with the solid shader, which has no
    // discard. A shader that can discard is depth tested after it runs, and on MoltenVK its solid
    // draws over the reused EQUAL depth came out unlike the solid shader's.
    if (flags.batch_shader && solid) {
        return flags.early ? &m_early_solid : &m_solid;
    }

    // The reference batch keeps dynamic alpha handling.
    if (flags.batch_shader) {
        return flags.early ? &m_early_colour_opaque : &m_colour_opaque;
    }

    // Opaque colour consumes the cached compute lighting; blended surfaces and unsupported early
    // passes retain fragment lighting.
    return colour_or_early_shader(flags.early, solid);
}

// The depth prepass's shader: with smooth normals when early lighting and AO request them.
const renderer::Shader* LevelScene::depth_shader(
    const renderer::RenderState& state, bool solid
) const {
    // Early lighting and AO request smooth normals alongside depth.
    if (state.target.normal_texture != 0) {
        return solid ? &m_surface_depth_solid : &m_surface_depth;
    }

    return solid ? &m_depth_solid : &m_depth;
}

// The opaque colour shader reading the early lighting, else the one lighting each fragment.
const renderer::Shader* LevelScene::colour_or_early_shader(bool early, bool solid) const {
    // Opaque colour consumes the cached compute lighting.
    if (early) {
        return solid ? &m_early_solid : &m_early_mesh;
    }

    return solid ? &m_solid : &m_mesh;
}

// Binds `wanted` when the program differs, or was set up for another pass, and forgets the
// material state; then turns the probe and both shadows off when the step forces the fallback.
void LevelScene::bind_step_program(
    VisibleLayer& drawn, VisibleStep& step, const renderer::Shader& wanted
) {
    const bool prepared = drawn.prepared != nullptr;

    step.depth_matched = drawn.mobys ? step.pass == 0 : step.pass <= 1;

    // A different shader, or the same one set up for another pass, binds again and forgets the
    // material state.
    if (drawn.program != &wanted || drawn.program_depth_matched != step.depth_matched
        || drawn.program_prepared != prepared) {
        use_visible_shader(drawn, wanted, step.depth_matched, prepared);

        // Count the binds when profiling.
        if (drawn.profile) {
            ++drawn.breakdown.shader_binds;
        }

        drawn.program = &wanted;
        drawn.program_depth_matched = step.depth_matched;
        drawn.program_prepared = prepared;
        drawn.forget_material();
    }

    // Forcing the probe fallback turns the probe and both shadows off.
    if (step.force_probe_fallback) {
        glUniform1i(drawn.program->uniform("probe_mode"), 0);
        glUniform1i(drawn.program->uniform("sun_shadow_enabled"), 0);
        glUniform1i(drawn.program->uniform("hero_shadow_enabled"), 0);
    }
}

// The step's depth test, blending and pass uniforms on the bound program.
void LevelScene::set_step_state(const VisibleLayer& drawn, VisibleStep& step) const {
    const renderer::Shader& program = *drawn.program;
    const bool mobys = drawn.mobys;
    const int pass = step.pass;

    step.cutout = program.uniform("cutout");
    step.colour = program.uniform("material_colour");
    // The cutout materials' opaque texels (static layers).
    step.cutouts = !mobys && pass == 1;
    // The blended mobys' pass: their whole models, all texels, at their alpha (blend 1, and 3
    // fading at the draw distance: ALPHA 0x44, (Cs - Cd) As + Cd) or added (blend 2: 0x48,
    // Cs As + Cd), depth tested, as ReRAC draws MobyProc's translucent, fading and additive
    // groups: the texels at or above the moby's alpha reference write depth, the rest not.
    // The metal packets: blended over the moby with ALPHA 0x44, depth tested and not written,
    // pulled a little toward the camera (MobyProc adds 1000 to their GS Z; mesh.vert).
    step.metal = mobys && pass == 4;
    step.translucent = pass == 2;
    // Over the reused prepass depth, GEQUAL passes exactly the fragments EQUAL does: every
    // surface drawn here is in the prepass, so none is nearer than the depth it left. Adreno
    // turns its low-resolution Z (LRZ) off for EQUAL, and keeps it for GEQUAL without writes.
    step.reused_func = renderer::render_opt::enabled(renderer::render_opt::Opt::OpaqueDepthGequal)
                           ? GL_GEQUAL
                           : GL_EQUAL;
    glDepthFunc(step.reused ? step.reused_func : GL_GEQUAL);
    glDepthMask(step.reused ? GL_FALSE : GL_TRUE);
    glUniform1i(program.uniform("metal_pass"), step.metal ? 1 : 0);
    glUniform1i(program.uniform("glow_pass"), mobys && pass == 1 ? 1 : 0);
    glUniform1i(program.uniform("translucent_pass"), step.translucent ? 1 : 0);
    glUniform1i(program.uniform("effect_pass"), step.effects ? 1 : 0);

    // Every moby step after the opaque one blends, as do the static layers' blended passes.
    if (mobys ? pass >= 1 : pass >= 2) {
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
        glDepthMask(mobys && step.moby_step.depth_write ? GL_TRUE : GL_FALSE);
    }

    step.premultiplied = false;
    glUniform2f(
        program.uniform("gameplay_rim_lift"), m_gameplay_rim_lift[0], m_gameplay_rim_lift[1]
    );
    glUniform1i(program.uniform("glow_split"), step.moby_step.glow_split);
    glUniform1i(program.uniform("opacity_split"), step.moby_step.opacity_split);

    // An opaque fragment step writes colour without blending.
    if (step.opaque_fragment) {
        // Preserve destination alpha like the original moby blend, while replacing RGB.
        glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);
    }

    glUniform2f(program.uniform("gameplay_rim_parameters"), m_gameplay_rim[0], m_gameplay_rim[1]);
}

// Records a prepared step through the colour graph with its declared inputs.
void LevelScene::record_visible_step(VisibleLayer& drawn, VisibleStep& step) {
    const renderer::RasterInputs& inputs = step_colour_inputs(*drawn.prepared, step);

    const auto draw_groups = [&] {
        draw_step_groups(drawn, step);
    };
    const auto timed_record = [&] {
        const stats::Scope timing("mobys colour recording");
        draw_groups();
    };
    std::function<void()> record = std::cref(draw_groups);
    std::optional<stats::Scope> timing;

    // When profiling, the recording is timed as a stats scope of its own.
    if (drawn.profile) {
        record = std::cref(timed_record);
        timing.emplace("mobys colour graph and recording");
    }

    const auto recorded = renderer::colour_pass(
        colour_pass_name(drawn.draw.layer, step.moby_pass_name),
        drawn.draw.state.target,
        record,
        // Authored moby surface layers can write their own displaced depth.
        renderer::colour_with_depth(
            true,
            drawn.mobys ? step.pass == kMobySolid || step.moby_step.depth_write
                        : !step.reused && !step.translucent
        ),
        {.geometry = inputs.geometry,
         .raster_textures = inputs.textures,
         .bound_shader_reads = true}
    );

    // A failed recording stops the frame with its message.
    if (!recorded) {
        throw std::runtime_error(recorded.error().message);
    }
}

// The inputs a prepared step declares: the overlay's for the metal step, the effects' for the
// effect step, else the main passes'.
const renderer::RasterInputs& LevelScene::step_colour_inputs(
    const PreparedLayerColour& prepared, const VisibleStep& step
) {
    // The metal step reads the overlay's inputs.
    if (step.metal) {
        return prepared.overlay_inputs;
    }

    return step.effects ? prepared.effect_inputs : prepared.inputs;
}

// Draws each group `step` takes, timed into the breakdown when profiling.
void LevelScene::draw_step_groups(VisibleLayer& drawn, VisibleStep& step) {
    const CpuInterval recording(drawn.profile ? &drawn.breakdown.recording : nullptr);
#if defined(OPENRAC_VULKAN)
    std::optional<vkgl::ScopedDrawSubmissionProfile> native_profile;

    // On Vulkan the backend's own breakdown of the submissions is kept too, per opaque or blended
    // step.
    if (drawn.profile && gl::is_vulkan()) {
        native_profile.emplace(
            step.pass == kMobySolid ? drawn.breakdown.opaque : drawn.breakdown.blended
        );
    }
#endif
    // Count the groups the step looks at when profiling.
    if (drawn.profile) {
        drawn.breakdown.groups_seen += drawn.groups.size();
    }

    // Draw each group the step takes.
    for (std::size_t gi = 0; gi < drawn.groups.size(); ++gi) {
        draw_visible_group(drawn, step, gi);
    }
}

// Draws group `gi` when `step` takes it: its program and bindings, then its primitives in runs.
void LevelScene::draw_visible_group(VisibleLayer& drawn, VisibleStep& step, std::size_t gi) {
    VisibleGroup group{.g = drawn.groups[gi], .gi = gi};

    // A group the step leaves out draws nothing.
    if (!admits_visible_group(drawn, step, group)) {
        return;
    }

    group.group_rigid = step.rigid_prepass && !group.g.floats_on_water;

    // Count the groups let through when profiling.
    if (drawn.profile) {
        ++drawn.breakdown.groups_admitted;
    }

    CpuInterval group_bindings(drawn.profile ? &drawn.breakdown.groups : nullptr);

    use_group_program(drawn, step, group);
    set_group_uniforms(drawn, step, group);
    group.batch = group_batch(drawn, group);
    group_bindings.stop();
    draw_group_runs(drawn, step, group);

    // Put the scroll back to 0 so the next groups draw unmoved.
    if (group.uv_scrolled) {
        glUniform2f(drawn.program->uniform("class_uv_scroll"), 0.0f, 0.0f);
    }
}

// Whether `step` draws the group; sets which list it draws and its instance count.
bool LevelScene::admits_visible_group(
    VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group
) const {
    const Group& g = group.g;
    const std::size_t gi = group.gi;

    // Hidden groups are skipped, and effect groups (blend not 0) draw only in the effect steps.
    if (!drawn.visible[gi] || (!step.metal && (g.blend != 0) != step.effects)) {
        return false;
    }

    // A prepared step skips the groups the preparation found nothing for.
    if (drawn.prepared && !(m_prepared_draw_groups[gi].passes & step.pass_bit)) {
        return false;
    }

    // The opaque glow step skips a group when no instance has an ambient alpha above one half.
    if (!drawn.prepared && step.opaque_fragment && step.pass == kMobyGlow
        && !g.cpu_instances.empty()
        && std::ranges::none_of(g.cpu_instances, [](const InstanceData& instance) {
               return instance.moby_ambient[3] > .5f;
           })) {
        return false;
    }

    // An added moby writes no depth: all of it is drawn in the second half.
    if (step.effects && !runs_moby_effect_step(step.moby_step, g.blend)) {
        return false;
    }

    // Inspection includes blended and chrome geometry in the selected frustum filter.
    group.culled = drawn.draw.view.plane_count
                   && (drawn.draw.inspection || (drawn.mobys ? !step.metal : step.pass <= 1));
    group.instances = group.culled ? g.camera_count : g.pvs_count;

    // A group whose culled list is empty draws nothing.
    if (!group.instances) {
        return false;
    }

    // The rigid prepass skips a model with no material in this pass.
    return !step.rigid_prepass || rigid_group_covered(drawn, step, g);
}

// Whether the rigid prepass draws `g`: its model has solid (1) or cutout (2) materials, as the
// step needs; counts the groups it skips.
bool LevelScene::rigid_group_covered(
    VisibleLayer& drawn, const VisibleStep& step, const Group& g
) const {
    const auto model = g.model < m_opaque.size() ? m_opaque[g.model] : g.model;

    // The model's prepass coverage tells whether it has solid (1) or cutout (2) materials.
    if (model < m_prepass_coverage.size()
        && !(m_prepass_coverage[model] & (step.solid ? 1u : 2u))) {
        ++drawn.empty_prepass_groups;
        return false;
    }

    return true;
}

// In the rigid prepass, switches to the group's depth program; then binds the group's deformation
// and, for a moby, its model's lighting data.
void LevelScene::use_group_program(
    VisibleLayer& drawn, VisibleStep& step, const VisibleGroup& group
) {
    const Group& g = group.g;

    // In the rigid prepass, floating groups draw with the step's own depth program.
    if (step.rigid_prepass) {
        const auto* depth_program = group.group_rigid ? step.rigid : step.depth_reference;

        // A program change forgets the material state.
        if (drawn.program != depth_program) {
            use_visible_shader(drawn, *depth_program, step.depth_matched, false);
            drawn.program = depth_program;
            drawn.forget_material();
            step.cutout = drawn.program->uniform("cutout");
            step.colour = drawn.program->uniform("material_colour");
        }
    }

    // The lighting sets the group's deformation, and the moby model's data for mobys.
    if (m_lighting) {
        m_lighting->bind_deformation(*drawn.program, g.floats_on_water);

        // A moby binds its model's own lighting data.
        if (drawn.mobys) {
            m_lighting->bind_moby_model(*drawn.program, g.model);
        }
    }
}

// The group's colour writes, blend and uniforms, and its vertex array.
void LevelScene::set_group_uniforms(
    const VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group
) const {
    const Group& g = group.g;
    const renderer::Shader& program = *drawn.program;

    // Colour writes are set per group while depth-only copies are in the layer.
    if (drawn.depth_copies) {
        // A depth-only copy (blend 6) writes no colour.
        const GLboolean writes = g.blend == 6 ? GL_FALSE : GL_TRUE;

        glColorMask(writes, writes, writes, writes);
    }

    // Effect groups blend by their mode: added (blend 2) or over by alpha.
    if (step.effects && !step.opaque_fragment) {
        // Additive: the shader writes Cs * As (mesh.frag, effect_additive).
        glBlendFuncSeparate(
            g.blend == 2 ? GL_ONE : GL_SRC_ALPHA,
            g.blend == 2 ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA,
            GL_ZERO,
            GL_ONE
        );
    }

    glUniform1i(program.uniform("effect_additive"), step.effects && g.blend == 2 ? 1 : 0);
    const int reference = effect_reference(g.blend);

    glUniform1f(program.uniform("effect_reference"), static_cast<float>(reference) / 128.0f);
    glUniform1i(program.uniform("probe_effect"), g.blend == 2 ? 1 : 0);
    glUniform1i(program.uniform("hero_shadow_receiver"), g.hero_shadow_caster ? 1 : 0);
    glUniform1i(program.uniform("moby_no_script_emission"), g.no_script_emission ? 1 : 0);

    // A tie or shrub class merges its point lights at its centre (mesh.vert, point_lit 3); the
    // centre of its bounds stands in for the game's bounding sphere.
    if (!drawn.draw.state.depth_prepass && world_point_lit(drawn.draw.layer) == 3
        && g.model < m_models.size()) {
        // Only trust the box for rigid geometry whose class centres it contains.
        const bool unbounded = !g.bounded || g.floats_on_water
                               || std::any_of(
                                   g.cpu_instances.begin(),
                                   g.cpu_instances.end(),
                                   [](const auto& instance) { return instance.palette >= 0.f; }
                               );
        const auto& model = m_models[g.model];
        const std::array<float, 3> centre{
            (model.min[0] + model.max[0]) * .5f,
            (model.min[1] + model.max[1]) * .5f,
            (model.min[2] + model.max[2]) * .5f
        };
        const bool reaches = unbounded
                             || (scenery_point_lights_reach_box(m_point_lights, g.low, g.high)
                                 && std::any_of(
                                     g.cpu_instances.begin(),
                                     g.cpu_instances.end(),
                                     [&](const InstanceData& instance) {
                                         return scenery_point_lights_reach_centre(
                                             m_point_lights, centre, instance.matrix
                                         );
                                     }
                                 ));
        glUniform1i(program.uniform("point_lit"), reaches ? 3 : 0);
        if (reaches) {
            glUniform3f(program.uniform("point_lit_centre"), centre[0], centre[1], centre[2]);
        }
    }

    // A moby model's class texture scroll (mesh.vert). Programs hold 0 otherwise, so only a
    // scrolled group sets it (and draw_visible_group puts it back).
    if (drawn.mobys && g.model < m_uv_scroll.size()
        && m_uv_scroll[g.model] != std::array<float, 2>{}) {
        glUniform2f(
            program.uniform("class_uv_scroll"), m_uv_scroll[g.model][0], m_uv_scroll[g.model][1]
        );
        group.uv_scrolled = true;
    }
    glUniform1i(
        program.uniform("gameplay_rim_enabled"),
        drawn.mobys && g.gameplay_essential && m_gameplay_rim[0] > 0 ? 1 : 0
    );
    glBindVertexArray(group_vao(group));
}

// The vertex array of the list the group draws: all its instances, the camera-culled ones or the
// PVS ones.
unsigned LevelScene::group_vao(const VisibleGroup& group) {
    const Group& g = group.g;

    // A group drawing all its instances uses its own vertex array.
    if (group.instances == g.count) {
        return g.vao;
    }

    return group.culled ? g.camera_vao : g.pvs_vao;
}

// The group's GPU-culled batch: the camera list, or when drawn without it the broad list, culled
// on the GPU once without the camera planes and kept.
renderer::GpuInstanceBatch LevelScene::group_batch(const VisibleLayer& drawn, VisibleGroup& group) {
    Group& g = group.g;
    auto batch = g.gpu_camera;

    // GPU-culled groups drawn without the camera list read the broad list instead.
    if (batch && !group.culled) {
        // The broad list is culled on the GPU once, without the camera planes, and kept.
        if (!g.gpu_pvs) {
            auto broad = drawn.draw.view;

            broad.plane_count = 0;
            g.gpu_pvs = gpu_batch(g, broad);
        }

        batch = g.gpu_pvs;
    }

    return batch;
}

// Draws the group's primitives that `step` takes: primitives that follow one another in the index
// buffer with one material are one draw, the same triangles in the same order in one call.
void LevelScene::draw_group_runs(VisibleLayer& drawn, VisibleStep& step, VisibleGroup& group) {
    const Group& g = group.g;
    const renderer::GpuCullView& gpu_view = drawn.draw.view;

    group.repair = drawn.draw.input.transparent_back_faces_first
                           && g.model < m_repaired_winding.size()
                           && m_repaired_winding[g.model].buffer
                       ? &m_repaired_winding[g.model]
                       : nullptr;
    group.filter_repaired_terrain =
        group.repair && step.translucent && gpu_view.use_pvs && drawn.draw.layer == Layer::Terrain;
    const auto* primitives = group_primitives(drawn, step, group);

    // Count the primitives the group looks at when profiling.
    if (drawn.profile) {
        drawn.breakdown.primitives_seen += primitives->size();
    }

    // Join the primitives the step draws into runs of one material and adjacent indices.
    for (const Primitive& p : *primitives) {
        add_run_primitive(drawn, step, group, p);
    }

    flush_run(drawn, step, group);

    // The level's index buffer is bound again after a compact stream.
    if (group.compact_indices) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_indices);
    }
}

// The primitives the group draws: its model's, in material order for a static layer's opaque
// passes (m_opaque), or PVS-culled terrain's compact stream, whose index buffer it binds.
const std::vector<Primitive>* LevelScene::group_primitives(
    VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group
) {
    const Group& g = group.g;
    const renderer::GpuCullView& gpu_view = drawn.draw.view;

    // The opaque pass of a static layer in material order (m_opaque).
    const std::uint32_t model =
        step.pass <= 1 && !drawn.mobys && g.model < m_opaque.size() ? m_opaque[g.model] : g.model;
    const auto* primitives = &m_models[model].primitives;

    // PVS-culled terrain draws from its compact stream, unless repaired faces are filtered in
    // place.
    if ((gpu_view.use_pvs || m_terrain_lod_active) && drawn.draw.layer == Layer::Terrain
        && !(group.repair && step.translucent)) {
        const auto& cached = drawn.prepared
                                 ? m_pvs_models[model]
                                 : prepare_terrain_indices(model, gpu_view.pvs, gpu_view.use_pvs);

        // An unprepared step counts the primitives it rejects here.
        if (!drawn.prepared) {
            drawn.pvs_primitives_rejected += cached.rejected;
        }

        // The compact stream serves only when the PVS hid some primitives.
        if (cached.rejected || cached.index_bytes) {
            primitives = &cached.primitives;
            group.compact_indices = !primitives->empty();

            // A model with every primitive hidden binds no buffer and draws nothing.
            if (group.compact_indices) {
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, cached.indices);
            }
        }
    }

    return primitives;
}

// Adds `p` to the group's run when `step` draws it: it extends the run when it continues it in
// material and indices; else the run is drawn and a new one starts.
void LevelScene::add_run_primitive(
    VisibleLayer& drawn, VisibleStep& step, VisibleGroup& group, const Primitive& p
) {
    // A primitive the step does not draw is left out.
    if (!step_draws_primitive(drawn, step, group, p)) {
        return;
    }

    // Only its glowing triangles there, from the level's own index buffer (a PVS-compacted one
    // holds the whole primitives alone).
    std::uint32_t first = p.first_index;
    std::uint32_t count = p.index_count;

    // With the glow copy made at upload, only the glowing triangles are drawn.
    if (drawn.mobys && step.pass == kMobyGlow && p.glow_count != 0 && !group.compact_indices
        && (step.opaque_fragment
            || renderer::render_opt::enabled(renderer::render_opt::Opt::MobyGlowSkip))) {
        first = p.glow_first;
        count = p.glow_count;
    }

    const auto source_first = first;
    if (drawn.mobys && drawn.enhanced_materials && step.pass == kMobySolid && !group.compact_indices
        && !group.repair && p.opaque_first != 0 && !step.effects && !step.translucent
        && !step.metal) {
        first = p.opaque_first;
    }

    int short_base = -1;
    if (drawn.enhanced_materials && p.short_base >= 0 && !group.compact_indices && !group.repair
        && !step.effects && !step.metal && !step.translucent
        && (drawn.mobys ? step.pass == kMobySolid : step.pass <= 1)) {
        first = p.short_first;
        short_base = p.short_base;
    }

    // A primitive that continues the run, in material and indices, extends it.
    if (group.run_count != 0 && short_base == group.run_short_base
        && source_first == group.run_source_first + group.run_count
        && (p.material == group.run_material || (drawn.draw.state.depth_prepass && step.solid))
        && first == group.run_first + group.run_count) {
        group.run_count += count;
        return;
    }

    flush_run(drawn, step, group);
    group.run_first = first;
    group.run_source_first = source_first;
    group.run_short_base = short_base;
    group.run_count = count;
    group.run_material = p.material;
}

// Whether `step` draws `p` of the group: in the PVS, in a pass its glass, metal and cutout flags
// allow, shown by the colour pass, and with glow faces in the glow pass.
bool LevelScene::step_draws_primitive(
    VisibleLayer& drawn, const VisibleStep& step, const VisibleGroup& group, const Primitive& p
) const {
    // Repaired terrain is filtered by the PVS here, primitive by primitive.
    if (group.filter_repaired_terrain && !terrain_primitive_visible(p, drawn.draw.view.pvs)) {
        drawn.pvs_primitives_rejected += !drawn.prepared;
        return false;
    }

    const auto& material = m_materials[static_cast<std::size_t>(p.material)];

    const bool glass = drawn.enhanced_materials
                       && m_lighting->material_glass(material_model(group.g.model), p.material);
    const bool other_pass = glass ? glass_outside_step(drawn, step) : material.metal != step.metal;

    // Glass draws only in the moby metal step or the static blended pass, never in the prepass;
    // other materials draw where their metal flag says.
    if (other_pass) {
        return false;
    }

    // Materials the colour pass hides are skipped.
    if (!colour_material_visible(p, material, group.g.model, drawn.enhanced_materials)) {
        return false;
    }

    // The effect depth and blend steps partition the same alpha range. Skip ranges which
    // cannot meet the active test instead of drawing and discarding every fragment.
    if (drawn.mobys && step.effects && group.g.blend != 2
        && group.g.model < m_moby_vertex_alpha.size()) {
        const auto& resolved =
            drawn.enhanced_materials
                ? m_lighting->resolve_material(material_model(group.g.model), p.material, material)
                : material;
        const float alpha = resolved.colour[3];
        const auto vertices = m_moby_vertex_alpha[group.g.model];
        const auto tint = group.g.tint_alpha;
        if (std::isfinite(alpha) && alpha >= 0 && std::isfinite(vertices[1])
            && std::isfinite(tint[1])) {
            const bool opaque = resolved.image < 0
                                || (std::size_t(resolved.image) < m_motion_opaque_images.size()
                                    && m_motion_opaque_images[resolved.image]);
            const float maximum = vertices[1] * tint[1] * alpha;
            const float minimum = opaque ? vertices[0] * tint[0] * alpha : 0.f;
            const float reference = float(effect_reference(group.g.blend)) / 128.f;
            const bool exact_opaque =
                opaque && vertices[0] == 1.f && tint[0] == 1.f && alpha == 1.f;
            if (!effect_alpha_split_possible(
                    step.moby_step, minimum, maximum, reference, exact_opaque
                )) {
                return false;
            }
        }
    }

    // The glow pass draws a glow packet's faces only: the rest would be discarded.
    if (drawn.mobys && step.pass == kMobyGlow && !p.glow_vertices
        && (step.opaque_fragment
            || renderer::render_opt::enabled(renderer::render_opt::Opt::MobyGlowSkip))) {
        return false;
    }

    const bool is_cutout = m_materials[static_cast<std::size_t>(p.material)].cutout;

    // The cutout and blended passes draw only cutout materials, besides glass.
    if (!glass && (step.translucent || step.cutouts) && !is_cutout) {
        return false;
    }

    // An added material draws in the cutout pass alone, after every solid face it adds to.
    if (material.added > 0.0f && !step.cutouts) {
        return false;
    }

    // The solid pass draws no cutout material.
    return !(step.solid && is_cutout);
}

// Whether glass stays out of `step`: it draws only in the moby metal step or the static blended
// pass, never in the prepass.
bool LevelScene::glass_outside_step(const VisibleLayer& drawn, const VisibleStep& step) {
    // The prepass draws no glass.
    if (drawn.draw.state.depth_prepass) {
        return true;
    }

    return drawn.mobys ? step.pass != kMobyMetal : step.pass != 2;
}

// Draws the group's run, if any, with its material bound, then empties it.
void LevelScene::flush_run(VisibleLayer& drawn, VisibleStep& step, VisibleGroup& group) {
    // An empty run has nothing to draw.
    if (group.run_count == 0) {
        return;
    }

    CpuInterval material_bindings(drawn.profile ? &drawn.breakdown.materials : nullptr);
    const auto& original = m_materials[static_cast<std::size_t>(group.run_material)];
    const bool enhanced_material = m_lighting && !drawn.draw.state.depth_prepass;

    const PreparedMaterialDraw* scenery_material =
        drawn.prepared ? prepared_run_material(drawn, group) : nullptr;
    const RunMaterial run{
        .original = original,
        .prepared = scenery_material,
        .enhanced = enhanced_material,
        .variant = run_variant(group, scenery_material, enhanced_material),
    };

    // Legacy reflection families can differ by model even without an authored catalog.
    if (enhanced_material && step.metal) {
        m_lighting->bind_material(
            *drawn.program, material_model(group.g.model), group.run_material, original
        );
    }

    // Different object types may share an original material while selecting different authored properties.
    if (!(drawn.draw.state.depth_prepass && step.solid)
        && (group.run_material != drawn.set_material || run.variant != drawn.set_variant)) {
        bind_run_material(drawn, step, group, run);
    }

    const bool glass = run_glass(step, group, run);

    // With authored materials, glass blends premultiplied and other metal by alpha.
    if (step.metal && enhanced_material) {
        // The blend changes only when the glass flag does.
        if (glass != step.premultiplied) {
            glBlendFuncSeparate(
                glass ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE
            );
            step.premultiplied = glass;
        }
    }

    material_bindings.stop();
    // An added material (Hrugis Cloud's blue lamps): Cs x FIX + Cd, as the GS's ALPHA 0x68, over
    // the faces below at their depth, which it does not write.
    const bool added = original.added > 0.0f && !drawn.draw.state.depth_prepass;

    // The run adds its colour to the picture.
    if (added) {
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendColor(original.added, original.added, original.added, 0.0f);
        glBlendFuncSeparate(GL_CONSTANT_COLOR, GL_ONE, GL_ZERO, GL_ONE);
        glDepthMask(GL_FALSE);
    }

    draw_run(drawn, step, group, glass);

    // The cutout pass goes on unblended, writing depth unless it reuses the prepass's.
    if (added) {
        glDisable(GL_BLEND);
        glDepthMask(step.reused ? GL_FALSE : GL_TRUE);
    }

    group.run_count = 0;
}

// The prepared bindings of the group's run material, by slot; throws when the preparation has
// none.
const LevelScene::PreparedMaterialDraw* LevelScene::prepared_run_material(
    const VisibleLayer& drawn, const VisibleGroup& group
) const {
    const auto first = m_prepared_draw_groups[group.gi].first_material;

    const auto materials =
        std::span(m_prepared_materials)
            .subspan(first, m_prepared_draw_groups[group.gi + 1].first_material - first);
    const auto at =
        std::ranges::lower_bound(materials, group.run_material, {}, &PreparedMaterialDraw::slot);

    // Every material a prepared group draws must have been prepared.
    if (at == materials.end() || at->slot != group.run_material) {
        throw std::runtime_error(
            std::format(
                "{} draw is missing prepared material bindings", layer_name(drawn.draw.layer)
            )
        );
    }

    return &*at;
}

// The run's material variant: the prepared one, else the lighting's when enhanced, else none.
std::uint64_t LevelScene::run_variant(
    const VisibleGroup& group, const PreparedMaterialDraw* prepared, bool enhanced
) const {
    // A prepared material holds its variant.
    if (prepared) {
        return prepared->variant;
    }

    return enhanced
               ? m_lighting->material_variant(material_model(group.g.model), group.run_material)
               : 0;
}

// The run's material: the prepared one, else the lighting's resolved one when enhanced, else the
// level's.
const Material& LevelScene::resolve_run_material(
    const VisibleGroup& group, const RunMaterial& run
) const {
    // A prepared material holds its own.
    if (run.prepared) {
        return *run.prepared->material;
    }

    return run.enhanced ? m_lighting->resolve_material(
                              material_model(group.g.model), group.run_material, run.original
                          )
                        : run.original;
}

// Whether the run is glass, in the metal step only: by its prepared bindings, else by the
// lighting's materials when enhanced.
bool LevelScene::run_glass(
    const VisibleStep& step, const VisibleGroup& group, const RunMaterial& run
) const {
    // Only the metal step draws glass.
    if (!step.metal) {
        return false;
    }

    // A prepared material holds its glass flag.
    if (run.prepared) {
        return run.prepared->glass;
    }

    return run.enhanced
           && m_lighting->material_glass(material_model(group.g.model), group.run_material);
}

// Binds the run's material: its emission, texture, cutout flag and colour, each only when it
// changes.
void LevelScene::bind_run_material(
    VisibleLayer& drawn, const VisibleStep& step, const VisibleGroup& group, const RunMaterial& run
) {
    // Count the material changes when profiling.
    if (drawn.profile) {
        ++drawn.breakdown.material_changes;
    }

    const Material& m = resolve_run_material(group, run);

    // The emission and authored material uniforms exist only with enhanced rendering.
    if (enhanced_rendering_available()) {
        bind_run_emission(drawn, step, group, run, m);
    }

    const renderer::TextureHandle texture =
        m.image >= 0 ? m_textures[static_cast<std::size_t>(m.image)] : m_white;
    // Materials share textures: rebinding one the program already samples costs driver calls for
    // nothing. A texture's clamp is its material's.
    const int wrap = (m.clamp_s ? 1 : 0) | (m.clamp_t ? 2 : 0);

    // The colour image is bound again only when it or its clamp changes.
    if (texture != drawn.set_texture || wrap != drawn.set_wrap) {
        bind_run_texture(drawn, run, m, texture);
        drawn.set_texture = texture;
        drawn.set_wrap = wrap;
    }

    // The cutout flag is set only when it changes.
    if (static_cast<int>(m.cutout) != drawn.set_cutout) {
        glUniform1i(step.cutout, m.cutout ? 1 : 0);
        drawn.set_cutout = static_cast<int>(m.cutout);
    }

    // The material colour is set only when it changes.
    if (!drawn.colour_set || m.colour != drawn.set_colour) {
        glUniform4f(step.colour, m.colour[0], m.colour[1], m.colour[2], m.colour[3]);
        drawn.set_colour = m.colour;
        drawn.colour_set = true;
    }

    drawn.set_material = group.run_material;
    drawn.set_variant = run.variant;
}

namespace {

// The uniforms bind_run_emission sets for each run, in the order it reads their locations.
constexpr std::array<const char*, 5> kRunEmissionUniforms = {
    "material_emission",
    "emission_vertex_colour",
    "material_diffuse_scale",
    "material_emission_contrast",
    "emission_texture",
};

}  // namespace

// The run material's authored properties and emission uniforms, and its emission image on unit 12
// when it changes.
void LevelScene::bind_run_emission(
    VisibleLayer& drawn,
    const VisibleStep& step,
    const VisibleGroup& group,
    const RunMaterial& run,
    const Material& m
) {
    const renderer::Shader& program = *drawn.program;

    // Authored materials bind their own properties; metal ones were bound above.
    if (run.enhanced && !step.metal) {
        m_lighting->bind_material(program, material_model(group.g.model), group.run_material, m);
    }
    // The matte pipeline specialisation is only useful for depth-matched opaque material draws.
    if (!run.enhanced || step.metal || !step.depth_matched) {
        glUniform1i(program.uniform("ordinary_material"), 0);
    }

    const auto at = program.uniforms(kRunEmissionUniforms);

    glUniform3f(at[0], m.emission[0], m.emission[1], m.emission[2]);
    glUniform1i(at[1], m.emission_vertex_colour ? 1 : 0);
    glUniform1f(at[2], m.diffuse_scale);
    glUniform1f(at[3], m.emission_contrast);
    glUniform1i(at[4], 12);
    unsigned gl_emission = 0;

    // A prepared material holds its emission texture; else it is looked up now.
    if (run.prepared) {
        gl_emission = run.prepared->emission;
    } else {
        gl_emission = drawn.draw.state.textures.gl_texture(
            m.emission_image >= 0 ? m_textures[m.emission_image] : m_white
        );
    }

    // The emission image is bound on unit 12 only when it changes.
    if (gl_emission != drawn.set_emission_texture) {
        glActiveTexture(GL_TEXTURE0 + 12);
        glBindTexture(GL_TEXTURE_2D, gl_emission);
        glActiveTexture(GL_TEXTURE0);
        drawn.set_emission_texture = gl_emission;
    }
}

// Binds the run material's colour image `texture` and its colours on the program.
void LevelScene::bind_run_texture(
    VisibleLayer& drawn, const RunMaterial& run, const Material& m, renderer::TextureHandle texture
) {
    // Count the texture changes when profiling.
    if (drawn.profile) {
        ++drawn.breakdown.texture_changes;
    }

    // A prepared material binds the colours prepared for it; else they are looked up now.
    if (run.prepared) {
        drawn.draw.state.textures.bind_texture_colours(run.prepared->colours, *drawn.program);
    } else {
        drawn.draw.state.textures.bind_upscaled_texture_colours(
            texture, *drawn.program, drawn.draw.input.texture_filter, !m.clamp_s, !m.clamp_t
        );
    }
}

// Submits the run, its back faces first where transparent faces are sorted, then its surface
// layers; counts the draws.
void LevelScene::draw_run(
    VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group, bool glass
) {
    renderer::RenderState& state = drawn.draw.state;
    const Group& g = group.g;

    // Keep the depth-writing alpha passes intact. A depth-tested transparent shell can draw its
    // back faces before its front faces with the same blend state.
    const bool back_faces_first =
        drawn.draw.input.transparent_back_faces_first && !state.depth_prepass
        && ((step.translucent && !step.moby_step.depth_write) || glass
            || (step.effects && sorts_moby_effect_faces(step.moby_step, g.blend)));
    const bool repaired = back_faces_first && group.repair;

    const auto first_index =
        repaired ? group.run_first - group.repair->first_index : group.run_first;

    // Repaired faces are drawn from the repair's own index buffer.
    if (repaired) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, group.repair->buffer);
    }

    // Back faces draw first, with the front faces culled, then the run draws again as usual.
    if (back_faces_first) {
        glEnable(GL_CULL_FACE);
        glCullFace(GL_FRONT);
        submit_run(drawn, group, first_index, group.run_count);
        glCullFace(GL_BACK);
    }

    submit_run(drawn, group, first_index, group.run_count, group.run_short_base);

    // Face culling is off again for the next run.
    if (back_faces_first) {
        glDisable(GL_CULL_FACE);
    }

    // The group's own index buffer is bound again after a repaired run.
    if (repaired) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers_of(g.model).indices);
    }

    drawn.rigid_prepass_draws += group.group_rigid ? 1u : 0u;
    const unsigned draws = back_faces_first ? 2 : 1;

    state.stats.draw_calls += draws;
    state.stats.triangles += static_cast<std::uint64_t>(group.run_count / 3)
                             * static_cast<std::uint64_t>(group.instances) * draws;
    draw_run_layers(drawn, step, group);
}

// Draws a moby run's extra surface layers over the body, with their own depth test and writes;
// on Vulkan, counts the opaque runs that follow a run of the same material.
void LevelScene::draw_run_layers(
    VisibleLayer& drawn, const VisibleStep& step, VisibleGroup& group
) {
    renderer::RenderState& state = drawn.draw.state;

    // Extra surfaces own their displaced depth; they cannot reuse the body's equal test.
    const int layers =
        drawn.mobys && step.pass == 0 && !state.depth_prepass && m_lighting
            ? m_lighting->surface_layers(group.g.model, group.run_source_first, group.run_count)
            : 0;
#if defined(OPENRAC_VULKAN)
    // Count the opaque runs that follow a run of the same material, for the batching stats.
    if (drawn.profile && step.pass == kMobySolid && group.batch) {
        drawn.breakdown.opaque_same_group_neighbors +=
            layers == 0 && group.previous_bulk_material == group.run_material;
        group.previous_bulk_material = layers == 0 ? group.run_material : -1;
    }
#endif
    // A moby's extra surface layers draw over the body with their own depth test and writes.
    if (layers > 0) {
        glDepthFunc(GL_GEQUAL);
        glDepthMask(GL_TRUE);

        // Draw each surface layer in turn, after the body.
        for (int layer_index = 1; layer_index <= layers; ++layer_index) {
            m_lighting->bind_surface_layer(*drawn.program, layer_index);
            submit_run(drawn, group, group.run_source_first, group.run_count);
            ++state.stats.draw_calls;
            state.stats.triangles += static_cast<std::uint64_t>(group.run_count / 3)
                                     * static_cast<std::uint64_t>(group.instances);
        }

        m_lighting->bind_surface_layer(*drawn.program, 0);
        glDepthFunc(step.reused ? step.reused_func : GL_GEQUAL);
        glDepthMask(step.reused ? GL_FALSE : GL_TRUE);
    }
}

// Submits `count` indices from `first` for the group's instances, counted and timed when
// profiling.
void LevelScene::submit_run(
    VisibleLayer& drawn,
    const VisibleGroup& group,
    std::uint32_t first,
    std::uint32_t count,
    int short_base
) {
    // Count the draws, indirect or direct, when profiling.
    if (drawn.profile) {
        ++(group.batch ? drawn.breakdown.indirect_draws : drawn.breakdown.direct_draws);
    }

    const CpuInterval submission(drawn.profile ? &drawn.breakdown.submission : nullptr);

    submit_instances(group.batch, first, count, group.instances, short_base);
}

// Restores the GL state the layer changed, and publishes its profile and gauges.
void LevelScene::finish_visible_layer(VisibleLayer& drawn) const {
    // The moby colour breakdown goes to the stats when profiling.
    if (drawn.profile) {
        drawn.breakdown.publish(drawn.draw.state.opaque_colour_phase);
    }

    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);

    // The colour writes the copies turned off come back on.
    if (drawn.depth_copies) {
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }

    glDepthFunc(GL_GEQUAL);
    glBindVertexArray(0);

    // The layer's culling and prepass counts go to the stats overlay when it is on.
    if (stats::enabled()) {
        publish_visible_gauges(drawn);
    }

    // Turn off the side clip planes the cut mobys used.
    if (drawn.cut) {
        glDisable(GL_CLIP_DISTANCE0);
        glDisable(GL_CLIP_DISTANCE1);
    }

    // Restore GL's own clip-space depth range.
    if (drawn.precise) {
        glClipControl(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE);
    }

    // Unbind the joint palette, unless the batched colour round still reads it.
    if (drawn.palettes && !drawn.draw.colour_batch) {
        glActiveTexture(GL_TEXTURE0 + kPaletteUnit);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0);
    }
}

// The layer's culling and prepass counts, as stats gauges.
void LevelScene::publish_visible_gauges(const VisibleLayer& drawn) {
    const auto& names = layer_gauge_names(drawn.draw.layer);

    // The rigid prepass counts mean something only in the depth prepass.
    if (drawn.draw.state.depth_prepass) {
        stats::gauge(names.rigid_draws, double(drawn.rigid_prepass_draws));
        stats::gauge(names.empty_groups, double(drawn.empty_prepass_groups));
    }

    stats::gauge(names.pvs_instances, static_cast<double>(drawn.draw.pvs_rejected));
    stats::gauge(names.pvs_primitives, static_cast<double>(drawn.pvs_primitives_rejected));
    stats::gauge("pvs enabled", drawn.draw.pvs_enabled ? 1 : 0);
}

LayerRenderer::LayerRenderer(LevelScene& scene, Layer layer, SkyShells sky_shells)
    : BucketRenderer(layer_name(layer), bucket_of(layer)),
      m_scene(scene),
      m_layer(layer),
      m_sky_shells(sky_shells) {}

bool LayerRenderer::prepares_colour_chain() const {
    return m_layer != Layer::Sky && enhanced_rendering_available();
}

bool LayerRenderer::prepares_own_opaque_colour() const {
    return prepares_scenery_colour(m_layer) || prepares_moby_colour(m_layer);
}

Result<void> LayerRenderer::record_colour(
    const renderer::FrameInput& input, renderer::RenderState& state
) {
    // Layers that prepare their own opaque colour draw inside a surface setup.
    if (prepares_own_opaque_colour()) {
        return renderer::run_surface_setup([&] { render(input, state); });
    }

    // Sky and classic layers declare their own prepared reads. Other enhanced layers keep the outer scope.
    if (m_layer != Layer::Sky && enhanced_rendering_available()) {
        return BucketRenderer::record_colour(input, state);
    }

    // A draw that fails throws; its message becomes the error.
    try {
        render(input, state);
        return {};
    } catch (const std::exception& failure) {
        return unexpected(Error{failure.what()});
    }
}

void LayerRenderer::render(const renderer::FrameInput& input, renderer::RenderState& state) {
    // The animated layer's instances are posed for the frame's time before they draw.
    if (m_layer == Layer::Animated) {
        m_scene.set_instances(m_layer, m_scene.animated_instances(input.seconds));
    }

    // The sky draws only its part of the shells; the other layers draw whole.
    if (m_layer == Layer::Sky) {
        m_scene.draw_sky(input, state, m_sky_shells);
    } else {
        m_scene.draw_layer(m_layer, input, state);
    }

    // The mobys' debug views draw after them.
    if (m_layer == Layer::Mobys) {
        m_scene.draw_probe_spheres(input, state);
        m_scene.draw_culling_debug(input, state);
    }
}

void LayerRenderer::render_depth(const renderer::FrameInput& input, renderer::RenderState& state) {
    // The sky draws no depth.
    if (m_layer != Layer::Sky) {
        // The animated layer's instances are posed for the frame's time before they draw.
        if (m_layer == Layer::Animated) {
            m_scene.set_instances(m_layer, m_scene.animated_instances(input.seconds));
        }

        m_scene.draw_layer(m_layer, input, state);
    }
}

}  // namespace openrac::scene
