// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the files of LevelScene's drawing share: the passes of a layer, and what one layer, step and
// group being drawn holds (level_layer_draw.cpp, level_group_draw.cpp).

#pragma once

#include <array>
#include <chrono>
#include <cstring>
#include <format>
#include <optional>

#include "common/stats.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"
#include "polaris/features/scene/moby_passes.h"
#include "polaris/features/scene/shader_recipes.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/target.h"
#include "renderer_shaders.h"
#include "scene_shaders.h"

namespace openrac::scene {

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
inline const LayerGaugeNames& layer_gauge_names(Layer layer) {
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

// True when `layer` is scenery (terrain, ties or shrubs), whose colour the colour graph prepares.
inline bool prepares_scenery_colour(Layer layer) {
    return layer == Layer::Terrain || layer == Layer::Ties || layer == Layer::Shrubs;
}

// True when `layer` is the mobys and the colour graph prepares their colour, which needs enhanced
// rendering.
inline bool prepares_moby_colour(Layer layer) {
    return layer == Layer::Mobys && renderer::enhanced_rendering_available();
}

// True when the moby colour passes' CPU time is broken down in the stats (the
// OPENRAC_PROFILE_MOBY_COLOUR probe, with stats on).
inline bool profiles_moby_colour(Layer layer) {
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
    // Vulkan's breakdown of the opaque and blended submissions.
    vk::DrawSubmissionProfile opaque, blended;
    // Opaque draws whose neighbour was of the same group and material.
    std::uint64_t opaque_same_group_neighbors = 0;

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
        publish_vulkan(phase);
    }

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
inline std::span<const MobyPassStep> moby_colour_steps(bool opaque_effects) {
    return opaque_effects ? std::span<const MobyPassStep>(kMobyOpaqueSplitSteps)
                          : std::span<const MobyPassStep>(kMobyPassSteps);
}

// True when a colour step runs in this round. Without `batch` every step runs; else the late round
// (negative `phase`) takes the steps that are not opaque, phase 0 the static solid opaque ones and
// phase 1 the other opaque ones.
inline bool runs_colour_step(bool batch, int phase, bool opaque, bool static_solid) {
    return !batch || (phase < 0 ? !opaque : opaque && ((phase == 0) == static_solid));
}

// True when the effect step `step` runs for a material of blend mode `blend`.
inline bool runs_moby_effect_step(const MobyPassStep& step, int blend) {
    // A depth-only copy (blend 6) draws with the depth writes, before the blended rest.
    if (blend == 6) {
        return step.depth_write;
    }

    // Additive effects and the billboard's colour-only packet never enter the opaque split.
    return step.glow_split != 1 || (blend != 2 && (blend != 5 || step.opacity_split <= 0));
}

// True when an effect step's faces are sorted before drawing: a step with no depth writes in blend
// mode 1 or 3.
inline bool sorts_moby_effect_faces(const MobyPassStep& step, int blend) {
    return !step.depth_write && (blend == 1 || blend == 3);
}

// Returns the textures `materials` draw with, in their order: each one's image and emission image,
// `white` where it has none, as the layer and sky passes pick them (`textures` is by image).
inline std::vector<renderer::TextureHandle> material_textures(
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

// The state one draw_visible_layer call shares between its steps.
struct LevelScene::VisibleLayer {
    const LayerColourDraw& draw;                    // The layer, frame and options drawn.
    const PreparedLayerColour* prepared = nullptr;  // The layer's prepared colour, if any.
    std::vector<DrawGroup>& groups;                 // The layer's groups.
    const std::vector<bool>& visible;               // Which groups the colour pass shows.
    bool enhanced_materials = false;                // Whether the lighting's materials are on.
    std::uint64_t pvs_primitives_rejected = 0;      // The primitives the PVS hid.
    bool precise = false;                           // Precise depth is on.
    renderer::Mat4 drawn_clip{};                    // The camera's projection and view.
    bool palettes = false;                          // The joint palettes (live mobys) are bound.
    bool mobys = false;                             // The layer is the mobys'.
    bool profile = false;                           // The moby colour breakdown is profiled.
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
    renderer::gpu::DrawState how{};                     // How its draws are put into the target.
    bool premultiplied = false;                         // The blend is premultiplied (glass).
    std::optional<stats::Scope> layer_pass;             // The step's GPU timing.
};

}  // namespace openrac::scene
