// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Coverage diagnostics and descriptions shared by offline bake commands.

#include "polaris/enhanced/tools/baker/output/report.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string_view>

#include "common/profiler.h"
#include "polaris/enhanced/lighting/bake_lz4.h"
#include "polaris/enhanced/tools/baker/sources/activation.h"

namespace fs = std::filesystem;

namespace openrac::lighting {
namespace {
// Serializes local source gains with their explicit bounds, rather than reporting only a global scalar.
void write_emission_regions(std::ostream& output, std::span<const SurfaceEmissionRegion> regions) {
    output << '[';

    // Write each region.
    for (std::size_t n = 0; n < regions.size(); ++n) {
        // Separate records without a trailing comma.
        if (n != 0) {
            output << ',';
        }

        const auto& region = regions[n];

        output << "{\"minimum\":[" << region.minimum[0] << ',' << region.minimum[1] << ','
               << region.minimum[2] << "],\"maximum\":[" << region.maximum[0] << ','
               << region.maximum[1] << ',' << region.maximum[2] << "],\"scale\":" << region.scale
               << '}';
    }

    output << ']';
}

// Writes the profile's version, sampling, spacing and storage fields, the first of its record.
void write_profile_settings(std::ostream& output, const LevelBakeProfile& profile) {
    const auto& settings = profile.activation.bake;
    const auto& spacing = profile.sparse_spacing;
    const auto resolution = profile.map_resolution;

    output << std::setprecision(9) << "{\"version\":1,\"sky_intensity\":"
           << settings.sky_intensity
           // Placement strategy belongs in cache/report identity, not the irradiance settings hash.
           << ",\"strategy\":\"" << (profile.strategy == BakeStrategy::Scene ? "scene" : "gameplay")
           << '"' << ",\"surface_emission_scale\":" << settings.surface_emission_scale
           << ",\"sky_weight\":" << settings.sky_weight << ",\"sunlight_scale\":["
           << settings.sunlight_scale[0] << ',' << settings.sunlight_scale[1] << ','
           << settings.sunlight_scale[2] << ']'
           << ",\"terrain_vertex_albedo\":" << (settings.terrain_vertex_albedo ? "true" : "false")
           << ",\"terrain_vertex_albedo_strength\":" << settings.terrain_vertex_albedo_strength
           << ",\"texture_compression\":\"" << probe_texture_name(settings.texture_format) << '"'
           << ",\"depth_compression\":\"RG16 UNORM local mean/spread (canonical maps)\""
           << ",\"emission_averaging_version\":1"
           // Both native cache validation and launcher readiness compare this profile.
           << ",\"playable_surface_coverage_version\":1"
           << ",\"probe_format_version\":" << kProbeFormatVersion
           << ",\"bake_version\":" << kProbeBakeVersion << ",\"sparse_spacing\":[" << spacing[0]
           << ',' << spacing[1] << ',' << spacing[2] << "],\"dense_spacing\":["
           << profile.dense_spacing[0] << ',' << profile.dense_spacing[1] << ','
           << profile.dense_spacing[2] << "],\"resolution\":" << resolution
           << ",\"rays\":" << settings.rays_per_probe;
    output << ",\"adaptive_rays\":" << (settings.adaptive_rays ? "true" : "false");

    // LZ4 storage is reported when the build has it.
    if (bake_lz4_available()) {
        output << ",\"asset_storage\":\"lz4-v1\"";
    }
}

// Writes one authored reflection volume's record.
void write_reflection_volume(std::ostream& output, const AuthoredEnvironmentVolume& volume) {
    // A whole-level volume or a box.
    if (volume.level_bounds) {
        output << "\"bounds\":\"level\"";
    } else {
        output << "\"minimum\":[" << volume.minimum[0] << ',' << volume.minimum[1] << ','
               << volume.minimum[2] << "],\"maximum\":[" << volume.maximum[0] << ','
               << volume.maximum[1] << ',' << volume.maximum[2] << ']';
    }

    // Its origin, when set.
    if (const auto& origin = volume.origin) {
        output << ",\"origin\":[" << (*origin)[0] << ',' << (*origin)[1] << ',' << (*origin)[2]
               << ']';
    }
}

// Writes the reflection fields of `environment`: the global probe and the authored volumes.
void write_reflections(std::ostream& output, const EnvironmentBakeSettings& environment) {
    output << ",\"reflections\":true";

    // Report the global probe.
    if (const auto& probe = environment.global_probe) {
        output << ",\"global_reflection_probe\":{";

        // Its origin, when set.
        if (const auto& origin = probe->origin) {
            output << "\"origin\":[" << (*origin)[0] << ',' << (*origin)[1] << ',' << (*origin)[2]
                   << ']';
        }

        output << '}';
    }

    // Report the authored volumes.
    if (const auto& volumes = environment.authored_volumes; !volumes.empty()) {
        output << ",\"authored_reflection_volumes\":[";

        // Each volume.
        for (unsigned i = 0; i < volumes.size(); ++i) {
            output << (i ? ",{" : "{");
            write_reflection_volume(output, volumes[i]);
            output << '}';
        }

        output << ']';
    }
}

// Writes the transport fields of `profile` after the reflections.
void write_transport_settings(std::ostream& output, const LevelBakeProfile& profile) {
    const auto& settings = profile.activation.bake;
    const auto& environment = profile.activation.environment;
    const auto light_set = profile.activation.light_set;

    output << ",\"bounces\":" << settings.bounces << ",\"sky\":\""
           << (settings.use_level_sky ? "level" : "uniform") << "\""
           << ",\"light_set\":" << light_set << ",\"environment\":[" << environment[0] << ','
           << environment[1] << ',' << environment[2] << ']' << ",\"seed\":" << settings.seed
           << ",\"ray_bias\":" << settings.ray_bias
           << ",\"distance_exponent\":" << settings.distance_exponent
           << ",\"min_inside_fraction\":" << settings.min_inside_fraction
           << ",\"relocation_iterations\":" << settings.relocation_iterations
           << ",\"relocation_max_fraction\":" << settings.relocation_max_fraction;

    // Planners retain the optional direction in each completed bake's input record.
    if (settings.sunlight_direction) {
        const auto& direction = *settings.sunlight_direction;

        output << ",\"sunlight_direction\":[" << direction[0] << ',' << direction[1] << ','
               << direction[2] << ']';
    }

    output << ",\"surface_emission_regions\":";
    write_emission_regions(output, settings.surface_emission_regions);
}

// Writes the playable-space limits of `profile` and its playable areas.
void write_playable_space(std::ostream& output, const LevelBakeProfile& profile) {
    const auto& traversal = profile.activation.bake.traversal;

    output << ",\"playable_space\":{\"jump_distance\":" << traversal.jump_distance
           << ",\"jump_rise\":" << traversal.jump_rise << ",\"jump_drop\":" << traversal.jump_drop
           << ",\"player_radius\":" << traversal.player_radius
           << ",\"player_height\":" << traversal.player_height
           << ",\"minimum_swim_depth\":" << traversal.minimum_swim_depth << '}';

    // Report the playable areas.
    if (!profile.playable_areas.empty()) {
        output << ",\"playable_areas\":[";
        bool first = true;

        // Each area.
        for (const auto& area : profile.playable_areas) {
            // Separate the records.
            if (!first) {
                output << ',';
            }

            first = false;
            output << "{\"minimum\":[" << area.minimum[0] << ',' << area.minimum[1] << ','
                   << area.minimum[2] << "],\"maximum\":[" << area.maximum[0] << ','
                   << area.maximum[1] << ',' << area.maximum[2] << "]}";
        }

        output << ']';
    }
}

// The probe volumes one terrain coverage report samples.
struct TerrainProbes {
    const ProbeVolume& volume;        // The grid under report.
    const ProbeVolume& unclassified;  // The same grid with every probe valid.
    const ProbeVolume* coarse;        // The sparse grid to compare with, or null.
};

// What one terrain coverage report counts.
struct TerrainCounts {
    std::size_t covered = 0;          // Centres the grid samples.
    std::size_t total = 0;            // Centres checked.
    std::size_t opposed = 0;          // Triangles whose winding opposes the authored normal.
    std::size_t upright = 0;          // Centres facing up.
    std::size_t upright_covered = 0;  // Upright centres the grid samples.
    std::size_t classification_fallbacks = 0;  // Centres only the validity mask drops.
    std::size_t coarse_covered = 0;            // Centres the sparse grid samples.
    std::size_t combined_covered = 0;          // Centres the two grids together sample.
    std::size_t compared = 0;                  // Centres both the sparse and combined sample.
    double difference_squared = 0;             // Sum of squared combined minus sparse.
    double reference_squared = 0;              // Sum of squared sparse irradiance.
};

// An instance's matrix columns' cofactors and determinant, which carry authored normals.
struct NormalTransform {
    Float3 ca;          // Cofactor column of the first axis.
    Float3 cb;          // Cofactor column of the second axis.
    Float3 cc;          // Cofactor column of the third axis.
    float determinant;  // Determinant of the matrix's upper 3x3.
};

// A terrain triangle's centre, mean transformed normal and geometric normal.
struct TerrainSample {
    Float3 position{};   // The centre.
    Float3 normal{};     // Mean of the authored normals, transformed.
    Float3 geometric{};  // Cross product of the edges.
};

// Returns the normal transform of `instance`'s matrix.
NormalTransform normal_transform(const scene::Instance& instance) {
    const auto& m = instance.matrix;
    const Float3 a{m[0], m[1], m[2]};
    const Float3 b{m[4], m[5], m[6]};
    const Float3 c{m[8], m[9], m[10]};

    const auto ca = renderer::cross(b, c);
    const auto cb = renderer::cross(c, a);
    const auto cc = renderer::cross(a, b);
    const float determinant = renderer::dot(a, ca);

    return {ca, cb, cc, determinant};
}

// Returns the centre and normals of the triangle at index `i` of `primitive`.
TerrainSample terrain_sample(
    const scene::LevelData& level,
    const scene::Instance& instance,
    const NormalTransform& transform,
    const scene::Primitive& primitive,
    std::size_t i
) {
    TerrainSample sample;
    auto& position = sample.position;
    auto& normal = sample.normal;
    std::array<Float3, 3> points;

    // Its corners.
    for (unsigned k = 0; k < 3; ++k) {
        const auto& vertex = level.vertices.at(level.indices.at(primitive.first_index + i + k));

        points[k] = renderer::transform_point(
            instance.matrix, {vertex.position[0], vertex.position[1], vertex.position[2]}
        );

        // Sum the centre and the normal per axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            position[axis] += points[k][axis] / 3;

            // A singular matrix keeps the geometric normal.
            if (std::abs(transform.determinant) > 1e-12f) {
                normal[axis] +=
                    (transform.ca[axis] * vertex.normal[0] + transform.cb[axis] * vertex.normal[1]
                     + transform.cc[axis] * vertex.normal[2])
                    / transform.determinant;
            }
        }
    }

    sample.geometric = renderer::cross(
        Float3{
            points[1][0] - points[0][0], points[1][1] - points[0][1], points[1][2] - points[0][2]
        },
        Float3{
            points[2][0] - points[0][0], points[2][1] - points[0][1], points[2][2] - points[0][2]
        }
    );

    return sample;
}

// True when `position` lies within the cells of `volume`'s grid on every axis.
bool inside_grid(const ProbeVolume& volume, const Float3& position) {
    bool inside = true;

    Float3 relative{};

    // The point relative to the grid's origin.
    for (unsigned axis = 0; axis < 3; ++axis) {
        relative[axis] = position[axis] - volume.grid.origin[axis];
    }

    relative = volume.grid.frame.to_local(relative);

    // Inside on every axis, within the grid's cells.
    for (unsigned axis = 0; axis < 3; ++axis) {
        const float coordinate = relative[axis] / volume.grid.spacing[axis];

        inside = inside && coordinate >= 0
                 && coordinate <= static_cast<float>(volume.grid.dimensions[axis] - 1);
    }

    return inside;
}

// Adds the sparse and combined samples at `position` facing `normal` to `counts`.
void compare_with_coarse(
    const TerrainProbes& probes, const Float3& position, const Float3& normal, TerrainCounts& counts
) {
    const auto base = sample_probes(*probes.coarse, position, normal);
    const auto combined = sample_probe_volumes(*probes.coarse, &probes.volume, position, normal);

    counts.coarse_covered += base.has_value();
    counts.combined_covered += combined.has_value();

    // Both must sample.
    if (!base || !combined) {
        return;
    }

    ++counts.compared;

    // Sum the difference per channel.
    for (unsigned channel = 0; channel < 3; ++channel) {
        const double delta = combined->irradiance[channel] - base->irradiance[channel];

        counts.difference_squared += delta * delta;
        counts.reference_squared += double(base->irradiance[channel]) * base->irradiance[channel];
    }
}

// Adds one terrain centre in the grid's bounds to `counts`.
void count_terrain_sample(
    TerrainSample sample, const TerrainProbes& probes, TerrainCounts& counts
) {
    auto& normal = sample.normal;
    const auto& position = sample.position;

    counts.opposed += renderer::dot(normal, sample.geometric) < 0;

    // A missing normal uses the geometric one.
    if (renderer::dot(normal, normal) < 1e-12f) {
        normal = sample.geometric;
    }

    ++counts.total;
    const bool valid = sample_probes(probes.volume, position, normal).has_value();

    // Count points that only the validity mask drops.
    if (!valid && sample_probes(probes.unclassified, position, normal)) {
        ++counts.classification_fallbacks;
    }

    counts.covered += valid;

    // Compare the dense and coarse results.
    if (probes.coarse) {
        compare_with_coarse(probes, position, normal, counts);
    }

    // Upright terrain is counted apart.
    if (normal[2] > 0.5f * std::sqrt(renderer::dot(normal, normal))) {
        ++counts.upright;
        counts.upright_covered += valid;
    }
}

// Adds the centre of every triangle of terrain `instance` to `counts`.
void count_terrain_instance(
    const scene::LevelData& level,
    const scene::Instance& instance,
    const TerrainProbes& probes,
    TerrainCounts& counts
) {
    const auto transform = normal_transform(instance);

    // Each primitive of the instance.
    for (const auto& primitive : level.models.at(instance.model).primitives) {
        // Each triangle.
        for (std::size_t i = 0; i + 2 < primitive.index_count; i += 3) {
            const auto sample = terrain_sample(level, instance, transform, primitive, i);

            // With a coarse grid only terrain inside the dense grid counts.
            if (probes.coarse && !inside_grid(probes.volume, sample.position)) {
                continue;
            }

            count_terrain_sample(sample, probes, counts);
        }
    }
}

// Writes the coverage lines of `counts`, and the comparison when there is a `coarse` grid.
void write_terrain_counts(std::ostream& output, const TerrainCounts& counts, bool coarse) {
    const auto covered = counts.covered;
    const auto total = counts.total;

    output << "Terrain centroid coverage " << covered << '/' << total << " ("
           << (total ? 100.0 * static_cast<double>(covered) / static_cast<double>(total) : 0.0)
           << " percent); unweighted geometry samples, not screen coverage\n";
    output << "Upward terrain coverage " << counts.upright_covered << '/' << counts.upright
           << "; winding opposes authored normal on " << counts.opposed << '/' << total
           << " triangles\n";
    output << "Fallbacks attributable to probe classification " << counts.classification_fallbacks
           << "; diagnostic only, invalid probes remain disabled\n";

    // With a coarse grid the comparison is reported too.
    if (coarse) {
        output << "Within dense nominal bounds: " << total << " terrain centres; sparse covered "
               << counts.coarse_covered << "; dense covered " << covered << "; combined covered "
               << counts.combined_covered
               << "\nCombined vs sparse relative RMS irradiance difference "
               << (counts.reference_squared > 0
                       ? std::sqrt(counts.difference_squared / counts.reference_squared)
                       : 0)
               << " over " << counts.compared
               << " shared samples; difference is not a quality metric\n";
    }
}
}  // namespace

std::string probe_header_bytes(const std::filesystem::path& path) {
    auto bytes = read_bake_asset(path, kMaxProbeAssetBytes);

    // A compressed asset is unpacked first.
    if (is_lz4_bake_asset(bytes)) {
        bytes = decompress_bake_asset(bytes, kMaxProbeAssetBytes);
    }

    constexpr std::size_t kMaximumHeaderBytes = 256;
    constexpr std::string_view kHex = "0123456789abcdef";
    const auto count = std::min(bytes.size(), kMaximumHeaderBytes);
    std::string result;

    result.reserve(count * 2);

    // Two hex digits per byte.
    for (const auto byte : std::span(bytes).first(count)) {
        result += kHex[byte >> 4];
        result += kHex[byte & 15];
    }

    return result;
}

std::string describe_level_bake_profile(const LevelBakeProfile& profile) {
    std::ostringstream output;

    write_profile_settings(output, profile);

    // Reflections are reported when they are on.
    if (profile.environment.enabled) {
        write_reflections(output, profile.environment);
    }

    write_transport_settings(output, profile);
    write_playable_space(output, profile);
    output << ",\"free_probe_placement_version\":13";

    if (profile.dobbo_building_transport_version != 0) {
        output << ",\"dobbo_building_transport_version\":"
               << profile.dobbo_building_transport_version;
    }

    output << "}\n";

    return output.str();
}

// Geometry queries only: this does not start the game or render images. Use
// authored normals/positions to expose coverage hidden by fallback. These are
// view-independent samples, without the fragment shader's camera-facing flip.
void report_terrain_coverage(
    const scene::LevelData& level,
    const ProbeVolume& volume,
    const ProbeVolume* coarse,
    std::ostream& output
) {
    const profiling::Zone trace("Report terrain probe coverage");
    auto unclassified = volume;

    // A copy with every probe valid, to count what the validity mask drops.
    for (auto& probe : unclassified.probes) {
        probe.valid = true;
    }

    const TerrainProbes probes{volume, unclassified, coarse};
    TerrainCounts counts;

    // Sample the centre of every terrain triangle.
    for (const auto& instance : level.instances[static_cast<std::size_t>(scene::Layer::Terrain)]) {
        count_terrain_instance(level, instance, probes, counts);
    }

    write_terrain_counts(output, counts, coarse != nullptr);
}

void write_bake_file(const fs::path& path, std::span<const std::uint8_t> bytes) {
    const profiling::Zone timing("Write bake asset");

    const fs::path temporary = path.string() + ".tmp";

    // A bake never writes over an earlier one.
    if (fs::exists(path) || fs::exists(temporary)) {
        throw std::runtime_error("output or temporary file already exists");
    }

    // Make the output's folder.
    if (!path.parent_path().empty()) {
        fs::create_directories(path.parent_path());
    }

    std::ofstream file(temporary, std::ios::binary);

    // A failed write is an error.
    if (!file
        || !file.write(
            reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
        )) {
        throw std::runtime_error("cannot write probe output");
    }

    file.close();

    // A failed close is an error.
    if (!file) {
        throw std::runtime_error("cannot close probe output");
    }

    fs::rename(temporary, path);
}

namespace {
// Reports source counts and the colour-space assumptions used for transport.
void write_scene_report(
    std::ostream& report,
    const BakeSceneExport& exported,
    const BakeSettings& settings,
    unsigned light_set
) {
    const auto& environment = exported.scene.environment;

    const auto vertex_emitters = std::count_if(
        exported.scene.triangles.begin(),
        exported.scene.triangles.end(),
        [](const BakeTriangle& triangle) {
            return triangle.emission_vertex_colour
                   && *std::max_element(triangle.emission.begin(), triangle.emission.end()) > 0;
        }
    );
    report << "\nstatic_instances terrain " << exported.instances[0] << " ties "
           << exported.instances[1] << " shrubs " << exported.instances[2] << " mobys "
           << exported.instances[3] << "\nskipped_mobys " << exported.skipped_mobys
           << "\nskipped_glow_triangles " << exported.skipped_glow << "\ntriangles "
           << exported.scene.triangles.size() << "\nemissive_triangles "
           << exported.emissive_triangles << "\nbake_surfaces " << exported.surface_instances
           << "\ntextures " << exported.scene.textures.size() << "\nskipped_blended_primitives "
           << exported.skipped_blended << "\nautomatic_liquid_triangles "
           << exported.automatic_liquid_triangles << "\nskipped_degenerate_triangles "
           << exported.skipped_degenerate << "\nlight_set " << light_set << "\nanalytic_lights "
           << exported.scene.suns.size() << "\nenvironment_linear_radiance " << environment[0]
           << ' ' << environment[1] << ' ' << environment[2] << "\nenvironment_source "
           << (settings.use_level_sky && !exported.scene.sky_radiance.empty() ? "level sky panorama"
                                                                              : "uniform fallback")
           << "\nsky_resolution " << exported.scene.sky_width << ' ' << exported.scene.sky_height
           << "\nsurface_emission_regions " << settings.surface_emission_regions.size()
           << "\nsurface_emission_scale " << settings.surface_emission_scale << "\nsky_intensity "
           << settings.sky_intensity << "\npoint_emitters " << exported.scene.point_emitters.size()
           << "\nemission_vertex_colour_triangles " << vertex_emitters << "\nsky_model "
           << "sky_intensity * (" << (1 - settings.sky_weight) << " * primary directional colour + "
           << settings.sky_weight << " * sky)"
           << "\nprimary_directional_colour " << exported.scene.primary_directional_colour[0] << ' '
           << exported.scene.primary_directional_colour[1] << ' '
           << exported.scene.primary_directional_colour[2]
           << "\ntexture_colour sRGB decoded to linear; terrain vertex colour optionally used as "
              "albedo"
           << "\nemission two-sided linear radiance; area/power and direction sampling with MIS at "
              "probes "
              "and bounces";
}

// Reports grid identity and the actual padded GPU payload, excluding its file header.
void write_grid_report(std::ostream& report, const ProbeGrid& grid, const BakeSettings& settings) {
    constexpr std::size_t kMapTexelBytes =
        12;  // Packed RGB irradiance and two float distance moments.
    constexpr std::size_t kMetadataBytes = 8;  // RGBA16F offset and status per allocated tile.
    ProbeVolume payload;

    payload.grid = grid;
    const auto resolution = grid.map_resolution;

    report << "\nprobe_origin " << grid.origin[0] << ' ' << grid.origin[1] << ' ' << grid.origin[2]
           << "\nprobe_orientation " << grid.frame.axis[0] << ' ' << grid.frame.axis[1]
           << "\nprobe_pitch " << grid.frame.pitch[0] << ' ' << grid.frame.pitch[1]
           << "\nprobe_roll " << grid.frame.roll[0] << ' ' << grid.frame.roll[1]
           << "\nprobe_dimensions " << grid.dimensions[0] << ' ' << grid.dimensions[1] << ' '
           << grid.dimensions[2] << "\nprobe_spacing " << grid.spacing[0] << ' ' << grid.spacing[1]
           << ' ' << grid.spacing[2] << "\nprobe_count " << grid.probe_count()
           << "\nmap_resolution " << resolution << "\nmaximum_moment_distance " << grid.max_distance
           << "\ntexel_samples_per_axis " << kProbeTexelSamplesPerAxis << "\nrays_per_probe "
           << settings.rays_per_probe << "\nsurface_bounces " << settings.bounces << "\nseed "
           << settings.seed << "\nscene_hash " << grid.scene_hash << "\nsettings_hash "
           << grid.settings_hash << "\nmap_and_metadata_bytes "
           << payload.atlas_capacity() * (kMapTexelBytes * grid.texels_per_probe() + kMetadataBytes)
           << '\n';

    // Retain the direction beside the bake identity for local lighting inspection.
    if (settings.sunlight_direction) {
        const auto& direction = *settings.sunlight_direction;

        report << "sunlight_direction " << direction[0] << ' ' << direction[1] << ' '
               << direction[2] << '\n';
    }

    report << "relocation_iterations " << settings.relocation_iterations
           << "\nrelocation_max_spacing_fraction " << settings.relocation_max_fraction
           << "\nplacement paired ray-crossing parity; closed shells treated as solids"
           << "\nminimum_inside_fraction " << settings.min_inside_fraction << '\n';
}

// Records resolved material emission without reclassifying textures.
void write_material_report(std::ostream& report, const scene::LevelData& level) {
    // Resolved shared definitions, rather than a second material classifier.
    // Keep the actual colours in the local bake audit alongside counts.
    for (std::size_t i = 0; i < level.materials.size(); ++i) {
        const auto& material = level.materials[i];

        // Only emitting materials are listed.
        if (*std::max_element(material.emission.begin(), material.emission.end()) <= 0) {
            continue;
        }

        report << "emission_material " << i << " linear_rgb " << material.emission[0] << ' '
               << material.emission[1] << ' ' << material.emission[2] << " vertex_colour "
               << material.emission_vertex_colour << " contrast " << material.emission_contrast
               << " diffuse_scale " << material.diffuse_scale << " texture ";

        // The emission texture, when there is one.
        if (material.emission_image >= 0) {
            report << std::quoted(
                level.image_paths.at(static_cast<std::size_t>(material.emission_image))
            );
        } else {
            report << "implicit-white";
        }

        report << '\n';
    }
}
}  // namespace

// Scene counts and resolved materials remain fixed throughout a prepared level batch.
ProbeBakeReport::ProbeBakeReport(
    const scene::LevelData& level,
    const BakeSceneExport& exported,
    const BakeSettings& settings,
    unsigned light_set
)
    : m_settings(settings) {
    const profiling::Zone trace("Prepare probe reports");

    std::ostringstream scene_text;
    std::ostringstream material_text;

    write_scene_report(scene_text, exported, settings, light_set);
    write_material_report(material_text, level);
    m_scene = scene_text.str();
    m_materials = material_text.str();
}

// Grid identity, allocation and settings remain explicit in every report.
std::string ProbeBakeReport::describe(const ProbeGrid& grid) const {
    const profiling::Zone trace("Describe probe bake");
    std::ostringstream report;

    report << "probe_format_version " << kProbeFormatVersion << "\nbake_version "
           << grid.bake_version << "\ngame_version " << grid.game_version << "\nlevel "
           << grid.level;
    report << m_scene;
    write_grid_report(report, grid, m_settings);
    report << m_materials;

    return report.str();
}

// Standalone commands use the same snapshot and formatting as persistent batches.
std::string describe_probe_bake(
    const scene::LevelData& level,
    const BakeSceneExport& exported,
    const ProbeGrid& grid,
    const BakeSettings& settings,
    unsigned light_set
) {
    return ProbeBakeReport(level, exported, settings, light_set).describe(grid);
}

}  // namespace openrac::lighting
