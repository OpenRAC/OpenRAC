// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Embree captures shade visible surfaces from the completed runtime-reference GI field.

#include "enhanced/lighting/environment_bake.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cfenv>
#include <memory>
#include <numeric>
#include <stdexcept>

#include "common/profiler.h"
#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/bake_transport.h"
#include "enhanced/lighting/environment_filter.h"
#include "enhanced/lighting/environment_gi.h"
#include "enhanced/lighting/environment_placement.h"
#include "enhanced/lighting/probe_regions.h"
#include "enhanced/lighting/spatial_placement.h"

namespace openrac::lighting {
namespace {
using namespace bake_detail;

// Caps an explicit stage limit by the borrowed pool's budget.
unsigned worker_budget(const BakeExecution& execution) {
    // Without a shared pool, zero retains hardware concurrency selection.
    if (!execution.pool) {
        return execution.threads;
    }

    // Zero requests the full existing pool rather than another hardware-sized set.
    if (execution.threads == 0) {
        return execution.pool->size();
    }

    return std::min(execution.threads, execution.pool->size());
}

// Immutable inputs borrowed for the lifetime of the capture workers.
struct Capture {
    const Scene& scene;
    const BakeSettings& settings;
    const CaptureGi& gi;
    const EnvironmentBakeSettings& options;
};

// Adds the light of each sun that `receiver`, facing `n`, sees to `irradiance`.
void add_sunlight(const Capture& context, Float3 n, Float3 receiver, Float3& irradiance) {
    const auto& scene = context.scene;
    const auto& settings = context.settings;

    // Add each sun.
    for (std::size_t i = 0; i < scene.input.suns.size(); ++i) {
        const auto& sun = scene.input.suns[i];
        const float cosine = std::max(0.f, dot(n, scene.to_suns[i]));

        // Suns behind the surface are skipped.
        if (cosine <= 0) {
            continue;
        }

        const float visibility = scene.occluded(
                                     receiver,
                                     scene.to_suns[i],
                                     settings.ray_bias,
                                     std::numeric_limits<float>::infinity()
                                 )
                                     ? .1f
                                     : 1.f;

        // Each channel.
        for (unsigned c = 0; c < 3; ++c) {
            irradiance[c] += sun.irradiance[c] * (sun.primary ? settings.sunlight_scale[c] : 1)
                             * cosine * visibility;
        }
    }
}

// Visible geometry receives runtime GI and shadowed sun; emission retains its visible intensity.
Float3 capture(const Capture& context, Float3 origin, Float3 direction, Float3 sky_colour) {
    const auto& [scene, settings, gi, options] = context;
    const auto hit =
        scene.trace(origin, direction, settings.ray_bias, std::numeric_limits<float>::infinity());

    // A miss sees the sky.
    if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
        return sky_colour;
    }

    auto n = unit({hit.hit.Ng_x, hit.hit.Ng_y, hit.hit.Ng_z});

    // Face the normal toward the ray.
    if (dot(n, direction) > 0) {
        n = mul(n, -1);
    }

    const auto p = add(origin, mul(direction, hit.ray.tfar));
    const auto& triangle = scene.triangle(hit.hit);

    const auto albedo = bake_material(
        scene.input,
        triangle,
        hit.hit.u,
        hit.hit.v,
        {{1, 1, 1}, settings.terrain_vertex_albedo, settings.terrain_vertex_albedo_strength}
    );
    auto irradiance = gi.sample(p, n, mul(direction, -1), options);
    const auto receiver = add(p, mul(n, settings.ray_bias));

    add_sunlight(context, n, receiver, irradiance);

    // Reuse emission texture/vertex modulation with the visible, rather than bake-boosted, colour.
    Float3 result{};
    if (triangle.visible_emission != Float3{}) {
        auto visible = triangle;
        visible.emission = triangle.visible_emission;
        visible.mesh_emission = false;
        result = bake_emission(scene.input, visible, hit.hit.u, hit.hit.v);
    }

    // Each channel.
    for (unsigned c = 0; c < 3; ++c) {
        result[c] += albedo[c] * irradiance[c] / kPi;
    }

    return result;
}

struct CaptureRay {
    Float3 direction;
    Float3 sky;
};

std::vector<CaptureRay> capture_rays(const Capture& context, unsigned size) {
    auto sky = context.settings;
    sky.sky_intensity = 1;
    sky.sky_weight = 1;
    std::vector<CaptureRay> rays;
    rays.reserve(std::size_t(6) * size * size);
    for (unsigned face = 0; face < 6; ++face) {
        for (unsigned y = 0; y < size; ++y) {
            for (unsigned x = 0; x < size; ++x) {
                const auto direction = environment_direction(
                    face, {(float(x) + .5f) / float(size), (float(y) + .5f) / float(size)}
                );
                rays.push_back(
                    {direction, sample_bake_environment(context.scene.input, direction, sky)}
                );
            }
        }
    }
    return rays;
}

// Capture six source faces with directions shared by all probes of this resolution.
std::vector<Float3> capture_faces(
    const Capture& context, Float3 origin, std::span<const CaptureRay> rays
) {
    const profiling::Zone zone("Capture environment faces");
    std::vector<Float3> faces(rays.size());
    for (std::size_t i = 0; i < rays.size(); ++i) {
        faces[i] = capture(context, origin, rays[i].direction, rays[i].sky);
    }

    return faces;
}

// Workers write disjoint probe bands and inherit the caller's arithmetic environment on each batch.
void capture_parallel(
    EnvironmentAsset& asset, const Capture& context, const BakeExecution& execution
) {
    std::atomic<unsigned> next{0};
    std::unique_ptr<BakeThreadPool> local;

    // Standalone captures can run without the batch coordinator's persistent pool.
    if (!execution.pool) {
        local = std::make_unique<BakeThreadPool>(execution.threads);
    }

    auto& pool = execution.pool ? *execution.pool : *local;

    const unsigned count = std::min(
        static_cast<unsigned>(asset.probes.size()),
        execution.pool ? worker_budget(execution) : pool.size()
    );
    std::fenv_t environment;

    // A previous GI batch may have used directed rounding on these same workers.
    if (std::fegetenv(&environment) != 0) {
        throw std::runtime_error("cannot read reflection floating-point environment");
    }
    const auto filter_plan = prepare_environment_filter(asset, context.options.filter_samples);
    const auto rays = capture_rays(context, asset.resolution);

    // Tasks borrow capture state until run() drains them, including failed captures.
    const auto result = pool.run(count, [&] {
        // A failure stops the other workers and passes the error on.
        try {
            // Reused workers must not retain a preceding stage's arithmetic mode.
            if (std::fesetenv(&environment) != 0) {
                throw std::runtime_error("cannot set reflection floating-point environment");
            }

            // Each worker takes the next capture.
            for (unsigned id = next.fetch_add(1); id < asset.probes.size();
                 id = next.fetch_add(1)) {
                const auto faces = capture_faces(context, asset.probes[id].position, rays);
                filter_environment(
                    asset, id, faces, context.options.filter_samples, filter_plan.get()
                );
            }
        } catch (...) {
            next.store(static_cast<unsigned>(asset.probes.size()));
            throw;
        }
    });

    // A failed run is an error.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

void append_authored_probe(
    const EnvironmentProbe& probe, EnvironmentAsset& asset, EnvironmentPlacementReport& report
) {
    const auto index = static_cast<unsigned>(asset.probes.size());

    asset.probes.push_back(probe);
    asset.influences.push_back({index, probe.frame, probe.minimum, probe.maximum});
    ++report.unpruned_probes;
    report.capture_positions.push_back(probe.position);
    report.capture_bounds.push_back(probe);
    report.capture_projections.push_back(probe);
    report.influence_captures.push_back(index);
}

// Gameplay can use the entire baked field, including open air beyond the render mesh.
// Returns corner `corner` of `grid` in world space; set bits pick the far side.
Float3 grid_corner(const ProbeGrid& grid, unsigned corner) {
    Float3 offset{};

    // Per axis.
    for (unsigned axis = 0; axis < offset.size(); ++axis) {
        // Set bits pick the far side.
        if (corner & (1u << axis)) {
            offset[axis] = float(grid.dimensions[axis] - 1) * grid.spacing[axis];
        }
    }

    return add(grid.origin, grid.frame.to_world(offset));
}

void place_global_probe(
    const BakeScene& source,
    std::span<const ProbeVolume> gi,
    const GlobalEnvironmentProbe& settings,
    EnvironmentAsset& asset,
    EnvironmentPlacementReport& report
) {
    Float3 minimum = gi.front().grid.origin;
    Float3 maximum = minimum;

    const auto include = [&](Float3 point) {
        // Grow the bounds per axis.
        for (unsigned axis = 0; axis < point.size(); ++axis) {
            minimum[axis] = std::min(minimum[axis], point[axis]);
            maximum[axis] = std::max(maximum[axis], point[axis]);
        }
    };

    // Include each GI grid.
    for (const auto& volume : gi) {
        const auto& grid = volume.grid;

        // Each corner.
        for (unsigned corner = 0; corner < 8; ++corner) {
            include(grid_corner(grid, corner));
        }
    }

    // Include each triangle.
    for (const auto& triangle : source.triangles) {
        // Each corner.
        for (const auto& vertex : triangle.vertices) {
            include(vertex);
        }
    }

    // Keep baked receivers inside the shader's edge fade, even after its receiver offset.
    constexpr float kPadding = 2.f;
    EnvironmentProbe probe;

    // Pad each axis.
    for (unsigned axis = 0; axis < minimum.size(); ++axis) {
        const float lo = minimum[axis] - kPadding;
        const float hi = maximum[axis] + kPadding;
        const float origin = settings.origin ? (*settings.origin)[axis] : std::midpoint(lo, hi);

        probe.minimum[axis] = lo;
        probe.maximum[axis] = hi;
        probe.position[axis] = origin;
        probe.projection_minimum[axis] = std::min(lo, origin - kPadding);
        probe.projection_maximum[axis] = std::max(hi, origin + kPadding);
    }

    report.global_capture = static_cast<unsigned>(asset.probes.size());
    append_authored_probe(probe, asset, report);
}

// The inputs of bake_environment.
struct EnvironmentInputs {
    const BakeScene& source;                         // Lit geometry.
    const BakeSettings& settings;                    // Bake controls.
    std::span<const ProbeVolume> gi;                 // Baked GI grids.
    std::span<const EnvironmentFloorSample> floors;  // Playable floors.
    const EnvironmentBakeSettings& options;          // Capture controls.
    const BakeExecution& execution;                  // Workers.
    const BakeScene* gameplay_collision;             // Collision, or null for `source`.
    const bake_detail::SpatialPlacement* spatial;    // Shared placement, or null to build one.
    const ProbeBricks* bricks;
    const ProbeVolume* captures;
};

// Throws when an environment bake setting is out of range.
void validate_environment_options(const EnvironmentBakeSettings& options) {
    // Options must be in range.
    if (options.maximum_probes == 0 || options.maximum_probes > kEnvironmentProbeLimit
        || options.resolution < 4 || options.resolution > 256
        || !std::has_single_bit(options.resolution) || options.filter_samples == 0
        || options.filter_samples > 4096 || !std::isfinite(options.spacing) || options.spacing <= 0
        || !std::isfinite(options.box_distance) || options.box_distance <= 1
        || !std::isfinite(options.minimum_capture_spacing) || options.minimum_capture_spacing < 0
        || options.minimum_capture_spacing > 64 || !std::isfinite(options.minimum_space_area)
        || options.minimum_space_area < 0 || options.minimum_space_area > 256
        || !std::isfinite(options.merge_overlap) || options.merge_overlap < .8f
        || options.merge_overlap > 1 || !std::isfinite(options.merge_loss_fraction)
        || options.merge_loss_fraction < 0 || options.merge_loss_fraction > .01f
        || options.merge_max_misses > 8 || !std::isfinite(options.merge_brightness_ratio)
        || options.merge_brightness_ratio < 1 || options.merge_brightness_ratio > 8
        || !std::isfinite(options.merge_colour_distance) || options.merge_colour_distance < 0
        || options.merge_colour_distance > 1) {
        throw std::runtime_error("invalid environment bake settings");
    }

    // Authored volumes must fit the budget.
    if (options.authored_volumes.size() + options.global_probe.has_value()
        > options.maximum_probes) {
        throw std::runtime_error("authored reflection volumes exceed maximum_probes");
    }
}

// Places the authored volumes and the global probe of `options`.
void place_authored_probes(
    const BakeScene& source,
    std::span<const ProbeVolume> gi,
    const EnvironmentBakeSettings& options,
    EnvironmentAsset& asset,
    EnvironmentPlacementReport& report
) {
    // Each volume.
    for (const auto& volume : options.authored_volumes) {
        // Whole-level volumes.
        if (volume.level_bounds) {
            // Their origin must be finite.
            if (volume.origin && !std::ranges::all_of(*volume.origin, [](float value) {
                    return std::isfinite(value);
                })) {
                throw std::runtime_error("reflection capture origin must be finite");
            }

            place_global_probe(source, gi, {volume.origin}, asset, report);
            continue;
        }

        append_authored_probe(
            {volume.bounded_origin(), volume.minimum, volume.maximum}, asset, report
        );
    }

    report.authored_volumes = static_cast<unsigned>(options.authored_volumes.size());

    // Place the global probe when asked.
    if (options.global_probe) {
        place_global_probe(source, gi, *options.global_probe, asset, report);
    }
}

// Places captures over the playable floors with the spatial watershed and measures how well they
// cover the surfaces.
void place_spatial_probes(
    const EnvironmentInputs& in,
    EnvironmentAsset& asset,
    EnvironmentPlacementReport& report,
    const Scene& render
) {
    const auto& [source, settings, gi, floors, options, execution, gameplay_collision, spatial_input, bricks, captures] =
        in;
    const auto* spatial = spatial_input;

    const auto& collision = gameplay_collision ? *gameplay_collision : source;
    std::optional<SpatialPlacement> owned;

    // Build the placement when none was given.
    if (!spatial) {
        owned = build_spatial_placement(
            collision,
            floors,
            settings,
            {.reflection_box_distance = options.box_distance},
            execution
        );
        spatial = &*owned;
    }

    asset.probes = place_spatial_environment_probes(
        source,
        collision,
        gi,
        floors,
        settings,
        options,
        *spatial,
        report,
        asset.influences,
        bricks,
        captures,
        &render,
        execution
    );
#if defined(__ANDROID__)
    // The surface audit does not affect reflection placement or captured lighting.
    report.surface_coverage.skipped = true;
#else
    report.surface_coverage = measure_environment_surface_coverage(
        source, collision, floors, settings, asset.influences, asset.probes, execution
    );
#endif
}
}  // namespace

// NOLINTNEXTLINE(readability-function-size): nine inputs, a public API the baker and tests call
EnvironmentAsset bake_environment(
    const BakeScene& source,
    const BakeSettings& settings,
    std::span<const ProbeVolume> gi,
    std::span<const EnvironmentFloorSample> floors,
    const EnvironmentBakeSettings& options,
    const BakeExecution& execution,
    EnvironmentPlacementReport* placement,
    const BakeScene* gameplay_collision,
    const bake_detail::SpatialPlacement* spatial,
    const ProbeBricks* bricks,
    const ProbeVolume* captures
) {
    const profiling::Zone trace("Bake environment probes");

    // Options must be in range.
    if (gi.empty()) {
        throw std::runtime_error("invalid environment bake settings");
    }

    validate_environment_options(options);

    const unsigned threads = worker_budget(execution);

    // Reflection capture reads visible emission at the hit, using the baked GI separately.
    const Scene scene(
        source,
        settings.sunlight_direction,
        {.threads = threads, .prepare_emission_averages = false}
    );
    const CaptureGi field(gi, bricks, captures);
    EnvironmentAsset asset;

    asset.colour_format = settings.texture_format;
    asset.resolution = options.resolution;
    asset.level = gi[0].grid.level;
    asset.scene_hash = gi[0].grid.scene_hash;
    asset.settings_hash = gi[0].grid.settings_hash;
    EnvironmentPlacementReport local_report;
    auto& report = placement ? *placement : local_report;

    // Authored placement uses the authored volumes.
    if (options.has_authored_placement()) {
        place_authored_probes(source, gi, options, asset, report);
    } else {
        place_spatial_probes(
            {source,
             settings,
             gi,
             floors,
             options,
             execution,
             gameplay_collision,
             spatial,
             bricks,
             captures},
            asset,
            report,
            scene
        );
    }

    // No captures, nothing to bake.
    if (asset.probes.empty()) {
        return asset;
    }

    // The atlas is capped.
    if (asset.height() > 16384 || asset.width() > 16384
        || std::uint64_t(asset.width()) * asset.height() * 4 > 512ull * 1024 * 1024) {
        throw std::runtime_error(
            "environment atlas exceeds texture/storage safety limits; reduce resolution"
        );
    }

    asset.pixels.resize(std::size_t(asset.width()) * asset.height());
    capture_parallel(asset, {scene, settings, field, options}, execution);
    scene.check_error();
    integrate_environment_brdf(asset, options.filter_samples * 2);
    asset.validate();

    return asset;
}
}  // namespace openrac::lighting
