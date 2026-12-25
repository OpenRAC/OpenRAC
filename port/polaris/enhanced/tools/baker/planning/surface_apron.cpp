// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Extend automatic grids to keep visible surfaces inside their dense blend band.

#include "polaris/enhanced/tools/baker/planning/surface_apron.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>
#include <tuple>
#include <unordered_set>

#include "common/profiler.h"
#include "polaris/enhanced/lighting/bake_material.h"
#include "polaris/enhanced/lighting/bake_math.h"
#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/probe_bricks.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/water/water_source.h"

namespace openrac::lighting {
namespace {
using namespace bake_detail;

// Group normals into the six sides of a cell, keeping opposite sides independent.
unsigned facing_side(Float3 normal) {
    const unsigned axis = unsigned(
        std::ranges::max_element(normal, {}, [](float a) { return std::abs(a); }) - normal.begin()
    );
    return axis * 2 + unsigned(normal[axis] < 0);
}

using SurfaceKey = std::tuple<Float3, unsigned, unsigned, bool>;

struct SurfaceKeyHash {
    std::size_t operator()(const SurfaceKey& key) const noexcept {
        const auto& [position, basin, side, water] = key;
        std::uint64_t hash = 14695981039346656037ull;

        for (const float coordinate : position) {
            hash = (hash ^ std::hash<float>{}(coordinate)) * 1099511628211ull;
        }

        hash = (hash ^ basin) * 1099511628211ull;
        hash = (hash ^ side) * 1099511628211ull;

        return static_cast<std::size_t>((hash ^ unsigned(water)) * 1099511628211ull);
    }
};

// Face a two-sided hit toward the viewing position.
Float3 facing_normal(const RTCHit& hit, Float3 view) {
    const auto normal = unit({hit.Ng_x, hit.Ng_y, hit.Ng_z});

    return dot(normal, view) < 0 ? mul(normal, -1) : normal;
}

// Combine sphere sampling with a denser band around the horizon for far facades.
std::array<Float3, 256> distant_view_directions(unsigned phase) {
    constexpr float golden_angle = 2.39996323f;
    std::array<Float3, 256> result{};

    for (unsigned i = 0; i < result.size(); ++i) {
        const float z = (2.f * (float(i % 128) + (float(phase) + .5f) / 8.f) / 128.f - 1.f)
                        * (i < 128 ? 1.f : .3f);
        const float azimuth = float(i) * golden_angle + float(phase) * (2 * kPi / 8);
        const float horizontal = std::sqrt(1 - z * z);

        result[i] = {horizontal * std::cos(azimuth), horizontal * std::sin(azimuth), z};
    }

    return result;
}

// Bound temporary receiver storage and merge worker results in their original viewpoint order.
template <typename Samples, typename Trace, typename Merge>
void sample_in_order(
    std::size_t count,
    const Scene& scene,
    const std::optional<Scene>& water,
    const BakeExecution& execution,
    Trace trace,
    Merge merge
) {
    constexpr std::size_t kViewsPerChunk = 16;
    constexpr std::size_t kChunksPerBatch = 32;
    std::array<Samples, kChunksPerBatch> samples;

    for (std::size_t start = 0; start < count; start += kViewsPerChunk * kChunksPerBatch) {
        const auto chunks =
            std::min(kChunksPerBatch, (count - start + kViewsPerChunk - 1) / kViewsPerChunk);
        parallel_bake_indices(chunks, execution, [&](std::size_t chunk) {
            auto& local = samples[chunk];
            local.clear();
            const auto first = start + chunk * kViewsPerChunk;

            for (auto index = first; index < std::min(first + kViewsPerChunk, count); ++index) {
                trace(index, local);
            }
            scene.check_error();

            if (water) {
                water->check_error();
            }
        });

        for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
            merge(samples[chunk]);
        }
    }
}

}  // namespace

BakeScene water_receivers(const std::filesystem::path& level) {
    BakeScene result;
    const auto profile = level / "probe-bake.json";

    if (!std::filesystem::is_regular_file(profile)
        || !bake_json::document(profile)["water_sources"].is_object()) {
        return result;
    }

    const auto decoded = water::decode_sources(level);

    if (!decoded) {
        throw std::runtime_error(decoded.error().message);
    }

    for (const auto& surface : (*decoded)["surfaces"].items()) {
        for (const auto& triangle : surface["triangles"].items()) {
            BakeTriangle face;

            for (unsigned i = 0; i < face.vertices.size(); ++i) {
                for (unsigned axis = 0; axis < face.vertices[i].size(); ++axis) {
                    const auto coordinate =
                        triangle[i][axis].number(std::numeric_limits<double>::quiet_NaN());

                    if (!std::isfinite(coordinate)) {
                        throw std::runtime_error("invalid water receiver coordinate");
                    }

                    face.vertices[i][axis] = static_cast<float>(coordinate);
                }
            }

            result.triangles.push_back(face);
        }
    }

    return result;
}

Float3 receiver_up(Float3 position, const std::optional<Float3>& gravity_centre) {
    if (gravity_centre) {
        const auto radial = add(position, mul(*gravity_centre, -1));

        if (dot(radial, radial) > 0) {
            return unit(radial);
        }
    }

    return {0, 0, 1};
}

std::vector<PlayableSurfaceSample> sample_playable_surfaces(
    const Scene& scene,
    const BakeScene& water,
    std::span<const EnvironmentFloorSample> floors,
    const BakeExecution& execution,
    const std::optional<Float3>& gravity_centre
) {
    const profiling::Zone timing("Sample playable surfaces");

    if (floors.empty()) {
        return {};
    }

    std::optional<Scene> water_scene;

    if (!water.triangles.empty()) {
        water_scene.emplace(water, Float3{}, SceneOptions{.threads = execution.threads});
    }

    std::vector<Float3> directions;

    for (int z : {-1, 0, 1}) {
        for (int y : {-1, 0, 1}) {
            for (int x : {-1, 0, 1}) {
                if (x || y || z) {
                    directions.push_back(unit({float(x), float(y), float(z)}));
                }

                if (z && (x || y)) {
                    directions.push_back(unit({float(2 * x), float(2 * y), float(z)}));
                }
            }
        }
    }

    // Only membership is queried; receiver insertion order remains floor and direction order.
    std::unordered_set<SurfaceKey, SurfaceKeyHash> visited;
    std::vector<PlayableSurfaceSample> result;

    // Trace independently, then keep the first sample in the original floor and direction order.
    const auto sample_floor = [&](std::size_t index, std::vector<PlayableSurfaceSample>& samples) {
        const auto& floor = floors[index];
        const auto up = receiver_up(floor.position, gravity_centre);
        const auto eye = add(floor.position, mul(up, 1.25f));
        const unsigned basin = floor.island.value_or(~0u);

        // Along each direction.
        for (const auto direction : directions) {
            const auto hit = scene.trace(eye, direction, .01f, kSurfaceApronDistance);

            const auto record = [&](const RTCRayHit& ray, bool liquid) {
                if (ray.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
                    return;
                }

                const auto point = add(eye, mul(direction, ray.ray.tfar));
                const auto view = mul(direction, -1);
                const auto normal = facing_normal(ray.hit, view);
                samples.push_back({point, normal, view, basin, liquid});
            };
            record(hit, false);

            // Water is transparent: keep the visible bed, and also sample the interface
            // whenever no opaque surface cuts off the ray before it reaches the water.
            if (water_scene && hit.ray.tfar > .01f) {
                record(water_scene->trace(eye, direction, .01f, hit.ray.tfar), true);
            }
        }
    };

    sample_in_order<std::vector<PlayableSurfaceSample>>(
        floors.size(), scene, water_scene, execution, sample_floor, [&](const auto& samples) {
            for (const auto& sample : samples) {
                const auto& p = sample.position;
                const Float3 cell{std::floor(p[0]), std::floor(p[1]), std::floor(p[2])};

                if (visited.emplace(cell, sample.basin, facing_side(sample.normal), sample.water)
                        .second) {
                    result.push_back(sample);
                }
            }
        }
    );

    scene.check_error();

    if (water_scene) {
        water_scene->check_error();
    }

    return result;
}

std::vector<Float3> select_cutscene_viewpoints(
    const Scene& scene, std::span<const Float3> positions
) {
    constexpr float cell_size = 4;
    std::map<std::array<int, 3>, std::vector<Float3>> cells;
    std::vector<Float3> viewpoints;

    for (const auto eye : positions) {
        const std::array cell{
            int(std::floor(eye[0] / cell_size)),
            int(std::floor(eye[1] / cell_size)),
            int(std::floor(eye[2] / cell_size))
        };
        auto& views = cells[cell];

        const bool already_seen = std::ranges::any_of(views, [&](Float3 previous) {
            const auto delta = add(eye, mul(previous, -1));
            const float distance = std::sqrt(dot(delta, delta));
            return distance == 0
                   || !scene.occluded(previous, mul(delta, 1 / distance), 0, distance);
        });

        if (!already_seen) {
            views.push_back(eye);
            viewpoints.push_back(eye);
        }
    }

    scene.check_error();

    return viewpoints;
}

std::vector<PlayableSurfaceSample> sample_visible_surfaces(
    const Scene& scene,
    const BakeScene& water,
    std::span<const EnvironmentFloorSample> floors,
    const BakeExecution& execution,
    std::span<const Float3> cutscene_cameras,
    const std::optional<Float3>& gravity_centre
) {
    const profiling::Zone timing("Sample distant and cutscene surfaces");
    std::optional<Scene> water_scene;

    if (!water.triangles.empty()) {
        water_scene.emplace(water, Float3{}, SceneOptions{.prepare_emission_averages = false});
    }

    std::array<std::array<Float3, 256>, 8> directions{};

    for (unsigned phase = 0; phase < directions.size(); ++phase) {
        directions[phase] = distant_view_directions(phase);
    }

    constexpr float patch_size = 4;

    // Keep gameplay and cutscene witnesses separate so both report their measured coverage.
    using Patches = std::map<std::tuple<bool, Float3, unsigned, bool>, PlayableSurfaceSample>;
    Patches patches;

    const auto sample_view =
        [&](Patches& local, Float3 eye, unsigned basin, std::size_t index, bool cutscene) {
            const float minimum_distance = cutscene ? 0.f : kSurfaceApronDistance;

            // Use the first hit so foreground objects still occlude the background.
            for (const auto direction : directions[index % directions.size()]) {
                const auto hit =
                    scene.trace(eye, direction, .01f, std::numeric_limits<float>::infinity());
                const auto record = [&](const RTCRayHit& ray, bool liquid) {
                    if (ray.hit.geomID == RTC_INVALID_GEOMETRY_ID
                        || ray.ray.tfar <= minimum_distance) {
                        return;
                    }

                    const auto position = add(eye, mul(direction, ray.ray.tfar));
                    const auto view = mul(direction, -1);
                    const auto normal = facing_normal(ray.hit, view);
                    const Float3 cell{
                        std::floor(position[0] / patch_size),
                        std::floor(position[1] / patch_size),
                        std::floor(position[2] / patch_size)
                    };
                    const PlayableSurfaceSample sample{
                        position, normal, view, basin, liquid, ray.ray.tfar, cutscene
                    };
                    const auto [it, inserted] =
                        local.try_emplace({cutscene, cell, facing_side(normal), liquid}, sample);

                    // Prefer the closest confirmed viewpoint so patch density follows the visible scale.
                    if (!inserted && sample.view_distance < it->second.view_distance) {
                        it->second = sample;
                    }
                };
                record(hit, false);

                if (water_scene && hit.ray.tfar > minimum_distance) {
                    record(water_scene->trace(eye, direction, .01f, hit.ray.tfar), true);
                }
            }
        };

    const auto trace = [&](std::size_t index, Patches& local) {
        if (index >= floors.size()) {
            const auto camera = index - floors.size();

            sample_view(local, cutscene_cameras[camera], ~0u, camera, true);
            return;
        }

        const auto& floor = floors[index];
        const auto up = receiver_up(floor.position, gravity_centre);
        const auto foot = add(floor.position, mul(up, .08f));
        const float roof = scene.trace(foot, up, .02f, 2.75f).ray.tfar;

        if (roof >= .75f) {
            const auto eye = add(foot, mul(up, std::min(2.5f, roof - .15f)));

            sample_view(local, eye, floor.island.value_or(~0u), index, false);
        }
    };
    sample_in_order<Patches>(
        floors.size() + cutscene_cameras.size(),
        scene,
        water_scene,
        execution,
        trace,
        [&](const Patches& local) {
            // Keep the earliest witness when distances tie.
            for (const auto& [key, sample] : local) {
                const auto [it, inserted] = patches.try_emplace(key, sample);

                if (!inserted && sample.view_distance < it->second.view_distance) {
                    it->second = sample;
                }
            }
        }
    );

    scene.check_error();

    if (water_scene) {
        water_scene->check_error();
    }

    std::vector<PlayableSurfaceSample> result;

    result.reserve(patches.size());

    for (const auto& [key, sample] : patches) {
        result.push_back(sample);
    }

    // After the gameplay apron, prefer the closest surfaces from either kind of viewpoint when
    // they compete for the remaining captures. Keep the existing order on older exports.
    if (!cutscene_cameras.empty()) {
        std::ranges::stable_sort(result, {}, &PlayableSurfaceSample::view_distance);
    }

    return result;
}

std::vector<PlayableSurfaceSample> sample_structure_surfaces(
    const Scene& scene, std::span<const BrickProbe> witnesses
) {
    const profiling::Zone timing("Sample visible structure surfaces");
    std::array<std::array<Float3, 256>, 8> directions{};

    for (unsigned phase = 0; phase < directions.size(); ++phase) {
        directions[phase] = distant_view_directions(phase);
    }

    // Two-unit patches retain the detail of narrow flying passages. Sample both
    // sides independently, using the closest unobstructed witness.
    constexpr float patch_size = 2;
    std::map<std::pair<Float3, unsigned>, PlayableSurfaceSample> patches;

    for (std::size_t i = 0; i < witnesses.size(); ++i) {
        const auto& witness = witnesses[i];
        const float reach = std::clamp(2 * witness.radius, 8.f, 24.f);
        const auto& rays = directions[i % directions.size()];

        for (unsigned ray = 0; ray < 128; ray += 2) {
            const auto direction = rays[ray];
            const auto hit = scene.trace(witness.position, direction, .025f, reach);

            if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
                continue;
            }

            const auto point = add(witness.position, mul(direction, hit.ray.tfar));
            const auto view = mul(direction, -1);
            const auto normal = facing_normal(hit.hit, view);

            const Float3 cell{
                std::floor(point[0] / patch_size),
                std::floor(point[1] / patch_size),
                std::floor(point[2] / patch_size)
            };
            const PlayableSurfaceSample sample{
                point, normal, view, ~0u, false, hit.ray.tfar, false, true
            };
            const auto [it, inserted] = patches.try_emplace({cell, facing_side(normal)}, sample);

            if (!inserted && sample.view_distance < it->second.view_distance) {
                it->second = sample;
            }
        }
    }

    // Thin or oblique render triangles can fall between the witness rays. Check
    // their centres directly against the same nearby, reachable air.
    constexpr float witness_cell_size = 8;

    using Cell = std::array<int, 3>;
    const auto cell_at = [](Float3 p) {
        return Cell{
            int(std::floor(p[0] / witness_cell_size)),
            int(std::floor(p[1] / witness_cell_size)),
            int(std::floor(p[2] / witness_cell_size))
        };
    };
    std::map<Cell, std::vector<const BrickProbe*>> nearby;

    for (const auto& witness : witnesses) {
        const float reach = std::clamp(2 * witness.radius, 8.f, 24.f);
        const Float3 extent{reach, reach, reach};
        const auto lower = cell_at(add(witness.position, mul(extent, -1)));
        const auto upper = cell_at(add(witness.position, extent));

        for (int z = lower[2]; z <= upper[2]; ++z) {
            for (int y = lower[1]; y <= upper[1]; ++y) {
                for (int x = lower[0]; x <= upper[0]; ++x) {
                    nearby[{x, y, z}].push_back(&witness);
                }
            }
        }
    }

    std::vector<PlayableSurfaceSample> centres;

    for (const auto& triangle : scene.input.triangles) {
        const auto& [a, b, c] = triangle.vertices;
        const auto point = mul(add(add(a, b), c), 1.f / 3);
        const auto found = nearby.find(cell_at(point));

        if (found == nearby.end()) {
            continue;
        }

        const auto cross_normal = cross(add(b, mul(a, -1)), add(c, mul(a, -1)));

        if (dot(cross_normal, cross_normal) < 1e-12f
            || material_opacity(scene.input, triangle, 1.f / 3, 1.f / 3) < triangle.alpha_cutoff) {
            continue;
        }

        const auto normal = unit(cross_normal);
        std::array<std::optional<PlayableSurfaceSample>, 2> closest;

        for (const auto* witness : found->second) {
            const auto delta = add(witness->position, mul(point, -1));
            const float distance = std::sqrt(dot(delta, delta));
            const float facing = dot(delta, normal);
            const unsigned side = facing < 0;
            const float reach = std::clamp(2 * witness->radius, 8.f, 24.f);

            if (distance <= .05f || std::abs(facing) <= .05f || distance > reach
                || (closest[side] && distance >= closest[side]->view_distance)) {
                continue;
            }

            const auto view = mul(delta, 1 / distance);

            if (!scene.occluded(point, view, .025f, distance - .025f)) {
                closest[side] = PlayableSurfaceSample{
                    point, side ? mul(normal, -1) : normal, view, ~0u, false, distance, false, true
                };
            }
        }

        for (const auto& sample : closest) {
            if (sample) {
                centres.push_back(*sample);
            }
        }
    }

    scene.check_error();
    std::vector<PlayableSurfaceSample> result = std::move(centres);

    result.reserve(result.size() + patches.size());

    for (const auto& [key, sample] : patches) {
        result.push_back(sample);
    }

    std::ranges::stable_sort(result, {}, &PlayableSurfaceSample::view_distance);

    return result;
}

}  // namespace openrac::lighting
