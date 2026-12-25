// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Scene validation, Embree ownership and cutout filtering for offline bakes.

#include "polaris/enhanced/lighting/bake_scene.h"

#include <bit>
#include <cfenv>
#include <map>
#include <string>

#include "common/log.h"
#include "common/profiler.h"
#include "polaris/enhanced/lighting/bake_material.h"
#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_workers.h"
#include "polaris/enhanced/lighting/embree_device.h"

namespace openrac::lighting::bake_detail {
namespace {
// ---- Validation ----

// Cache alpha extremes once for each source texture.
struct TextureAlpha {
    bool opaque = true;
    bool transparent = true;
};

// Texture indices are sufficient within one immutable scene. Use exact float bits so
// grouping cannot change the arithmetic of a representative triangle.
struct EmissionAverageKey {
    int emission_texture;
    int opacity_texture;
    bool vertex_colour;
    std::uint32_t contrast;
    std::uint32_t cutoff;
    std::array<std::uint32_t, 3> emission;
    std::array<std::uint32_t, 3> alpha;
    std::array<std::array<std::uint32_t, 2>, 3> uv;
    std::array<std::array<std::uint32_t, 3>, 3> tint;

    auto operator<=>(const EmissionAverageKey&) const = default;
};

using EmissionAverages = std::map<EmissionAverageKey, std::optional<Float3>>;

EmissionAverageKey emission_average_key(
    const BakeTriangle& triangle, bool opaque, bool include_coverage = false
) {
    using Key = EmissionAverageKey;
    const bool masked = triangle.emission_uses_cutout && !opaque && triangle.texture >= 0
                        && triangle.alpha_cutoff > 0;
    const bool varying =
        include_coverage || triangle.emission_texture >= 0 || triangle.emission_vertex_colour;
    // The untextured partial-alpha fallback also depends on the cutoff and vertex alpha.
    const bool use_alpha = varying && triangle.emission_uses_cutout
                           && (masked || (triangle.texture < 0 && triangle.alpha_cutoff > 0));
    return {
        triangle.emission_texture,
        varying && masked ? triangle.texture : -1,
        triangle.emission_vertex_colour,
        std::bit_cast<std::uint32_t>(triangle.emission_contrast),
        use_alpha ? std::bit_cast<std::uint32_t>(triangle.alpha_cutoff) : 0u,
        std::bit_cast<decltype(Key::emission)>(triangle.emission),
        use_alpha ? decltype(Key::alpha){std::bit_cast<std::uint32_t>(triangle.multipliers[0][3]),
                                        std::bit_cast<std::uint32_t>(triangle.multipliers[1][3]),
                                        std::bit_cast<std::uint32_t>(triangle.multipliers[2][3])}
                  : decltype(Key::alpha){},
        triangle.emission_texture >= 0 || (varying && masked)
            ? std::bit_cast<decltype(Key::uv)>(triangle.uv)
            : decltype(Key::uv){},
        triangle.emission_vertex_colour
            ? std::bit_cast<decltype(Key::tint)>(triangle.emission_colours)
            : decltype(Key::tint){}
    };
}

// Native callers must satisfy the same local emission bounds as authored profiles.
void validate_emission_regions(const BakeSettings& settings) {
    // Check each region.
    for (const auto& region : settings.surface_emission_regions) {
        // Nonfinite bounds or gain would poison transport estimates and fingerprints.
        if (!finite(region.minimum) || !finite(region.maximum) || !std::isfinite(region.scale)
            || region.scale < 0) {
            throw std::runtime_error("invalid surface emission region");
        }

        // Check each axis.
        for (unsigned axis = 0; axis < 3; ++axis) {
            // Empty or planar boxes are allowed, but inverted bounds are not.
            if (region.minimum[axis] > region.maximum[axis]) {
                throw std::runtime_error("invalid surface emission region bounds");
            }
        }
    }
}

// Reject settings that could create invalid rays or unbounded allocation requests.
void validate_settings(const BakeSettings& settings, std::size_t triangle_count) {
    validate_emission_regions(settings);

    // Overrides must form a finite ray even when supplied directly by native callers.
    if (settings.sunlight_direction) {
        unit(*settings.sunlight_direction);
    }

    // Reject invalid per-channel sun correction before preparing transport.
    if (!finite(settings.sunlight_scale)
        || std::any_of(settings.sunlight_scale.begin(), settings.sunlight_scale.end(), [](float v) {
               return v < 0 || v > 4;
           })) {
        throw std::runtime_error("sunlight_scale requires three finite values between 0 and 4");
    }

    // Bound sampling and relocation settings before allocating worker data.
    if (settings.rays_per_probe < 16 || settings.bounces > 32 || !std::isfinite(settings.ray_bias)
        || !std::isfinite(settings.surface_emission_scale) || settings.surface_emission_scale < 0
        || !std::isfinite(settings.sky_intensity) || settings.sky_intensity < 0
        || !std::isfinite(settings.sky_weight) || settings.sky_weight < 0 || settings.sky_weight > 1
        || settings.ray_bias <= 0 || !std::isfinite(settings.distance_exponent)
        || settings.distance_exponent < 1 || settings.distance_exponent > 256
        || !std::isfinite(settings.min_inside_fraction) || settings.min_inside_fraction <= 0.5f
        || settings.min_inside_fraction > 1 || settings.relocation_iterations > 32
        || !std::isfinite(settings.relocation_max_fraction) || settings.relocation_max_fraction < 0
        || settings.relocation_max_fraction > 0.45f || triangle_count > 0xffffffffu / 3) {
        throw std::runtime_error("invalid probe bake settings");
    }
}

// Linear colours must be finite and nonnegative; reflectance also stays within unity.
void validate_colour(Float3 c, bool bounded) {
    // Reflectance is bounded; emitted radiance may exceed unity.
    if (!finite(c) || *std::min_element(c.begin(), c.end()) < 0
        || (bounded && *std::max_element(c.begin(), c.end()) > 1)) {
        throw std::runtime_error("invalid linear bake colour");
    }
}

// Rejects nonfinite interpolation coordinates before Embree or texture traversal consumes them.
void validate_triangle_coordinates(const BakeTriangle& triangle) {
    // Wrapped UV arithmetic still requires finite coordinates.
    for (auto uv : triangle.uv) {
        // A nonfinite UV cannot select a valid texel footprint.
        if (!std::isfinite(uv[0]) || !std::isfinite(uv[1])) {
            throw std::runtime_error("invalid bake UV");
        }
    }

    // Embree requires finite triangle positions.
    for (auto p : triangle.vertices) {
        // Reject invalid positions before uploading acceleration buffers.
        if (!finite(p)) {
            throw std::runtime_error("invalid bake vertex");
        }
    }
}

// Check material indices, authored tints and vertices before traversal can reference them.
void validate_triangle(
    const BakeTriangle& triangle, const BakeScene& input, const BakeSettings& settings
) {
    // Validate authored tints only when the albedo path consumes them.
    if (settings.terrain_vertex_albedo && triangle.terrain_prelighting
        && settings.terrain_vertex_albedo_strength > 0) {
        // Every vertex contributes to interpolation, even outside the probe grid.
        for (auto tint : triangle.authored_colours) {
            validate_colour(tint, false);
        }
    }

    // Diffuse scaling cannot create negative or super-unit reflectance.
    if (!std::isfinite(triangle.diffuse_scale) || triangle.diffuse_scale < 0
        || triangle.diffuse_scale > 1) {
        throw std::runtime_error("invalid bake diffuse scale");
    }

    // Contrast is from 1 to 4.
    if (!std::isfinite(triangle.emission_contrast) || triangle.emission_contrast < 1
        || triangle.emission_contrast > 4) {
        throw std::runtime_error("invalid bake emission contrast");
    }

    validate_colour(triangle.diffuse, true);
    validate_colour(triangle.emission, false);

    // Emission colours are consumed only by the authored brightness path.
    if (triangle.emission_vertex_colour) {
        // All emitting vertices must have finite, nonnegative colours.
        for (const auto& tint : triangle.emission_colours) {
            validate_colour(tint, false);
        }
    }

    // Emission indices must reference retained source textures.
    if (triangle.emission_texture < -1
        || (triangle.emission_texture >= 0
            && static_cast<std::size_t>(triangle.emission_texture) >= input.textures.size())) {
        throw std::runtime_error("invalid bake emission texture");
    }

    // GS colour multipliers may exceed unity but must remain finite.
    for (const auto& multiplier : triangle.multipliers) {
        validate_colour({multiplier[0], multiplier[1], multiplier[2]}, false);

        // Coverage interpolation requires finite, nonnegative alpha.
        if (!std::isfinite(multiplier[3]) || multiplier[3] < 0) {
            throw std::runtime_error("invalid bake vertex alpha");
        }
    }

    // Cutout references and thresholds must be valid before the callback runs.
    if (triangle.texture < -1
        || (triangle.texture >= 0
            && static_cast<std::size_t>(triangle.texture) >= input.textures.size())
        || !std::isfinite(triangle.alpha_cutoff) || triangle.alpha_cutoff < 0
        || triangle.alpha_cutoff > 1) {
        throw std::runtime_error("invalid bake material");
    }

    validate_triangle_coordinates(triangle);
}
}  // namespace

struct EmissionAverageCache::Impl {
    const BakeScene& scene;
    std::map<int, EmissionAverages> by_rounding;
};

EmissionAverageCache::EmissionAverageCache(const BakeScene& scene)
    : m_impl(std::make_unique<Impl>(Impl{scene, {}})) {}

EmissionAverageCache::~EmissionAverageCache() = default;

std::vector<EmissionIntegral> integrate_mesh_emission(
    const BakeScene& scene, std::span<const EmissionIntegralRequest> requests
) {
    std::map<EmissionAverageKey, std::size_t> unique;
    std::vector<EmissionIntegralRequest> jobs;
    std::vector<std::size_t> slots;

    slots.reserve(requests.size());

    // Collect the unique requests.
    for (const auto request : requests) {
        const auto key =
            emission_average_key(scene.triangles[request.triangle], request.known_opaque, true);
        const auto [entry, inserted] = unique.try_emplace(key, jobs.size());

        // New keys add a job.
        if (inserted) {
            jobs.push_back(request);
        }

        slots.push_back(entry->second);
    }

    std::vector<EmissionIntegral> integrals(jobs.size());

    parallel_bake_indices(jobs.size(), {}, [&](std::size_t index) {
        const auto job = jobs[index];
        integrals[index] =
            integrate_bake_emission(scene, scene.triangles[job.triangle], job.known_opaque);
    });
    std::vector<EmissionIntegral> results;

    results.reserve(requests.size());

    // Copy each result in request order.
    for (const auto slot : slots) {
        results.push_back(integrals[slot]);
    }

    return results;
}

// ---- Embree acceleration ----

void Scene::check_error() const {
    // Embree errors belong to the worker that performed the query.
    if (const RTCError error = rtcGetDeviceError(device); error != RTC_ERROR_NONE) {
        throw std::runtime_error(
            "Embree probe bake failed (error " + std::to_string(static_cast<int>(error)) + ")"
        );
    }
}

void Scene::filter_alpha(const RTCFilterFunctionNArguments* args) {
    const auto& scene = *static_cast<const Scene*>(args->geometryUserPtr);

    // Embree may evaluate several candidates in one filter invocation.
    for (unsigned lane = 0; lane < args->N; ++lane) {
        // Inactive lanes must retain their original rejection state.
        if (args->valid[lane] == 0) {
            continue;
        }

        const auto primitive = scene.triangle_ids[1][RTCHitN_primID(args->hit, args->N, lane)];
        const auto& triangle = scene.input.triangles[primitive];

        // Reject transparent candidates without restarting traversal.
        if (material_opacity(
                scene.input,
                triangle,
                RTCHitN_u(args->hit, args->N, lane),
                RTCHitN_v(args->hit, args->N, lane)
            )
            < triangle.alpha_cutoff) {
            // Reject this candidate without restarting traversal. Both query
            // types search past holes without relying on surface winding.
            args->valid[lane] = 0;
        }
    }
}

namespace {
// One emission average still to compute.
struct AverageJob {
    std::size_t triangle;            // Source triangle.
    bool opaque;                     // True when no texel is cut out.
    std::optional<Float3>* average;  // Where the average goes.
};

// The emission averages a scene still needs, and where each emitter finds its own.
struct EmissionAverageWork {
    EmissionAverages new_averages;                // Averages made by this scene.
    EmissionAverages* shared_averages = nullptr;  // The cache's averages, or null.
    std::vector<AverageJob> jobs;                 // Averages to compute.
    // Each emitter's index and where its average is found.
    std::vector<std::pair<std::size_t, const std::optional<Float3>*>> targets;

    // Returns where the average of `triangle`, source index `i`, is found: the shared cache, or a
    // new entry whose first use adds a job.
    const std::optional<Float3>* find(const BakeTriangle& triangle, std::size_t i, bool opaque) {
        const auto key = emission_average_key(triangle, opaque);
        const std::optional<Float3>* average = nullptr;

        // Look in the shared cache.
        if (shared_averages) {
            const auto found = shared_averages->find(key);

            // Reuse a cached average.
            if (found != shared_averages->end()) {
                average = &found->second;
            }
        }

        // Otherwise make a new one.
        if (!average) {
            const auto [entry, inserted] = new_averages.try_emplace(key);
            average = &entry->second;

            // New keys add a job.
            if (inserted) {
                jobs.push_back({i, opaque, &entry->second});
            }
        }

        return average;
    }
};

// Whether a triangle can never be cut out, or is cut out everywhere.
struct TriangleAlpha {
    bool opaque = false;       // No texel is cut out.
    bool transparent = false;  // Every texel is cut out.
};

// Classifies texture extrema once rather than scanning them per triangle.
std::vector<TextureAlpha> texture_alphas(const BakeScene& input) {
    std::vector<TextureAlpha> texture_alpha;

    // Each texture.
    for (const auto& texture : input.textures) {
        auto& alpha = texture_alpha.emplace_back();

        // RGBA byte alpha determines guaranteed opaque and invisible cases.
        for (std::size_t i = 3; i < texture.rgba.size(); i += 4) {
            alpha.opaque = alpha.opaque && texture.rgba[i] == 255;
            alpha.transparent = alpha.transparent && texture.rgba[i] == 0;
        }
    }

    return texture_alpha;
}

// Classifies `triangle` with its texture's extrema.
TriangleAlpha triangle_alpha(
    const BakeTriangle& triangle, const std::vector<TextureAlpha>& texture_alpha
) {
    // The half-alpha margin keeps bilinear rounding away from the cutoff.
    const bool opaque = triangle.texture < 0
                        || (triangle.alpha_cutoff <= .5f
                            && texture_alpha.at(static_cast<std::size_t>(triangle.texture)).opaque
                            && triangle.multipliers[0][3] == 1 && triangle.multipliers[1][3] == 1
                            && triangle.multipliers[2][3] == 1);
    const bool transparent =
        triangle.texture >= 0 && triangle.alpha_cutoff > 0
        && (texture_alpha.at(static_cast<std::size_t>(triangle.texture)).transparent
            || std::all_of(
                triangle.multipliers.begin(), triangle.multipliers.end(), [](const auto& colour) {
                    return colour[3] == 0;
                }
            ));

    return {opaque, transparent};
}

// Adds triangle `i` as an emitter when it emits and has area, finding its emission average.
void add_emitter(
    Scene& scene,
    EmissionAverageWork& averages,
    bool prepare_averages,
    std::size_t i,
    TriangleAlpha alpha
) {
    const auto& triangle = scene.input.triangles[i];
    const bool opaque = alpha.opaque;
    const bool transparent = alpha.transparent;

    // Preserve emitter weights and random choices even for invisible emitters.
    const float strength = *std::max_element(triangle.emission.begin(), triangle.emission.end());

    // Only positive emission contributes area-weighted selection entries.
    if (strength > 0) {
        const auto a = add(triangle.vertices[1], mul(triangle.vertices[0], -1));
        const auto b = add(triangle.vertices[2], mul(triangle.vertices[0], -1));
        const auto normal = cross(a, b);
        const float twice_area = std::sqrt(dot(normal, normal));

        // Degenerate triangles have no emitting area or usable normal.
        if (twice_area > 1e-12f) {
            // Opaque averaged emitters share averages.
            if (prepare_averages && !transparent && !triangle.mesh_emission
                && triangle.average_emission_for_bake) {
                const auto* average = averages.find(triangle, i, opaque);

                averages.targets.emplace_back(scene.emitters.size(), average);
            }

            scene.emission_weight += double(twice_area) * .5 * strength;
            scene.emitters.push_back(
                {i, scene.emission_weight, twice_area * .5f, mul(normal, 1 / twice_area)}
            );
        }
    }
}
}  // namespace

// Retain source indices and emitter weights while classifying traversal geometry.
void Scene::collect_triangles(const SceneOptions& options) {
    EmissionAverageWork averages;

    // A shared cache prepares averages.
    if (options.emission_cache && options.prepare_emission_averages) {
        auto& cache = *options.emission_cache->m_impl;

        // The cache must belong to this scene.
        if (&cache.scene != &input) {
            throw std::runtime_error("emission cache belongs to another bake scene");
        }

        averages.shared_averages = &cache.by_rounding[std::fegetround()];
    }

    const auto texture_alpha = texture_alphas(input);

    // Keep source order stable for emitter selection and material lookup.
    for (std::size_t i = 0; i < input.triangles.size(); ++i) {
        const auto& triangle = input.triangles[i];
        const auto alpha = triangle_alpha(triangle, texture_alpha);

        // Zero-cutoff and untextured faces retain their existing acceptance rules.
        if (!alpha.transparent) {
            triangle_ids[alpha.opaque ? 0 : 1].push_back(static_cast<std::uint32_t>(i));
        }

        add_emitter(*this, averages, options.prepare_emission_averages, i, alpha);
    }

    const auto& average_jobs = averages.jobs;
    const auto& average_targets = averages.targets;

    parallel_bake_indices(average_jobs.size(), {options.threads, options.pool}, [&](std::size_t i) {
        const auto [index, opaque, average] = average_jobs[i];
        *average = average_bake_emission(input, input.triangles[index], opaque);
    });

    // Store each average.
    for (const auto& [index, average] : average_targets) {
        emitters[index].average_emission = *average;
    }

    // Publish only completed work. A failed preparation cannot cache a partial result.
    if (averages.shared_averages) {
        averages.shared_averages->merge(averages.new_averages);
    }

    const auto reused = average_targets.size() - average_jobs.size();

    // Report reused averages.
    if (reused) {
        log::info(
            "triangle emission averages: {} computed, {} reused", average_jobs.size(), reused
        );
    }
}

// Upload one opaque or cutout group with independent Embree ownership.
namespace {
using TriangleIndex = std::array<std::uint32_t, 3>;

// Writes the triangles `source_ids` of `input` to Embree's vertex and index buffers.
void upload_triangles(
    const BakeScene& input,
    const std::vector<std::uint32_t>& source_ids,
    Float3* vertices,
    TriangleIndex* indices
) {
    // Source IDs preserve material identity after opaque/cutout partitioning.
    for (std::size_t i = 0; i < source_ids.size(); ++i) {
        // Each triangle uploads three independent source vertices.
        for (unsigned j = 0; j < 3; ++j) {
            vertices[3 * i + j] = input.triangles[source_ids[i]].vertices[j];
        }

        const auto first = static_cast<std::uint32_t>(i * 3);

        indices[i] = {first, first + 1, first + 2};
    }
}

// Returns the direction toward each sun of `input`, the primary one from `sunlight_direction`
// when given.
std::vector<Float3> sun_directions(
    const BakeScene& input, const std::optional<Float3>& sunlight_direction
) {
    std::vector<Float3> to_suns;

    // Normalise authored sun directions once for all probe grids.
    for (const auto& sun : input.suns) {
        // Secondary fill retains its authored direction.
        const auto direction =
            sun.primary ? sunlight_direction.value_or(sun.direction) : sun.direction;
        to_suns.push_back(mul(unit(direction), -1));
    }

    return to_suns;
}

// Adds the point and rectangle emitters of `scene` after its surface emitters.
void add_light_emitters(Scene& scene) {
    const auto& input = scene.input;
    auto& emission_weight = scene.emission_weight;
    auto& emitters = scene.emitters;

    // Point emitters follow surface emitters in the original selection order.
    for (std::size_t i = 0; i < input.point_emitters.size(); ++i) {
        const auto& light = input.point_emitters[i];
        const float power = *std::max_element(light.intensity.begin(), light.intensity.end());

        // Zero-power point emitters cannot contribute to transport.
        if (power > 0) {
            emission_weight += power;
            emitters.push_back({input.triangles.size() + i, emission_weight, 0, {}});
        }
    }

    // Virtual rectangles follow existing sources without introducing collision surfaces.
    for (std::size_t i = 0; i < input.area_emitters.size(); ++i) {
        const auto& light = input.area_emitters[i];
        const auto crossed = cross(light.axis_u, light.axis_v);
        const float area = 4 * std::sqrt(dot(crossed, crossed));
        const float power = *std::max_element(light.radiance.begin(), light.radiance.end());

        // Zero radiance contributes no selection probability.
        if (power > 0) {
            emission_weight += area * power;
            emitters.push_back(
                {input.triangles.size() + input.point_emitters.size() + i,
                 emission_weight,
                 area,
                 unit(crossed)}
            );
        }
    }
}

// Releases what a failed scene build created: its scenes and device.
void release_partial_scene(const Scene& scene) {
    const auto handle = scene.handle;
    const auto rectangle_handle = scene.rectangle_handle;

    // Scene creation can fail before returning an owned handle.
    if (handle) {
        rtcReleaseScene(handle);
    }

    // Rectangle acceleration may already exist when geometry preparation fails.
    if (rectangle_handle) {
        rtcReleaseScene(rectangle_handle);
    }
}
}  // namespace

void Scene::build_geometry(unsigned group) {
    const profiling::Zone trace("Build bake geometry");

    const auto& source_ids = triangle_ids[group];

    // Empty groups must not create an invalid zero-sized geometry.
    if (source_ids.empty()) {
        return;
    }

    RTCGeometry geometry = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE);

    // Release partially created geometry if buffer allocation fails.
    try {
        check_error();
        auto* vertices = static_cast<Float3*>(rtcSetNewGeometryBuffer(
            geometry,
            RTC_BUFFER_TYPE_VERTEX,
            0,
            RTC_FORMAT_FLOAT3,
            sizeof(Float3),
            source_ids.size() * 3
        ));
        using Index = std::array<std::uint32_t, 3>;
        auto* indices = static_cast<Index*>(rtcSetNewGeometryBuffer(
            geometry, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3, sizeof(Index), source_ids.size()
        ));
        check_error();

        // Source IDs preserve material identity after opaque/cutout partitioning.
        upload_triangles(input, source_ids, vertices, indices);

        // Opaque geometry bypasses the coverage callback entirely.
        if (group == 1) {
            rtcSetGeometryUserData(geometry, this);
            rtcSetGeometryIntersectFilterFunction(geometry, filter_alpha);
            rtcSetGeometryOccludedFilterFunction(geometry, filter_alpha);
        }

        rtcCommitGeometry(geometry);
        rtcAttachGeometryByID(handle, geometry, group);
        check_error();
    } catch (...) {
        // Only successfully created geometry needs release during failure cleanup.
        if (geometry) {
            rtcReleaseGeometry(geometry);
        }

        throw;
    }

    rtcReleaseGeometry(geometry);
}

Scene::Scene(
    const BakeScene& source,
    const std::optional<Float3>& sunlight_direction,
    const SceneOptions& options
)
    : input(source) {
    const profiling::Zone trace("Build Embree BVH");

    collect_triangles(options);

    to_suns = sun_directions(input, sunlight_direction);

    device = new_embree_device(
        options.threads > 0 ? "threads=" + std::to_string(options.threads) : std::string()
    );

    // Device creation may fail before a scene can own it.
    if (!device) {
        throw std::runtime_error("could not create Embree device");
    }

    // Release the device and scene together if preparation fails.
    try {
        handle = rtcNewScene(device);
        check_error();
        rtcSetSceneFlags(handle, RTC_SCENE_FLAG_ROBUST);

        // High quality builds when asked.
        if (options.high_build_quality) {
            rtcSetSceneBuildQuality(handle, RTC_BUILD_QUALITY_HIGH);
        }

        // Opaque and cutout groups have separate traversal filters.
        for (unsigned group = 0; group < triangle_ids.size(); ++group) {
            build_geometry(group);
        }

        add_light_emitters(*this);

        // Prepare nearby mesh lights when asked.
        if (options.prepare_nearby_mesh_lights) {
            prepare_emitter_cells();
        }

        prepare_rectangles();
        build_rectangles();
        commit_embree_scene(handle);
        check_error();
    } catch (...) {
        release_partial_scene(*this);
        release_embree_device(device);
        throw;
    }
}

Scene::~Scene() {
    // Scenes without synthetic area sources allocate no emitter BVH.
    if (rectangle_handle) {
        rtcReleaseScene(rectangle_handle);
    }

    rtcReleaseScene(handle);
    release_embree_device(device);
}

// ---- Source validation ----

// Validate materials, lighting and dimensions before any ray can use them.
void validate_bake_scene(const BakeScene& input, const BakeSettings& settings) {
    validate_settings(settings, input.triangles.size());
    validate_colour(input.environment, false);
    validate_colour(input.primary_directional_colour, false);

    // Point-light falloff requires finite positions.
    for (const auto& light : input.point_emitters) {
        // Reject invalid light positions before any visibility ray is created.
        if (!finite(light.position)) {
            throw std::runtime_error("invalid bake point emitter position");
        }

        validate_colour(light.intensity, false);
    }

    // Degenerate rectangles cannot define a finite area probability density.
    for (const auto& light : input.area_emitters) {
        const auto crossed = cross(light.axis_u, light.axis_v);

        // Area emitters must be finite with a non-zero area.
        if (!finite(light.position) || !finite(light.axis_u) || !finite(light.axis_v)
            || dot(crossed, crossed) <= 0 || !std::isfinite(dot(crossed, crossed))) {
            throw std::runtime_error("invalid bake area emitter");
        }

        validate_colour(light.radiance, false);
    }

    // Sky dimensions and pixel count must describe the same panorama.
    if ((!input.sky_radiance.empty() || input.sky_width || input.sky_height)
        && (!input.sky_width || !input.sky_height || input.sky_width > 16384
            || input.sky_height > 16384
            || input.sky_radiance.size() != std::size_t{input.sky_width} * input.sky_height)) {
        throw std::runtime_error("invalid bake sky panorama");
    }

    // Every sky pixel contributes to environment filtering.
    for (const auto& pixel : input.sky_radiance) {
        validate_colour(pixel, false);
    }

    // Validate texture storage before any material lookup or callback.
    for (const auto& texture : input.textures) {
        // RGBA allocation size must match finite bounded dimensions.
        if (!texture.width || !texture.height || texture.width > 65536 || texture.height > 65536
            || texture.rgba.size() != std::size_t{texture.width} * texture.height * 4) {
            throw std::runtime_error("invalid bake texture");
        }
    }

    // Validate each material before building the corresponding geometry.
    for (const auto& triangle : input.triangles) {
        validate_triangle(triangle, input, settings);
    }

    // Authored sunlight requires valid radiance and a nonzero direction.
    for (const auto& sun : input.suns) {
        validate_colour(sun.irradiance, false);
        unit(sun.direction);
    }
}
}  // namespace openrac::lighting::bake_detail
